#include "service.hpp"

#include <bb/Application>
#include <bb/platform/Notification>
#include <bb/platform/NotificationDefaultApplicationSettings>
#include <bb/system/InvokeManager>

#include <QtNetwork/QNetworkRequest>
#include <QtNetwork/QSslConfiguration>
#include <QtNetwork/QSslSocket>

#include <bb/pim/calendar/CalendarService>
#include <bb/pim/calendar/CalendarEvent>
#include <bb/pim/calendar/CalendarFolder>
#include <bb/pim/calendar/EventSearchParameters>
#include <bb/pim/calendar/DetailLevel>
#include <bb/data/JsonDataAccess>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDate>
#include <QDateTime>
#include <QDebug>
#include <QLocale>
#include <QMap>
#include <cstdio>

using namespace bb::platform;
using namespace bb::system;
using namespace bb::data;
using namespace bb::pim::calendar;

QString getMonthlyFilePath() {
    return QDir::currentPath() + "/data/monthly_times.json";
}

static QString extractDistrictIdFromRecord(const QVariantMap &gunMap) {
    QVariant distVar = gunMap.value("district_id");
    if (distVar.type() == QVariant::Map) {
        return distVar.toMap().value("_id").toString();
    }
    return distVar.toString();
}

static bool hasPrayerEventOnDate(CalendarService &calendarService,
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

Service::Service() :
        QObject(),
        m_notify(new bb::platform::Notification(this)),
        m_invokeManager(new bb::system::InvokeManager(this)),
        m_prayerTimer(new QTimer(this)),
        m_retryTimer(new QTimer(this)),
        m_isFetching(false)
{
    qDebug() << "[PRAYER_SERVICE] Servis constructor basladi.";
    m_serverUrl = "https://prayer.ademzengin.tr";
    m_networkManager = new QNetworkAccessManager(this);

    m_invokeManager->connect(m_invokeManager, SIGNAL(invoked(const bb::system::InvokeRequest&)),
            this, SLOT(handleInvoke(const bb::system::InvokeRequest&)));

    NotificationDefaultApplicationSettings settings;
    settings.setPreview(NotificationPriorityPolicy::Allow);
    settings.apply();

    m_notify->setTitle("PrayerTimes Service");
    m_notify->setBody("Vakit verileri eksik. Uygulamayı açarak güncelleyin.");

    bb::system::InvokeRequest request;
    request.setTarget("com.example.PrayerTimes");
    request.setAction("bb.action.START");
    m_notify->setInvokeRequest(request);

    // Dynamic Timer Bağlantısı
    connect(m_prayerTimer, SIGNAL(timeout()), this, SLOT(onPrayerTimerFired()));
    m_retryTimer->setSingleShot(true);
    connect(m_retryTimer, SIGNAL(timeout()), this, SLOT(onRetryTimerFired()));

    // SSL Ayarları
    QSslConfiguration sslConfig = QSslConfiguration::defaultConfiguration();
    sslConfig.setProtocol(QSsl::SecureProtocols);
    sslConfig.setPeerVerifyMode(QSslSocket::VerifyNone);
    QSslConfiguration::setDefaultConfiguration(sslConfig);
    connect(m_networkManager, SIGNAL(sslErrors(QNetworkReply*, QList<QSslError>)),
            this, SLOT(onGlobalSslErrors(QNetworkReply*, QList<QSslError>)));

    qDebug() << "[PRAYER_SERVICE] Servis baslatildi. Ilk hedef vakit hesaplaniyor...";

    // Servis başlar başlamaz ilk hedef vakit hesaplanır ve timer kurulur
    scheduleNextPrayerTimer();
}

void Service::onRetryTimerFired()
{
    qDebug() << "[PRAYER_SERVICE] Kontrollu retry zamanlayicisi tetiklendi.";
    scheduleNextPrayerTimer();
}

QVariantList Service::mergeAndSaveMonthlyData(const QVariantList &incomingList)
{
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

                QString recDistId = extractDistrictIdFromRecord(gunMap);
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
    QString tmpPath = finalPath + ".srv.tmp";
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

void Service::scheduleNextPrayerTimer()
{
    m_settings.sync();
    QDateTime now = QDateTime::currentDateTime();
    QDate bugunTarih = now.date();
    QString bugunStr = bugunTarih.toString("yyyy-MM-dd");
    QString yarinStr = bugunTarih.addDays(1).toString("yyyy-MM-dd");

    qDebug() << "[PRAYER_SERVICE] Zamanlayici hesaplaniyor... Su anki zaman:" << now.toString("yyyy-MM-dd HH:mm:ss");

    QString districtId = m_settings.value("selected_district_id").toString();
    if (districtId.isEmpty()) {
        qDebug() << "[PRAYER_SERVICE] Henuz konum secilmemis, bekleniyor.";
        return;
    }

    QString filePath = getMonthlyFilePath();
    QFileInfo checkFile(filePath);

    if (!checkFile.exists() || !checkFile.isReadable()) {
        qDebug() << "[PRAYER_SERVICE] Vakit dosyasi bulunamadi! Sunucudan veri isteniyor...";
        if (!m_isFetching && !m_retryTimer->isActive()) {
            fetchPrayerTimes();
        }
        return;
    }

    JsonDataAccess jda;
    QVariant rawData = jda.load(filePath);
    if (jda.hasError()) {
        qDebug() << "[PRAYER_SERVICE] [HATA] JSON okunamadi! 30 saniye sonra tekrar denenecek.";
        if (!m_retryTimer->isActive()) {
            m_retryTimer->start(30000);
        }
        return;
    }

    QVariantMap root = rawData.toMap();
    QVariantList dataList = root["monthly_data"].toList();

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

        if (!todaysTimes.isEmpty() && !tomorrowsTimes.isEmpty()) {
            break;
        }
    }

    // Bugüne ait veri bulunamadıysa (örneğin ayın 2'si oldu ve yeni paket çekilecek)
    if (todaysTimes.isEmpty()) {
        qDebug() << "[PRAYER_SERVICE] Bugunun vakit verisi yok (" << bugunStr << "). Sunucudan cekilmeye calisiliyor...";
        if (!m_isFetching && !m_retryTimer->isActive()) {
            fetchPrayerTimes();
        }
        return;
    }

    QStringList vakitler;
    vakitler << "imsak" << "gunes" << "ogle" << "ikindi" << "aksam" << "yatsi";

    QString targetVakit = "";
    QDateTime targetDateTime;

    // 1. Bugunun vakitlerini kontrol et (Su andan sonraki ilk vakti bul)
    foreach (const QString &vakit, vakitler) {
        QString vStr = todaysTimes.value(vakit).toString();
        QTime vTime = QTime::fromString(vStr, "HH:mm");
        if (vTime.isValid()) {
            QDateTime vDateTime(bugunTarih, vTime);
            if (vDateTime > now) {
                targetVakit = vakit;
                targetDateTime = vDateTime;
                break;
            }
        }
    }

    // 2. Bugunun tum vakitleri gectiyse (Yatsi sonrası), yarinki IMSAK vakti hedeflenir
    if (targetVakit.isEmpty()) {
        qDebug() << "[PRAYER_SERVICE] Bugunun tüm vakitleri gecti. Yarinki imsak vakti hedefleniyor.";

        if (!tomorrowsTimes.isEmpty()) {
            QString imsakStr = tomorrowsTimes.value("imsak").toString();
            QTime imsakTime = QTime::fromString(imsakStr, "HH:mm");
            if (imsakTime.isValid()) {
                targetVakit = "imsak";
                targetDateTime = QDateTime(bugunTarih.addDays(1), imsakTime);
            }
        } else {
            // YARININ VERİSİ YOK:
            // API her ayın 1. gününü bir önceki ay paketinde verir ve yeni ayın paketini ayın 2. gününde yayınlar.
            // Bu nedenle bugün ayın 1'i ise (yarın ayın 2'si), API'ye istek atmak eski paketi döndüreceği için
            // İSTEK ATMADAN doğrudan ayın 2'si 00:05:00'e tekil m_retryTimer kuruyoruz.
            if (bugunTarih.day() == 1) {
                QDateTime ayinIkisiGece(bugunTarih.addDays(1), QTime(0, 5, 0));
                qint64 msUntilDayTwo = now.msecsTo(ayinIkisiGece);
                if (msUntilDayTwo <= 0) {
                    msUntilDayTwo = 60000;
                }
                qDebug() << "[PRAYER_SERVICE] Bugun ayin 1'i ve yatsi gecti. API yeni paketi ayin 2'sinde verecegi icin"
                         << ayinIkisiGece.toString("yyyy-MM-dd HH:mm:ss") << "zamanina retry kuruldu.";
                m_prayerTimer->stop();
                m_retryTimer->start(static_cast<int>(msUntilDayTwo));
                return;
            }

            qDebug() << "[PRAYER_SERVICE] Yarinki veri bulunamadi (" << yarinStr << "). Kontrollu olarak sunucudan isteniyor...";
            if (!m_isFetching && !m_retryTimer->isActive()) {
                fetchPrayerTimes();
            }
            return;
        }
    }

    if (targetVakit.isEmpty() || !targetDateTime.isValid()) {
        qDebug() << "[PRAYER_SERVICE] [HATA] Hedef vakit hesaplanamadi. 60sn sonra tekrar denenecek.";
        if (!m_retryTimer->isActive()) {
            m_retryTimer->start(60000);
        }
        return;
    }

    m_retryTimer->stop();

    qint64 msecs = now.msecsTo(targetDateTime);
    if (msecs <= 0) {
        msecs = 1000;
    }

    m_currentScheduledVakit = targetVakit;
    m_tomorrowsTimesForSchedule = tomorrowsTimes;

    qDebug() << "==================================================";
    qDebug() << "[PRAYER_SERVICE] HEDEF VAKIT ZAMANLANDI:";
    qDebug() << "[PRAYER_SERVICE] Vakit:" << targetVakit.toUpper();
    qDebug() << "[PRAYER_SERVICE] Hedef Zaman:" << targetDateTime.toString("yyyy-MM-dd HH:mm:ss");
    qDebug() << "[PRAYER_SERVICE] Kalan Sure:" << (msecs / 1000) << "saniye (" << (msecs / 60000) << "dakika)";
    qDebug() << "==================================================";

    m_prayerTimer->stop();
    m_prayerTimer->setInterval(static_cast<int>(msecs));
    m_prayerTimer->setSingleShot(true);
    m_prayerTimer->start();
}


void Service::onPrayerTimerFired()
{
    qDebug() << "[PRAYER_SERVICE] *** VAKIT GELDI! TIMER TETIKLENDI *** Vakit:" << m_currentScheduledVakit;
    m_settings.sync();
    QDate bugunTarih = QDate::currentDate();

    // Bildirim açık/kapalı fark etmeksizin dünün eski takvim kayıtlarını temizle
    clearYesterdayCalendarEvents(bugunTarih);

    // Vakit anahtarını küçük harfe ve standart formata getiriyoruz
    QString vakitKey = m_currentScheduledVakit.toLower();

    bool notifyEnabled = m_settings.value("notifications/" + vakitKey, false).toBool();

    if (notifyEnabled) {
        // Dil ayarını alıyoruz (varsayılan: "en", alternatifler: "tr", "ar")
        QString lang = QLocale::system().name().left(2).toLower();

        QString title;
        QString body;

        if (lang == "tr") {
            title = "Namaz Vakitleri";

            QHash<QString, QString> trVakitler;
            trVakitler["imsak"]  = QString::fromUtf8("İMSAK");
            trVakitler["gunes"]  = QString::fromUtf8("GÜNEŞ");
            trVakitler["ogle"]   = QString::fromUtf8("ÖĞLE");
            trVakitler["ikindi"] = QString::fromUtf8("İKİNDİ");
            trVakitler["aksam"]  = QString::fromUtf8("AKŞAM");
            trVakitler["yatsi"]  = QString::fromUtf8("YATSI");

            QString vakitAdi = trVakitler.value(vakitKey, m_currentScheduledVakit);
            body = QString("%1 Vakti!").arg(vakitAdi);
        }
        else if (lang == "ar") {
            title = QString::fromUtf8("أوقات الصلاة");

            QHash<QString, QString> arVakitler;
            arVakitler["imsak"]  = QString::fromUtf8("الفجر");
            arVakitler["gunes"]  = QString::fromUtf8("الشروق");
            arVakitler["ogle"]   = QString::fromUtf8("الظهر");
            arVakitler["ikindi"] = QString::fromUtf8("العصر");
            arVakitler["aksam"]  = QString::fromUtf8("المغرب");
            arVakitler["yatsi"]  = QString::fromUtf8("العشاء");

            QString vakitAdi = arVakitler.value(vakitKey, m_currentScheduledVakit);
            body = QString::fromUtf8("وقت %1!").arg(vakitAdi);
        }
        else { // Varsayılan: İngilizce ("en")
            title = "Prayer Times";

            QHash<QString, QString> enVakitler;
            enVakitler["imsak"]  = "FAJR";
            enVakitler["gunes"]  = "SUNRISE";
            enVakitler["ogle"]   = "DHUHR";
            enVakitler["ikindi"] = "ASR";
            enVakitler["aksam"]  = "MAGHRIB";
            enVakitler["yatsi"]  = "ISHA";

            QString vakitAdi = enVakitler.value(vakitKey, m_currentScheduledVakit);
            body = QString("%1 Time!").arg(vakitAdi);
        }

        bb::platform::Notification::deleteAllFromInbox();
        // 1. Hub Bildirimi Gönder
        bb::platform::Notification *n = new bb::platform::Notification(this);
        n->setTitle(title);
        n->setBody(body);
        n->notify();
        qDebug() << "[PRAYER_SERVICE] Hub bildirimi gonderildi (" << lang << "):" << title << "-" << body;

        // 2. Takvim İşlemleri (Yaklaşım A: yarın verisi varsa oluşturur; yoksa ayın 2'si paket indiğinde topluca telafi edilir)
        handleCalendarForVakit(m_currentScheduledVakit, m_tomorrowsTimesForSchedule, bugunTarih);
    } else {
        qDebug() << "[PRAYER_SERVICE]" << m_currentScheduledVakit << "icin bildirimler QSettings'te kapali.";
    }

    // İşlem bitti, zaman kaybetmeden BİR SONRAKİ VAKİT için timer kurulur
    scheduleNextPrayerTimer();
}

void Service::handleInvoke(const bb::system::InvokeRequest & request)
{
    if (request.action().compare("com.example.PrayerTimesService.RESET") == 0) {
        qDebug() << "[PRAYER_SERVICE] Invoke alindi:" << request.action();
        m_retryTimer->stop();
        scheduleNextPrayerTimer();
    }
}

void Service::clearNotification()
{
    qDebug() << "[PRAYER_SERVICE] triggerNotification tetiklendi.";
    QTimer::singleShot(2000, this, SLOT(onTimeout()));
}

void Service::onTimeout()
{
    qDebug() << "[PRAYER_SERVICE] onTimeout: Bildirim kutusu temizleniyor.";
    bb::platform::Notification::clearEffectsForAll();
}

void Service::onGlobalSslErrors(QNetworkReply *reply, const QList<QSslError> &errors) {
    Q_UNUSED(errors);
    if (reply) {
        reply->ignoreSslErrors();
    }
}

void Service::clearYesterdayCalendarEvents(const QDate &bugunTarih)
{
    CalendarService calendarService;
    EventSearchParameters params;
    params.setStart(QDateTime(bugunTarih.addDays(-3), QTime(0, 0, 0)));
    params.setEnd(QDateTime(bugunTarih.addDays(-1), QTime(23, 59, 59)));
    params.setDetails(DetailLevel::Full);

    QList<CalendarEvent> events = calendarService.events(params);
    foreach (const CalendarEvent &ev, events) {
        if (ev.body() == "PrayerAppEvent") {
            calendarService.deleteEvent(ev);
        }
    }
}

void Service::handleCalendarForVakit(const QString &vakit, const QVariantMap &tomorrowsTimes, const QDate &bugunTarih)
{
    CalendarService calendarService;
    m_settings.sync();

    QString vakitKey = vakit.toLower();

    // --- YARINKİ GÜN İÇİN İLGİLİ VAKTİ OLUŞTUR (Yaklaşım A: Yarın verisi mevcutsa) ---
    if (tomorrowsTimes.isEmpty()) return;

    QString yarinVakitSaatiStr = tomorrowsTimes.value(vakitKey).toString();
    if (yarinVakitSaatiStr.isEmpty()) return;

    QTime yarinVakitSaati = QTime::fromString(yarinVakitSaatiStr, "HH:mm");
    if (!yarinVakitSaati.isValid()) return;

    QDate yarin = bugunTarih.addDays(1);
    QDateTime eventStart(yarin, yarinVakitSaati);

    QList<CalendarFolder> folders = calendarService.folders();
    if (folders.isEmpty()) return;

    CalendarFolder targetFolder = folders.first();
    foreach (const CalendarFolder &f, folders) {
        if (!f.isReadOnly()) { targetFolder = f; break; }
    }

    // Sistem/Uygulama diline göre takvim başlığını seçiyoruz
    QString lang = QLocale::system().name().left(2).toLower();
    QString subject;

    if (lang == "tr") {
        QHash<QString, QString> trVakitler;
        trVakitler["imsak"]  = QString::fromUtf8("İmsak");
        trVakitler["gunes"]  = QString::fromUtf8("Güneş");
        trVakitler["ogle"]   = QString::fromUtf8("Öğle");
        trVakitler["ikindi"] = QString::fromUtf8("İkindi");
        trVakitler["aksam"]  = QString::fromUtf8("Akşam");
        trVakitler["yatsi"]  = QString::fromUtf8("Yatsı");

        QString vakitAdi = trVakitler.value(vakitKey, vakit);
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

        QString vakitAdi = arVakitler.value(vakitKey, vakit);
        subject = QString::fromUtf8("وقت  %1").arg(vakitAdi);
    }
    else { // English / Default
        QHash<QString, QString> enVakitler;
        enVakitler["imsak"]  = QString::fromUtf8("Fajr");
        enVakitler["gunes"]  = QString::fromUtf8("Sunrise");
        enVakitler["ogle"]   = QString::fromUtf8("Dhuhr");
        enVakitler["ikindi"] = QString::fromUtf8("Asr");
        enVakitler["aksam"]  = QString::fromUtf8("Maghrib");
        enVakitler["yatsi"]  = QString::fromUtf8("Isha");

        QString vakitAdi = enVakitler.value(vakitKey, vakit);
        subject = QString::fromUtf8("%1 Time").arg(vakitAdi);
    }

    // Çift etkinlik (duplikasyon) engelleme
    if (hasPrayerEventOnDate(calendarService, yarin, subject, eventStart)) {
        qDebug() << "[PRAYER_SERVICE] Takvimde zaten mevcut, atlaniyor:" << yarin.toString("yyyy-MM-dd") << subject;
        return;
    }

    CalendarEvent ev;
    ev.setSubject(subject);
    ev.setStartTime(eventStart);

    int userDurationMinutes = m_settings.value("durations/" + vakitKey, 15).toInt();
    ev.setEndTime(eventStart.addSecs(userDurationMinutes * 60));

    ev.setBody("PrayerAppEvent"); // Silme işlemi için tek referansımız
    ev.setAccountId(targetFolder.accountId());
    ev.setFolderId(targetFolder.id());
    ev.setBusyStatus(bb::pim::calendar::BusyStatus::Busy);

    int userReminderMinutes = m_settings.value("reminders/" + vakitKey, 15).toInt();
    ev.setReminder(userReminderMinutes);

    calendarService.createEvent(ev);
}


void Service::fetchPrayerTimes() {
    if (m_isFetching) return;

    m_settings.sync();
    QString districtId = m_settings.value("selected_district_id").toString();
    if (districtId.isEmpty()) return;

    m_isFetching = true;
    QUrl url(m_serverUrl + "/times/" + districtId + "/monthly");
    QNetworkRequest request(url);
    request.setRawHeader("Accept", "application/json");
    QNetworkReply *reply = m_networkManager->get(request);
    connect(reply, SIGNAL(finished()), this, SLOT(onPrayerTimesReply()));
}

void Service::onPrayerTimesReply() {
    m_isFetching = false;
    QNetworkReply *reply = qobject_cast<QNetworkReply*>(sender());
    if (!reply) return;

    const QString ERROR_NOTIF_KEY = "prayer_times_download_error";

    if (reply->error() == QNetworkReply::NoError) {
        QByteArray responseData = reply->readAll();
        JsonDataAccess jda;

        QVariantMap root = jda.loadFromBuffer(responseData).toMap();
        QVariantList dataList = root["data"].toList();

        if (!dataList.isEmpty()) {
            QVariantList mergedList = mergeAndSaveMonthlyData(dataList);
            qDebug() << "[PRAYER_SERVICE] Aylik veri atomik olarak kaydedildi. Toplam gun:" << mergedList.size();

            // Başarılı indirme yapıldığı için varsa ekrandaki/Hub'daki hata bildirimini kaldır
            bb::platform::Notification::clearEffectsForAll();
            bb::platform::Notification::deleteFromInbox(ERROR_NOTIF_KEY);

            // Yaklaşım A: Mevcut ve yeni gelen tüm geçerli günler (ör. Ayın 2'si + Ayın 3'ü) için takvim etkinliklerini tamamla
            scheduleBatchNotifications(mergedList);

            // KISIR DÖNGÜ KONTROLÜ: İhtiyaç duyulan tarih (bugün veya Yatsı geçtiyse yarın) gerçekten listede var mı?
            QDateTime now = QDateTime::currentDateTime();
            QDate today = now.date();
            QString todayStr = today.toString("yyyy-MM-dd");
            QString tomorrowStr = today.addDays(1).toString("yyyy-MM-dd");

            QVariantMap todaysTimes;
            QVariantMap tomorrowsTimes;
            foreach (const QVariant &gun, mergedList) {
                QVariantMap gunMap = gun.toMap();
                QString dStr = gunMap.value("date").toString().left(10);
                if (dStr == todayStr) todaysTimes = gunMap.value("times").toMap();
                else if (dStr == tomorrowStr) tomorrowsTimes = gunMap.value("times").toMap();
            }

            bool todayHasUpcoming = false;
            if (!todaysTimes.isEmpty()) {
                QStringList vakitler;
                vakitler << "imsak" << "gunes" << "ogle" << "ikindi" << "aksam" << "yatsi";
                foreach (const QString &v, vakitler) {
                    QTime vt = QTime::fromString(todaysTimes.value(v).toString(), "HH:mm");
                    if (vt.isValid() && QDateTime(today, vt) > now) {
                        todayHasUpcoming = true;
                        break;
                    }
                }
            }

            bool satisfied = !todaysTimes.isEmpty() && (todayHasUpcoming || !tomorrowsTimes.isEmpty());
            if (satisfied) {
                m_retryTimer->stop();
                scheduleNextPrayerTimer();
            } else {
                // API hâlâ eski paketi döndürdü (ör. UTC saat farkı nedeniyle henüz yeni pakete geçmedi)
                int retryMs = 20 * 60 * 1000; // 20 dakika sonra kontrollü tekrar dene
                if (today.day() == 1 && !todaysTimes.isEmpty()) {
                    QDateTime dayTwoMidnight(today.addDays(1), QTime(0, 5, 0));
                    qint64 diff = now.msecsTo(dayTwoMidnight);
                    if (diff > 60000) retryMs = static_cast<int>(diff);
                }
                qDebug() << "[PRAYER_SERVICE] API yanitinda hedef tarih henuz yok. Sonsuz dongu engellendi, retry (ms):" << retryMs;
                m_retryTimer->start(retryMs);
            }
        } else {
            qDebug() << "[PRAYER_SERVICE] API bos veri dondurdu, 15 dk sonra tekrar denenecek.";
            m_retryTimer->start(15 * 60 * 1000);
        }
    } else {
        qDebug() << "[PRAYER_SERVICE] Network Hatasi:" << reply->errorString() << "- 10 dk sonra tekrar denenecek.";

        bb::platform::Notification n(ERROR_NOTIF_KEY);
        n.setTitle("Prayer Times");
        n.setBody("Failed to download prayer times!");
        n.notify();

        m_retryTimer->start(10 * 60 * 1000);
    }

    reply->deleteLater();
}

void Service::scheduleBatchNotifications(const QVariantList &dataList)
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

        if (hasPrayerEventOnDate(calendarService, hedefTarih, subject, eventStart)) {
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

bool Service::getNotificationSetting(const QString &vakit, bool defaultValue) {
    return m_settings.value("notifications/" + vakit, defaultValue).toBool();
}
