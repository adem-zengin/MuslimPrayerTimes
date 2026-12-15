#include "WebServices.hpp"
#include <bb/data/JsonDataAccess>
#include <QtNetwork/QNetworkRequest>
#include <QtNetwork/QSslConfiguration>
#include <QtNetwork/QSslSocket>
#include <QUrl>
#include <QFile>
#include <QDir>
#include <QDate>
#include <bb/platform/Notification>
#include <bb/system/InvokeRequest>
#include <QDateTime>
#include <QtConcurrentRun>

#include <bb/pim/calendar/CalendarService>
#include <bb/pim/calendar/CalendarEvent>
#include <bb/pim/calendar/CalendarFolder.hpp>

#include <QtAlgorithms>
#include <bb/pim/calendar/EventSearchParameters>
#include <bb/pim/calendar/DetailLevel>
#include <bb/cascades/Application>
#include <QMap>
#include <cstdio>

using namespace bb::platform;
using namespace bb::cascades;
using namespace bb::data;
using namespace bb::pim::calendar;

static QString extractDistrictIdFromItem(const QVariantMap &gunMap) {
    QVariant distVar = gunMap.value("district_id");
    if (distVar.type() == QVariant::Map) {
        return distVar.toMap().value("_id").toString();
    }
    return distVar.toString();
}

static bool hasPrayerEventOnTargetDate(CalendarService &calendarService,
                                       const QDate &targetDate,
                                       const QString &subject,
                                       const QDateTime &eventStart) {
    EventSearchParameters params;
    params.setStart(QDateTime(targetDate, QTime(0, 0, 0)));
    params.setEnd(QDateTime(targetDate, QTime(23, 59, 59)));
    params.setDetails(DetailLevel::Full);

    QList<CalendarEvent> events = calendarService.events(params);
    foreach (const CalendarEvent &ev, events) {
        if (ev.body() == "PrayerAppEvent") {
            if (ev.subject() == subject || ev.startTime() == eventStart) {
                return true;
            }
        }
    }
    return false;
}

static bool compareCountriesFunc(const QVariant &v1, const QVariant &v2) {
    QVariantMap m1 = v1.toMap();
    QVariantMap m2 = v2.toMap();

    QString id1 = m1["_id"].toString();
    QString id2 = m2["_id"].toString();

    QString nameEn1 = m1["name_en"].toString().trimmed();
    QString nameEn2 = m2["name_en"].toString().trimmed();

    QString nameTr1 = m1["name"].toString().trimmed();
    QString nameTr2 = m2["name"].toString().trimmed();

    // Türkiye Kontrolü
    bool isTurkey1 = (id1 == "2");
    bool isTurkey2 = (id2 == "2");

    if (isTurkey1 && !isTurkey2) return true;  // Türkiye öne geçer
    if (!isTurkey1 && isTurkey2) return false; // Diğeri arkada kalır

    // A-Z Sıralaması
    return nameEn1.localeAwareCompare(nameEn2) < 0;
}

WebServices::WebServices(QObject *parent) :
        QObject(parent),
        m_isManualSaving(false),
        m_isBusy(false),
        m_isFetchingTimes(false),
        m_invokeManager(0) {
    m_networkManager = new QNetworkAccessManager(this);
    m_countryModel = new ArrayDataModel(this);
    m_cityModel = new ArrayDataModel(this);
    m_districtModel = new ArrayDataModel(this);

    // Yeni API endpoint yapısı
    m_serverUrl = "https://prayer.ademzengin.tr";

    m_timer = new QTimer(this);
    // Vakit geri sayım
    connect(m_timer, SIGNAL(timeout()), this, SLOT(updateCountdown()));
    m_timer->start(60000);

    m_invokeManager = new bb::system::InvokeManager(this);

    if (bb::cascades::Application::instance()) {
        connect(bb::cascades::Application::instance(), SIGNAL(fullscreen()),
                this, SLOT(onAppFullscreen()));
    }

    // --- GLOBAL SSL/TLS KONFİGÜRASYONU ---
    QSslConfiguration sslConfig = QSslConfiguration::defaultConfiguration();
    sslConfig.setProtocol(QSsl::SecureProtocols);
    sslConfig.setPeerVerifyMode(QSslSocket::VerifyNone);
    QSslConfiguration::setDefaultConfiguration(sslConfig);
    // QNetworkAccessManager üzerindeki tüm HTTPS SSL hatalarını otomatik yok say
    connect(m_networkManager, SIGNAL(sslErrors(QNetworkReply*, QList<QSslError>)),
            this, SLOT(onGlobalSslErrors(QNetworkReply*, QList<QSslError>)));
}

// REST Isteklerinde olusan SSL hatalarini otomatik bastiran slot
void WebServices::onGlobalSslErrors(QNetworkReply *reply, const QList<QSslError> &errors) {
    Q_UNUSED(errors);
    if (reply) {
        reply->ignoreSslErrors();
    }
}

// Donma kontrolü için property metodları
bool WebServices::isBusy() const { return m_isBusy; }
void WebServices::setBusy(bool busy) {
    if (m_isBusy != busy) {
        m_isBusy = busy;
        emit isBusyChanged();
    }
}

// --- LOKAL DOSYA YOLU ---
QString getMonthlyFilePath() {
    return QDir::currentPath() + "/data/monthly_times.json";
}

// --- ÜLKELER, ŞEHİRLER, İLÇELER (Aynı kalıyor) ---
void WebServices::fetchCountries() {
    m_countryModel->clear();
    QNetworkRequest request(QUrl(m_serverUrl + "/countries"));
    request.setRawHeader("Accept", "application/json");
    QNetworkReply *reply = m_networkManager->get(request);
    connect(reply, SIGNAL(finished()), this, SLOT(onCountriesReply()));
}


void WebServices::onCountriesReply() {
    QNetworkReply *reply = qobject_cast<QNetworkReply*>(sender());
    if (!reply) return;

    if (reply->error() == QNetworkReply::NoError) {
        QByteArray responseData = reply->readAll();

        if (responseData.startsWith("\xEF\xBB\xBF")) {
            responseData.remove(0, 3);
        }
        responseData = responseData.trimmed();

        JsonDataAccess jda;
        QVariant rawJson = jda.loadFromBuffer(responseData);

        if (!jda.hasError() && rawJson.type() == QVariant::Map) {
            QVariantMap res = rawJson.toMap();

            if (res.contains("data")) {
                m_countryModel->clear();

                QVariantList list = res["data"].toList();

                // C++98 uyumlu static fonksiyon adresi ile qSort
                qSort(list.begin(), list.end(), compareCountriesFunc);

                for (int i = 0; i < list.size(); ++i) {
                    m_countryModel->append(list.at(i).toMap());
                }

                qDebug() << "::: Ulkeler Sıralandi (Turkiye en basta). Toplam:" << m_countryModel->size();

                emit countryModelChanged();
            }
        } else {
            qDebug() << "::: JSON Parse Hatasi:" << jda.error().errorMessage();
        }

    } else {
        qDebug() << "::: Network Hatasi:" << reply->errorString();
    }

    reply->deleteLater();
}
void WebServices::fetchCities(const QString &countryId) {
    m_cityModel->clear();
    m_districtModel->clear();
    QNetworkRequest request(QUrl(m_serverUrl + "/states/" + countryId));
    request.setRawHeader("Accept", "application/json");
    QNetworkReply *reply = m_networkManager->get(request);
    connect(reply, SIGNAL(finished()), this, SLOT(onCitiesReply()));
}

void WebServices::onCitiesReply() {
    QNetworkReply *reply = qobject_cast<QNetworkReply*>(sender());
    if (!reply) return;

    if (reply->error() == QNetworkReply::NoError) {
        QByteArray responseData = reply->readAll();

        // BOM ve boşluk temizliği
        if (responseData.startsWith("\xEF\xBB\xBF")) {
            responseData.remove(0, 3);
        }
        responseData = responseData.trimmed();

        JsonDataAccess jda;
        QVariant rawJson = jda.loadFromBuffer(responseData);

        if (!jda.hasError() && rawJson.type() == QVariant::Map) {
            QVariantMap res = rawJson.toMap();

            if (res.contains("data")) {
                m_cityModel->clear();

                QVariantList list = res["data"].toList();

                for (int i = 0; i < list.size(); ++i) {
                    m_cityModel->append(list.at(i).toMap());
                }

                qDebug() << "::: Sehirler Yuklendi. Toplam Sehir Sayisi:" << m_cityModel->size();

                emit cityModelChanged();
            } else {
                qDebug() << "::: Sehirler JSON 'data' alani bulunamadi!";
            }
        } else {
            qDebug() << "::: Sehirler JSON Parse Hatasi:" << jda.error().errorMessage();
        }

    } else {
        qDebug() << "::: Sehirler Network Hatasi:" << reply->errorString();
    }

    reply->deleteLater();
}

void WebServices::fetchDistricts(const QString &cityId) {
    m_districtModel->clear();
    QNetworkRequest request(QUrl(m_serverUrl + "/districts/" + cityId));
    request.setRawHeader("Accept", "application/json");
    QNetworkReply *reply = m_networkManager->get(request);
    connect(reply, SIGNAL(finished()), this, SLOT(onDistrictsReply()));
}

void WebServices::onDistrictsReply() {
    QNetworkReply *reply = qobject_cast<QNetworkReply*>(sender());
    if (reply->error() == QNetworkReply::NoError) {
        JsonDataAccess jda;
        QVariantMap res = jda.loadFromBuffer(reply->readAll()).toMap();
        m_districtModel->clear();
        m_districtModel->append(res["data"].toList());
        emit districtModelChanged();
    }
    reply->deleteLater();
}

void WebServices::onAppFullscreen() {
    m_settings.sync();
    if (!hasSavedLocation()) return;

    QString bugun = QDate::currentDate().toString("yyyy-MM-dd");
    if (m_prayerTimes.isEmpty() || m_prayerTimes.value("date").toString() != bugun) {
        qDebug() << "DEBUG: Uygulama on plana geldi ve tarih degismis, yenileniyor:" << bugun;
        refreshPrayerTimesInternal(true);
    } else {
        updateCountdown();
    }
}

QVariantList WebServices::mergeAndSaveMonthlyData(const QVariantList &incomingList) {
    m_settings.sync();
    QString selectedDistId = m_settings.value("selected_district_id").toString();
    QDate minKeepDate = QDate::currentDate().addDays(-2);

    QMap<QString, QVariantMap> mergedByDate;

    QString finalPath = getMonthlyFilePath();
    QFile existingFile(finalPath);
    if (existingFile.exists() && existingFile.open(QIODevice::ReadOnly)) {
        JsonDataAccess jdaRead;
        QVariant rawExisting = jdaRead.loadFromBuffer(existingFile.readAll());
        existingFile.close();

        if (!jdaRead.hasError() && rawExisting.type() == QVariant::Map) {
            QVariantList oldList = rawExisting.toMap().value("monthly_data").toList();
            foreach (const QVariant &item, oldList) {
                QVariantMap gunMap = item.toMap();
                QString dateStr = gunMap.value("date").toString().left(10);
                QDate d = QDate::fromString(dateStr, "yyyy-MM-dd");
                if (!d.isValid() || d < minKeepDate) continue;

                QString recDistId = extractDistrictIdFromItem(gunMap);
                if (!selectedDistId.isEmpty() && !recDistId.isEmpty() && recDistId != selectedDistId) {
                    continue;
                }
                mergedByDate.insert(dateStr, gunMap);
            }
        }
    }

    foreach (const QVariant &item, incomingList) {
        QVariantMap gunMap = item.toMap();
        QString dateStr = gunMap.value("date").toString().left(10);
        QDate d = QDate::fromString(dateStr, "yyyy-MM-dd");
        if (!d.isValid() || d < minKeepDate) continue;

        mergedByDate.insert(dateStr, gunMap);
    }

    QVariantList mergedList;
    foreach (const QVariantMap &val, mergedByDate.values()) {
        mergedList.append(val);
    }

    QDir().mkpath(QDir::currentPath() + "/data");
    QString tmpPath = finalPath + ".ui.tmp";
    QFile tmpFile(tmpPath);
    if (tmpFile.open(QIODevice::WriteOnly)) {
        QVariantMap wrapper;
        wrapper["monthly_data"] = mergedList;
        JsonDataAccess jdaWrite;
        jdaWrite.save(wrapper, &tmpFile);
        tmpFile.flush();
        tmpFile.close();

        if (std::rename(tmpPath.toUtf8().constData(), finalPath.toUtf8().constData()) != 0) {
            QFile::remove(finalPath);
            QFile::rename(tmpPath, finalPath);
        }
    }

    return mergedList;
}

bool WebServices::loadTodayFromList(const QVariantList &dataList, bool notifyService) {
    QDate bugunDate = QDate::currentDate();
    QString bugun = bugunDate.toString("yyyy-MM-dd");
    QString yarin = bugunDate.addDays(1).toString("yyyy-MM-dd");

    bool bulundu = false;
    QString foundTomorrowImsak;

    foreach (const QVariant &gun, dataList) {
        QVariantMap gunMap = gun.toMap();
        QString temizTarih = gunMap.value("date").toString().left(10);

        if (temizTarih == bugun) {
            m_prayerTimes = gunMap.value("times").toMap();
            m_prayerTimes["date"] = temizTarih;
            m_prayerTimes["hijri_date"] = gunMap.value("hijri_date");
            bulundu = true;
        } else if (temizTarih == yarin) {
            foundTomorrowImsak = gunMap.value("times").toMap().value("imsak").toString();
        }
    }

    if (bulundu) {
        m_tomorrowImsak = foundTomorrowImsak;
        qDebug() << "DEBUG: Veri yüklendi:" << bugun << "Yarin imsak:" << m_tomorrowImsak;
        emit prayerTimesChanged();
        updateCountdown();
        if (notifyService) {
            resetService();
        }
    }
    return bulundu;
}

void WebServices::fetchPrayerTimes() {
    refreshPrayerTimesInternal(false);
}

void WebServices::refreshPrayerTimesInternal(bool isAutoTrigger) {
    m_settings.sync();
    QString id = m_settings.value("selected_district_id").toString();
    if (id.isEmpty()) return;

    QFile file(getMonthlyFilePath());
    if (file.exists() && file.open(QIODevice::ReadOnly)) {
        JsonDataAccess jda;
        QVariant raw = jda.loadFromBuffer(file.readAll());
        file.close();

        if (!jda.hasError() && raw.type() == QVariant::Map) {
            QVariantList monthlyData = raw.toMap().value("monthly_data").toList();
            qDebug() << "DEBUG: Cevrimdisi dosya okundu. Kayit sayisi:" << monthlyData.size();

            if (loadTodayFromList(monthlyData, !isAutoTrigger)) {
                return; // Bugün bulundu (ör. 1 Aralık / 1 Ocak dahil), API'ye gitmeye gerek yok
            }
        }
        qDebug() << "DEBUG: Dosyada bugünün tarihi bulunamadı, kontrollü API kontrolü yapılıyor...";
    }

    // Otomatik gece yarısı / foreground tetiklemelerinde kısır döngü önleme (en az 15 dk bekle)
    if (isAutoTrigger && m_lastAutoFetchAttempt.isValid()) {
        qint64 elapsedSec = m_lastAutoFetchAttempt.secsTo(QDateTime::currentDateTime());
        if (elapsedSec >= 0 && elapsedSec < 900) {
            qDebug() << "DEBUG: Otomatik API istegi bekleme suresinde (sn):" << elapsedSec;
            return;
        }
    }

    m_lastAutoFetchAttempt = QDateTime::currentDateTime();
    fetchPrayerTimesById(id);
}

void WebServices::fetchPrayerTimesById(QString districtId) {
    if (districtId.isEmpty() || m_isFetchingTimes) return;
    m_isFetchingTimes = true;
    QUrl url(m_serverUrl + "/times/" + districtId + "/monthly");
    QNetworkRequest request(url);
    request.setRawHeader("Accept", "application/json");
    QNetworkReply *reply = m_networkManager->get(request);
    connect(reply, SIGNAL(finished()), this, SLOT(onPrayerTimesReply()));
}

void WebServices::onPrayerTimesReply() {
    m_isFetchingTimes = false;
    QNetworkReply *reply = qobject_cast<QNetworkReply*>(sender());
    if (!reply) return;

    if (reply->error() == QNetworkReply::NoError) {
        QByteArray responseData = reply->readAll();
        JsonDataAccess jda;

        QVariantMap root = jda.loadFromBuffer(responseData).toMap();
        QVariantList dataList = root["data"].toList();
        qDebug() << "DEBUG: API liste uzunlugu:" << dataList.size();

        if (!dataList.isEmpty()) {
            QVariantList mergedList = mergeAndSaveMonthlyData(dataList);
            qDebug() << "DEBUG: Aylik veri atomik birlestirme ile kaydedildi. Toplam:" << mergedList.size();

            // SADECE manuel kayıt işlemi dışındaysak takvimi planla
            if (!m_isManualSaving) {
                scheduleBatchNotifications(mergedList);
            }

            m_isManualSaving = false;

            if (!loadTodayFromList(mergedList, true)) {
                qDebug() << "UYARI: API yanitinda bugunun tarihi henuz yok (sunucu paket gecisi bekleniyor).";
            }

        } else {
            m_isManualSaving = false;
            qDebug() << "HATA: 'data' listesi bos geldi!";
        }
    } else {
        m_isManualSaving = false;
        qDebug() << "Network Hatasi:" << reply->errorString();
    }
    reply->deleteLater();
}

bool WebServices::hasSavedLocation() {
    QSettings settings;
    return settings.contains("selected_district_id");
}

void WebServices::updateCountdown() {
    // Gece yarısı (00:00) gün değişimi kontrolü:
    // Uygulama arka planda / Active Frame'de açık kaldığında yeni günün verisini (ör. 1 Aralık / 1 Ocak) otomatik yükler
    QString bugun = QDate::currentDate().toString("yyyy-MM-dd");
    if (!m_prayerTimes.isEmpty() && m_prayerTimes.value("date").toString() != bugun) {
        qDebug() << "DEBUG: Gece yarisi gun degisimi algilandi (" << m_prayerTimes.value("date").toString() << "->" << bugun << ")";
        refreshPrayerTimesInternal(true);
        if (m_prayerTimes.value("date").toString() == bugun) {
            return; // loadTodayFromList zaten updateCountdown() çağırdı
        }
    }

    if (m_prayerTimes.isEmpty() || !m_prayerTimes.contains("imsak")) return;

    QTime simdi = QTime::currentTime();

    // 1. Anahtarları basit tutalım (Küçük harf, Türkçe karaktersiz)
    QMap<QString, QTime> vakitler;
    vakitler["imsak"]  = QTime::fromString(m_prayerTimes["imsak"].toString(), "HH:mm");
    vakitler["gunes"]  = QTime::fromString(m_prayerTimes["gunes"].toString(), "HH:mm");
    vakitler["ogle"]   = QTime::fromString(m_prayerTimes["ogle"].toString(), "HH:mm");
    vakitler["ikindi"] = QTime::fromString(m_prayerTimes["ikindi"].toString(), "HH:mm");
    vakitler["aksam"]  = QTime::fromString(m_prayerTimes["aksam"].toString(), "HH:mm");
    vakitler["yatsi"]  = QTime::fromString(m_prayerTimes["yatsi"].toString(), "HH:mm");

    // 2. Bu liste Map'teki anahtarlarla BİREBİR aynı olmalı
    QStringList anahtarlar;
    anahtarlar << "imsak" << "gunes" << "ogle" << "ikindi" << "aksam" << "yatsi";

    // 3. QML'e gidecek şık isimler için ayrı bir liste
    QStringList gorunurIsimler;
    gorunurIsimler << QString::fromUtf8("İmsak") << QString::fromUtf8("Güneş")
                   << QString::fromUtf8("Öğle") << QString::fromUtf8("İkindi")
                   << QString::fromUtf8("Akşam") << QString::fromUtf8("Yatsı");

    QString hedefVakitIsmi = gorunurIsimler[0]; // Varsayılan İmsak
    QTime hedefVakit = vakitler["imsak"];
    m_currentVakit = gorunurIsimler[5]; // Varsayılan Yatsı (Gece yarısı durumu)

    bool bulundu = false;
    for (int i = 0; i < anahtarlar.size(); ++i) {
        if (simdi < vakitler[anahtarlar[i]]) {
            hedefVakitIsmi = gorunurIsimler[i];
            hedefVakit = vakitler[anahtarlar[i]];
            // Eğer İmsak'tan önceysek bir önceki vakit Yatsı'dır
            m_currentVakit = (i == 0) ? gorunurIsimler[5] : gorunurIsimler[i-1];
            bulundu = true;
            break;
        }
    }

    // Eğer döngü bittiyse ve bulunamadıysa vakit Yatsı'dan sonradır, hedef yarınki İmsak'tır
    if (!bulundu) {
        m_currentVakit = gorunurIsimler[5]; // Yatsı
        QTime yarinImsak = QTime::fromString(m_tomorrowImsak, "HH:mm");
        hedefVakit = yarinImsak.isValid() ? yarinImsak : vakitler["imsak"];
    }

    // 4. Saniye farkını al ve negatifse 24 saat ekle (Yatsı sonrası durumu)
    int saniye = simdi.secsTo(hedefVakit);
    if (saniye < 0) saniye += 86400;

    int saat = saniye / 3600;
    int dakika = (saniye % 3600) / 60;

    m_remainingTime = QString("%1:%2")
                        .arg(saat, 2, 10, QChar('0'))
                        .arg(dakika, 2, 10, QChar('0'));

    emit remainingTimeChanged();
    emit currentVakitChanged();
}


// Okuma fonksiyonu (S takısını buraya da ekleyin)
bool WebServices::getNotificationSetting(const QString &vakit, bool defaultValue) {
    return m_settings.value("notifications/" + vakit, defaultValue).toBool(); // 'notifications'
}


QString WebServices::getSavedValue(const QString &key) {
    // QSettings içinden anahtarı oku, yoksa boş dön
    return m_settings.value(key, "").toString();
}

void WebServices::scheduleBatchNotifications(const QVariantList &dataList)
{
    CalendarService calendarService;
    QDateTime suan = QDateTime::currentDateTime();
    QDate bugun = suan.date();
    QDate yarin = bugun.addDays(1);
    QString bugunStr = bugun.toString("yyyy-MM-dd");
    QString yarinStr = yarin.toString("yyyy-MM-dd");

    QList<CalendarFolder> folders = calendarService.folders();
    if (folders.isEmpty()) return;

    CalendarFolder targetFolder = folders.first();
    foreach (const CalendarFolder &f, folders) {
        if (!f.isReadOnly()) { targetFolder = f; break; }
    }

    m_settings.sync();

    QVariantMap todaysTimes;
    QVariantMap tomorrowsTimes;
    foreach (const QVariant &gun, dataList) {
        QVariantMap gunMap = gun.toMap();
        QString dateStr = gunMap["date"].toString().left(10);
        if (dateStr == bugunStr) {
            todaysTimes = gunMap["times"].toMap();
        } else if (dateStr == yarinStr) {
            tomorrowsTimes = gunMap["times"].toMap();
        }
    }

    QString lang = QLocale::system().name().left(2).toLower();

    QStringList vakitler;
    vakitler << "imsak" << "gunes" << "ogle" << "ikindi" << "aksam" << "yatsi";

    // 24 Saatlik Kayan Pencere:
    // Her vakit için yalnızca sıradaki İLK gelecek oluşumu planla:
    // Bugünkü vakit henüz geçmediyse bugünü, geçtiyse yarını ekle.
    foreach (const QString &vakit, vakitler) {
        bool ayarDurumu = getNotificationSetting(vakit, false);
        if (!ayarDurumu) continue;

        QDate hedefTarih;
        QTime vakitSaati;

        if (!todaysTimes.isEmpty()) {
            QTime todayTime = QTime::fromString(todaysTimes.value(vakit).toString(), "HH:mm");
            if (todayTime.isValid() && QDateTime(bugun, todayTime) > suan) {
                hedefTarih = bugun;
                vakitSaati = todayTime;
            }
        }

        if (!vakitSaati.isValid() && !tomorrowsTimes.isEmpty()) {
            QTime tomorrowTime = QTime::fromString(tomorrowsTimes.value(vakit).toString(), "HH:mm");
            if (tomorrowTime.isValid() && QDateTime(yarin, tomorrowTime) > suan) {
                hedefTarih = yarin;
                vakitSaati = tomorrowTime;
            }
        }

        if (!hedefTarih.isValid() || !vakitSaati.isValid()) continue;

        QDateTime eventStart(hedefTarih, vakitSaati);

        // Dile göre takvim etkinlik başlığı (Subject) oluşturma
        QString subject;

        if (lang == "tr") {
            QHash<QString, QString> trVakitler;
            trVakitler["imsak"]  = QString::fromUtf8("İmsak");
            trVakitler["gunes"]  = QString::fromUtf8("Güneş");
            trVakitler["ogle"]   = QString::fromUtf8("Öğle");
            trVakitler["ikindi"] = QString::fromUtf8("İkindi");
            trVakitler["aksam"]  = QString::fromUtf8("Akşam");
            trVakitler["yatsi"]  = QString::fromUtf8("Yatsı");

            QString vakitAdi = trVakitler.value(vakit, vakit);
            subject = QString::fromUtf8("%1 Vakti").arg(vakitAdi);
        }
        else if (lang == "ar") {
            QHash<QString, QString> arVakitler;
            arVakitler["imsak"]  = QString::fromUtf8("الفجر");
            arVakitler["gunes"]  = QString::fromUtf8("الشروق");
            arVakitler["ogle"]   = QString::fromUtf8("الظهر");
            arVakitler["ikindi"] = QString::fromUtf8("العصر");
            arVakitler["aksam"]  = QString::fromUtf8("المغرب");
            arVakitler["yatsi"]  = QString::fromUtf8("العشاء");

            QString vakitAdi = arVakitler.value(vakit, vakit);
            subject = QString::fromUtf8("وقت  %1").arg(vakitAdi);
        }
        else { // İngilizce / Varsayılan ("en")
            QHash<QString, QString> enVakitler;
            enVakitler["imsak"]  = QString::fromUtf8("Fajr");
            enVakitler["gunes"]  = QString::fromUtf8("Sunrise");
            enVakitler["ogle"]   = QString::fromUtf8("Dhuhr");
            enVakitler["ikindi"] = QString::fromUtf8("Asr");
            enVakitler["aksam"]  = QString::fromUtf8("Maghrib");
            enVakitler["yatsi"]  = QString::fromUtf8("Isha");

            QString vakitAdi = enVakitler.value(vakit, vakit);
            subject = QString::fromUtf8("%1 Time").arg(vakitAdi);
        }

        if (hasPrayerEventOnTargetDate(calendarService, hedefTarih, subject, eventStart)) {
            continue;
        }

        bb::pim::calendar::CalendarEvent ev;
        ev.setSubject(subject);
        ev.setStartTime(eventStart);

        int userDurationMinutes = m_settings.value("durations/" + vakit, 15).toInt();
        ev.setEndTime(eventStart.addSecs(userDurationMinutes * 60));

        ev.setBody("PrayerAppEvent");
        ev.setAccountId(targetFolder.accountId());
        ev.setFolderId(targetFolder.id());
        ev.setBusyStatus(bb::pim::calendar::BusyStatus::Busy);

        int userReminderMinutes = m_settings.value("reminders/" + vakit, 15).toInt();
        ev.setReminder(userReminderMinutes);

        calendarService.createEvent(ev);
    }
}


void WebServices::clearFutureCalendarEvents(const QString &vakitAdi) {
    bb::pim::calendar::CalendarService calendarService;

    bb::pim::calendar::EventSearchParameters params;
    params.setStart(QDateTime(QDate::currentDate().addDays(-3), QTime(0, 0, 0)));
    params.setEnd(QDateTime::currentDateTime().addDays(35));
    params.setDetails(bb::pim::calendar::DetailLevel::Full);

    // Etkinlikleri çek
    QList<bb::pim::calendar::CalendarEvent> events = calendarService.events(params);

    QString searchKey = vakitAdi.toUpper();

    foreach (const bb::pim::calendar::CalendarEvent &ev, events) {
        if (ev.body() == "PrayerAppEvent") {
            if (searchKey.isEmpty() || ev.subject().toUpper().contains(searchKey)) {
                calendarService.deleteEvent(ev);
            }
        }
    }

    qDebug() << ">>> TEMIZLIK TAMAMLANDI: " << (vakitAdi.isEmpty() ? "HEPSI" : vakitAdi);
}

void WebServices::loadMonthlyDataAndSchedule() {
    QFile file(getMonthlyFilePath());
    if (file.open(QIODevice::ReadOnly)) {
        JsonDataAccess jda;
        QVariantMap root = jda.load(&file).toMap();
        QVariantList dataList = root["monthly_data"].toList();

        if (!dataList.isEmpty()) {
            clearFutureCalendarEvents("");
            scheduleBatchNotifications(dataList);
        }
    }
}

void WebServices::saveAllSettings(const QVariantMap &settingsMap,
                                  const QVariantMap &reminderMap,
                                  const QVariantMap &durationMap,
                                  const QString &countryId,
                                  const QString &cityId,
                                  const QString &districtId,
                                  const QString &districtName)
{
    m_isManualSaving = true;
    QStringList vakitler;
    vakitler << "imsak" << "gunes" << "ogle" << "ikindi" << "aksam" << "yatsi";

    // 1. Bildirim (ON/OFF) Ayarlarını Kaydet
    foreach (const QString &vakit, vakitler) {
        if (settingsMap.contains(vakit)) {
            bool enabled = settingsMap.value(vakit).toBool();
            m_settings.setValue("notifications/" + vakit, enabled);
        }
    }

    // 2. YENİ: Öncül Bildirim (Dakika) Ayarlarını Kaydet
    foreach (const QString &vakit, vakitler) {
        if (reminderMap.contains(vakit)) {
            // TextField'dan gelen metni sayıya çevirip kaydediyoruz
            int minutes = reminderMap.value(vakit).toInt();
            m_settings.setValue("reminders/" + vakit, minutes);
        }
    }

    // 1. Bildirim (ON/OFF) Ayarlarını Kaydet
    foreach (const QString &vakit, vakitler) {
        if (durationMap.contains(vakit)) {
            // TextField'dan gelen metni sayıya çevirip kaydediyoruz
            int minutes = durationMap.value(vakit).toInt();
            m_settings.setValue("durations/" + vakit, minutes);
        }
    }

    // 3. Konum Bilgilerini Kaydet (Offline / henüz yüklenmemiş dropdown durumunda mevcut konumu ve dosyayı koru)
    m_settings.sync();
    QString oldDistrictId = m_settings.value("location/district_id").toString();
    if (oldDistrictId.isEmpty()) {
        oldDistrictId = m_settings.value("selected_district_id").toString();
    }

    QString effectiveCountryId = countryId.trimmed().isEmpty()
            ? m_settings.value("location/country_id").toString() : countryId.trimmed();
    QString effectiveCityId = cityId.trimmed().isEmpty()
            ? m_settings.value("location/city_id").toString() : cityId.trimmed();
    QString effectiveDistrictId = districtId.trimmed().isEmpty()
            ? oldDistrictId : districtId.trimmed();
    QString effectiveDistrictName = (districtId.trimmed().isEmpty() || districtName.trimmed().isEmpty())
            ? m_settings.value("selected_district_name").toString() : districtName.trimmed();

    bool districtChanged = (!effectiveDistrictId.isEmpty() && !oldDistrictId.isEmpty() && oldDistrictId != effectiveDistrictId);
    if (districtChanged) {
        QFile::remove(getMonthlyFilePath());
        m_prayerTimes.clear();
        m_tomorrowImsak.clear();
    }

    if (!effectiveCountryId.isEmpty()) m_settings.setValue("location/country_id", effectiveCountryId);
    if (!effectiveCityId.isEmpty()) m_settings.setValue("location/city_id", effectiveCityId);
    if (!effectiveDistrictId.isEmpty()) {
        m_settings.setValue("location/district_id", effectiveDistrictId);
        m_settings.setValue("selected_district_id", effectiveDistrictId);
    }
    if (!effectiveDistrictName.isEmpty()) {
        m_settings.setValue("selected_district_name", effectiveDistrictName);
    }

    m_settings.sync(); // Disk yazımını zorla
    emit selectedDistrictNameChanged();

    QFile file(getMonthlyFilePath());
    if (file.exists()) {
        loadMonthlyDataAndSchedule();
        m_isManualSaving = false;
        refreshPrayerTimesInternal(false);
        resetService();
    } else if (!effectiveDistrictId.isEmpty()) {
        clearFutureCalendarEvents("");
        m_isManualSaving = false; // Yeni ilçe verisi indiğinde takvim etkinlikleri de planlansın
        fetchPrayerTimesById(effectiveDistrictId);
    } else {
        m_isManualSaving = false;
    }
}

// ASYNC KAYIT VE YÜKLEME (Lambda hatası giderildi)
void WebServices::saveAllSettingsAsync(const QVariantMap &r0, const QVariantMap &r1, const QVariantMap &dur, const QString &cId, const QString &cyId, const QString &dId, const QString &dName) {
    m_tmpR0 = r0; m_tmpR1 = r1; m_tmpDur = dur;
    m_tmpCId = cId; m_tmpCyId = cyId; m_tmpDId = dId; m_tmpDName = dName;

    QTimer::singleShot(600, this, SLOT(onAsyncSaveTriggered()));
}

void WebServices::onAsyncSaveTriggered() {
    this->saveAllSettings(m_tmpR0, m_tmpR1, m_tmpDur, m_tmpCId, m_tmpCyId, m_tmpDId, m_tmpDName);
}

void WebServices::resetService() {
    bb::system::InvokeRequest request;
    request.setTarget("com.example.PrayerTimesService");
    request.setAction("com.example.PrayerTimesService.RESET");
    m_invokeManager->invoke(request);
}


