#include "controller.h"
#include "activitymodel.h"
#include "avatarpuppet.h"
#include "avatardefinition.h"
#include "avatarcatalog.h"
#include "citations.h"
#include <QJSValue>
#include <qqml.h>
#include <LayerShellQt/Window>
#include <QApplication>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QWheelEvent>
#include <QTextBlock>
#include <QTextFragment>
#include <QTextCursor>
#include <QTextTable>
#include <QFontMetricsF>
#include <QRegularExpression>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QDir>
#include <QFile>
#include <QScreen>
#include <QSettings>
#include <QClipboard>
#include <QMimeData>
#include <QDesktopServices>
#include <QFileDialog>
#include <QMenu>
#include <QStandardPaths>
#include <QImage>
#include <QPainter>
#include <QPalette>
#include <QPainterPath>
#include <QLineF>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QFileInfo>
#include <QLockFile>
#include <QSysInfo>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <signal.h>
#include "placement.h"
#include "avatarstartup.h"

bool Controller::trustedBroker(qintptr descriptor,uint expectedUid){
    struct ucred peer{};socklen_t length=sizeof(peer);
    return descriptor>=0&&::getsockopt(int(descriptor),SOL_SOCKET,SO_PEERCRED,&peer,&length)==0&&length==sizeof(peer)&&peer.uid==expectedUid;
}
// Mirrors the broker's check: the directory is a real directory owned by this user,
// and no ancestor lets another user rename a component away (writable ancestors must
// be sticky, and every component must be owned by root or this user).
bool Controller::privateRuntime(const QString &path){
    const uid_t uid=::getuid();
    const QString canonical=QFileInfo(path).canonicalFilePath();
    struct stat leaf{};
    if(canonical.isEmpty()||::lstat(QFile::encodeName(path).constData(),&leaf)!=0||S_ISLNK(leaf.st_mode)||!S_ISDIR(leaf.st_mode)||leaf.st_uid!=uid)return false;
    QString current=canonical;
    while(current!="/"&&!current.isEmpty()){
        const QString parent=QFileInfo(current).path();
        struct stat item{},container{};
        if(::lstat(QFile::encodeName(current).constData(),&item)!=0||::lstat(QFile::encodeName(parent).constData(),&container)!=0)return false;
        if(item.st_uid!=0&&item.st_uid!=uid)return false;
        if((container.st_mode&(S_IWGRP|S_IWOTH))&&!(container.st_mode&S_ISVTX))return false;
        current=parent;
    }
    return true;
}
static QByteArray hyprQuery(const QByteArray &command){
    QLocalSocket socket;
    QString path=qEnvironmentVariable("XDG_RUNTIME_DIR")+"/hypr/"+qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE")+"/.socket.sock";
    socket.connectToServer(path);if(!socket.waitForConnected(50))return {};
    socket.write(command);socket.waitForBytesWritten(50);
    QByteArray response;
    while(socket.waitForReadyRead(50)){response+=socket.readAll();if(socket.state()!=QLocalSocket::ConnectedState)break;}
    response+=socket.readAll();return response;
}
static bool hyprLua(){static const bool lua=hyprQuery("/eval assert(hl and hl.dsp)").trimmed()=="ok";return lua;}
static void hyprDispatch(const QByteArray &lua,const QByteArray &legacy){
    hyprQuery(hyprLua()?"/dispatch "+lua:"/dispatch "+legacy);
}
// A named runtime rule for one of PAL's own windows; it lasts until the compositor reloads.
static void hyprRule(const QByteArray &lua,const QByteArray &legacy){
    hyprQuery(hyprLua()?"/eval "+lua:"/keyword "+legacy);
}

Controller::Controller(QString root,bool overlay,QObject *parent):QObject(parent),m_root(root),m_overlay(overlay) {
    static const int avatarType=qmlRegisterType<AvatarPuppet>("PAL.Native",1,0,"AvatarPuppet");
    Q_UNUSED(avatarType);
    static const int activityType=qmlRegisterType<ActivityModel>("PAL.Native",1,0,"ActivityModel");
    Q_UNUSED(activityType);
    m_replies.setSourceModel(&m_transcript);m_activity.setSourceModel(&m_transcript);
    connect(&m_activity,&QAbstractItemModel::rowsInserted,this,&Controller::activityChanged);
    connect(&m_activity,&QAbstractItemModel::rowsRemoved,this,&Controller::activityChanged);
    connect(&m_activity,&QAbstractItemModel::modelReset,this,&Controller::activityChanged);
    QFile f(m_root+"/assets/motions.json"); if(f.open(QIODevice::ReadOnly))m_animations=QJsonDocument::fromJson(f.readAll()).object().toVariantMap();
    QFile rigFile(m_root+"/assets/"+m_animations.value("rig","pal-rig.json").toString());
    if(rigFile.open(QIODevice::ReadOnly))m_animations.insert("puppet",QJsonDocument::fromJson(rigFile.readAll()).object().toVariantMap());
    const auto baseRig=m_animations.value("puppet").toMap();
    const auto resolvedBase=AvatarDefinition::resolve(baseRig);
    m_animations.insert("puppet",resolvedBase.definition);
    auto catalog=AvatarCatalog::load(m_root+"/assets/avatars.json");
    if(!catalog.error.isEmpty()) {
        qWarning()<<catalog.error;
        catalog=AvatarCatalog::load(":/assets/avatars.json");
    }
    if(!catalog.error.isEmpty())qFatal("Invalid embedded avatar manifest: %s",qPrintable(catalog.error));
    m_avatarCatalog=catalog.entries.toVariantList();m_defaultAvatar=catalog.defaultId;
    m_avatarAliases=catalog.aliases;m_themes=catalog.palettes;
    {
        for(const auto &value:catalog.entries){
            auto entry=value.toObject().toVariantMap();
            QVariantMap overrides;
            const QString overrideFile=entry.take("rig").toString();
            if(!overrideFile.isEmpty()){
                QFile file(m_root+"/assets/"+overrideFile);
                if(!file.open(QIODevice::ReadOnly))continue;
                overrides=QJsonDocument::fromJson(file.readAll()).object().toVariantMap();
                if(overrides.isEmpty())continue;
            }
            const auto resolved=AvatarDefinition::resolve(baseRig,overrides);
            if(!resolved.error.isEmpty()){qWarning()<<"Invalid avatar"<<entry.value("id")<<resolved.error;continue;}
            const auto definition=resolved.definition;
            // The catalog is checked from each atlas's header, never by decoding every atlas at
            // startup; the build's asset checks decode them all. The selected avatar is decoded when
            // shown, and one whose artwork then fails is set aside (avatarFailed).
            AvatarPuppet check;
            check.setValidationOnly(true);
            check.setDefinition(definition);
            check.setSource(QUrl::fromLocalFile(m_root+"/assets/"+definition.value("texture").toString()));
            if(!check.ready()||!QFileInfo::exists(m_root+"/assets/"+entry.value("portrait").toString()))continue;
            const auto still = QStringLiteral("/pal/avatar-startup/") + entry.value("id").toString() + ".png";
            if (QFile::exists(":" + still)) entry.insert("still", QStringLiteral("qrc:") + still);
            entry.insert("puppet",definition);m_avatars.append(entry);
        }
    }
    if(m_avatars.isEmpty())for(const auto &value:m_avatarCatalog) {
        auto entry=value.toMap();if(entry.value("id").toString()!=m_defaultAvatar)continue;
        entry.insert("puppet",m_animations.value("puppet"));m_avatars.append(entry);break;
    }
    applyTheme();
    m_director=MotionDirector(m_animations);m_reactionClock.start();
    m_clock.start();
    // Tests shorten these; the defaults tolerate a busy machine without flagging a healthy broker.
    const auto timing=[](const char *name,qint64 fallback){const qint64 value=qEnvironmentVariableIntValue(name);return value>0?value:fallback;};
    m_liveness.setInterval(int(timing("PAL_UI_PING_MS",5000)));m_unresponsiveMs=timing("PAL_UI_UNRESPONSIVE_MS",15000);m_requestDeadlineMs=timing("PAL_UI_REQUEST_DEADLINE_MS",30*60*1000);
    connect(&m_liveness,&QTimer::timeout,this,&Controller::checkLiveness);
    connect(&m_socket,&QLocalSocket::readyRead,this,&Controller::receive);
    connect(&m_socket,&QLocalSocket::connected,this,[this]{
        m_retry.stop();m_buffer.clear();
        // Authenticate the server before any request is written: a socket owned by
        // another user is never treated as PAL's broker.
        if(!trustedBroker(m_socket.socketDescriptor(),::getuid())){
            m_socket.abort();notify("PAL refused a broker socket owned by another user.");m_retry.start(1500);return;
        }
        ++m_connectionGeneration;
        m_disconnected.invalidate();
        m_responsive=true;m_pingRequest=-1;m_lastInbound.start();m_liveness.start();
        m_stateAuthoritative=false;m_stateRecoveryFailed=false;m_hydrationRetries=0;m_needsSubscribe=true;
        abandonCandidate();
        sendSubscribe();emit stateChanged();
    });
    connect(&m_socket,&QLocalSocket::disconnected,this,[this]{
        // Every request in flight ends exactly once; none is replayed, since its
        // outcome is unknown. Framing restarts with the next connection.
        ++m_connectionGeneration;
        for(auto &pending:m_pendingRealtimeStarts)pending.invalidated=true;
        stopRealtimeAudioInternal(false,false,QStringLiteral("disconnected"));
        abandonCandidate();m_subscribeRequest=-1;m_stateReloadRequest=-1;m_needsSubscribe=false;
        m_buffer.clear();m_liveness.stop();m_pingRequest=-1;m_responsive=true;failPendingRequests("Connection lost; the operation outcome was not confirmed.");
        if(!m_disconnected.isValid())m_disconnected.start();
        stopRoaming(false);refreshMotion();emit stateChanged();m_retry.start(1500);
    });
    connect(&m_socket,&QLocalSocket::errorOccurred,this,[this](QLocalSocket::LocalSocketError error){
        if(!m_disconnected.isValid())m_disconnected.start();
        // A delayed retry can find the original broker already listening. Relaunch only
        // after this connection actually failed, with enough spacing for a slow start.
        const bool unavailable=error==QLocalSocket::ServerNotFoundError||error==QLocalSocket::ConnectionRefusedError;
        if(unavailable&&!m_overlay&&m_disconnected.elapsed()>=6000&&(!m_lastLaunch.isValid()||m_lastLaunch.elapsed()>=15000))
            launchBroker(false);
        m_retry.start(1500);emit stateChanged();
    });
    connect(&m_retry,&QTimer::timeout,this,&Controller::connectBroker);
    m_toastTimer.setSingleShot(true); connect(&m_toastTimer,&QTimer::timeout,this,[this]{m_toast.clear();emit toastChanged();});
    m_motionTimer.setTimerType(Qt::PreciseTimer);m_motionTimer.setSingleShot(true); connect(&m_motionTimer,&QTimer::timeout,this,&Controller::restoreMotion);
    m_idleTimer.setSingleShot(true);connect(&m_idleTimer,&QTimer::timeout,this,[this]{if(m_director.idle())publishMotion();});
    m_successTimer.setSingleShot(true);m_successTimer.setInterval(450);
    connect(&m_successTimer,&QTimer::timeout,this,[this]{
        const auto c=m_director.context();
        if(c.busy||c.waiting||c.problem)return;
        for(const auto &entry:m_state.value("sessions").toList()){
            const auto s=entry.toMap();
            if(s.value("id").toString()==m_successSession&&s.value("status").toString()=="idle")
                playMotion(m_successSession==m_tenderSession?"tender":"celebrate");
        }
    });
    m_quitStopTimer.setSingleShot(true);m_quitStopTimer.setInterval(10000);
    connect(&m_quitStopTimer,&QTimer::timeout,this,[this]{failQuitStop("PAL could not confirm that every session stopped. PAL is still open so you can retry or keep watching them.");});
    m_overlayRestartTimer.setSingleShot(true);
    connect(&m_overlayRestartTimer,&QTimer::timeout,this,[this]{launchOverlay(false);});
    m_realtimeDrain.setSingleShot(true);
    connect(&m_realtimeDrain,&QTimer::timeout,this,&Controller::scheduleRealtimePlaybackComplete);
    m_realtimeStartTimer.setSingleShot(true);
    connect(&m_realtimeStartTimer,&QTimer::timeout,this,[this]{
        if(!m_realtimeSession.isEmpty()&&!m_realtimeAudioReadyEmitted)
            failRealtimeAudio(m_realtimeGeneration,QStringLiteral("PAL could not start realtime audio in time."));
    });
    m_roamTimer.setInterval(200);
    connect(&m_roamTimer,&QTimer::timeout,this,&Controller::roam);
    connect(qApp,&QGuiApplication::screenRemoved,this,[this]{stopRoaming(false);m_screen=nullptr;m_placedPosition.clear();syncPet();refreshMotion();});
    connect(qApp,&QGuiApplication::screenAdded,this,[this]{m_placedPosition.clear();syncPet();});
}
Controller::~Controller(){
    m_retry.stop();m_roamTimer.stop();m_motionTimer.stop();m_idleTimer.stop();m_toastTimer.stop();m_successTimer.stop();m_liveness.stop();m_realtimeStartTimer.stop();
    cancelBrokerLaunch(true);
    QObject::disconnect(&m_socket,nullptr,this,nullptr);
    stopRealtimeAudioInternal(false,true);stopOverlay();
    if(m_panel)QObject::disconnect(m_panel,nullptr,this,nullptr);
    if (m_tray) {
        auto *menu = m_tray->contextMenu();
        m_tray->setContextMenu(nullptr);
        delete menu;
    }
    delete m_petMirror;
    delete m_bubble;m_bubble=nullptr;delete m_panel;m_panel=nullptr;delete m_pet;m_pet=nullptr;
    m_socket.abort();
}
QString Controller::assetPath()const{return QUrl::fromLocalFile(m_root+"/assets/").toString();}
QVariantMap Controller::avatar()const{
    const auto selected=canonicalAvatar(m_state.value("settings").toMap().value("avatar").toString());
    if(!m_brokenAvatars.contains(selected))for(const auto &entry:m_avatars)if(entry.toMap().value("id").toString()==selected)return entry.toMap();
    if(!m_brokenAvatars.contains(m_defaultAvatar))for(const auto &entry:m_avatars)if(entry.toMap().value("id").toString()==m_defaultAvatar)return entry.toMap();
    for(const auto &entry:m_avatars)if(!m_brokenAvatars.contains(entry.toMap().value("id").toString()))return entry.toMap();
    return m_avatars.first().toMap();
}
void Controller::avatarFailed(const QString &texture,const QString &error){
    // Artwork that passed the header check but cannot be drawn: that avatar is set aside, the next
    // usable one is shown, and chat is unaffected. A switch passes through moments when the atlas and
    // its definition belong to different avatars, so a report counts only for the avatar on show and
    // only once a full load of its artwork confirms the failure.
    const auto shown=avatar();const auto id=shown.value("id").toString();
    const auto definition=shown.value("puppet").toMap();
    if(definition.value("texture").toString()!=texture||m_brokenAvatars.contains(id))return;
    int usable=0;for(const auto &entry:m_avatars)if(!m_brokenAvatars.contains(entry.toMap().value("id").toString()))++usable;
    if(usable<2)return; // Nothing else could be shown.
    AvatarPuppet check;check.setDefinition(definition);check.setSource(QUrl::fromLocalFile(m_root+"/assets/"+texture));
    if(check.ready())return;
    m_brokenAvatars.insert(id);qWarning()<<"Avatar artwork could not be loaded"<<id<<error<<check.error();
    notify(QStringLiteral("The %1 avatar's artwork could not be loaded, so %2 is shown instead.").arg(shown.value("label",id).toString(),avatar().value("label").toString()));
    emit avatarChanged();
}
QString Controller::assistantName()const{
    const auto name=m_state.value("settings").toMap().value("assistantName").toString().trimmed();
    return name.isEmpty()?QStringLiteral("PAL"):name;
}
// The same resolution as the broker's paths(), including its private /tmp fallback.
QString Controller::runtimePath()const{
    QString override=qEnvironmentVariable("PAL_RUNTIME_DIR");
    if(override.isEmpty())override=qEnvironmentVariable("CERE_RUNTIME_DIR");
    if(!override.isEmpty())return QDir(override).absolutePath();
    const QString runtime=qEnvironmentVariable("XDG_RUNTIME_DIR");
    return (runtime.isEmpty()?QDir::tempPath()+"/pal-"+QString::number(::getuid()):runtime)+"/pal";
}
// The installed service owns the broker, unless an isolated state or runtime directory is in use.
bool Controller::managedBroker()const{
    const auto userData=QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    const bool installed=(m_root=="/usr/share/pal"&&QFile::exists("/usr/lib/systemd/user/pal-broker.service"))||
        (m_root==userData+"/pal"&&QFile::exists(userData+"/systemd/user/pal-broker.service"));
    return installed&&qEnvironmentVariable("PAL_STATE_DIR").isEmpty()&&qEnvironmentVariable("PAL_RUNTIME_DIR").isEmpty()
        &&qEnvironmentVariable("CERE_STATE_DIR").isEmpty()&&qEnvironmentVariable("CERE_RUNTIME_DIR").isEmpty();
}
void Controller::launchBrokerDirect(){
    QProcess broker;broker.setProgram(QStandardPaths::findExecutable("node"));broker.setArguments({m_root+"/broker/main.ts"});broker.setStandardOutputFile(QProcess::nullDevice());broker.setStandardErrorFile(QProcess::nullDevice());broker.startDetached();
}
void Controller::cancelBrokerLaunch(bool synchronous){
    ++m_brokerLaunchGeneration;
    m_brokerLaunchTimer.stop();
    QObject::disconnect(&m_brokerLaunchTimer,nullptr,this,nullptr);
    if(auto *proc=m_brokerLaunchProcess.data()){
        m_brokerLaunchProcess=nullptr;
        retireRealtimeProcess(proc,synchronous);
    }
}
void Controller::startBrokerServiceStep(quint64 generation,bool afterImport){
    if(generation!=m_brokerLaunchGeneration)return;
    const QString systemctl=QStandardPaths::findExecutable("systemctl");
    if(systemctl.isEmpty()){launchBrokerDirect();return;}
    auto *service=new QProcess(this);
    m_brokerLaunchProcess=service;
    m_brokerLaunchTimer.setSingleShot(true);
    QObject::disconnect(&m_brokerLaunchTimer,nullptr,this,nullptr);
    auto finishStep=[this,service,generation](bool managedOk){
        if(generation!=m_brokerLaunchGeneration||m_brokerLaunchProcess.data()!=service)return;
        m_brokerLaunchTimer.stop();
        m_brokerLaunchProcess=nullptr;
        retireRealtimeProcess(service,false);
        if(managedOk){m_brokerLaunchManagedConfirmed=true;return;}
        if(!m_brokerLaunchManagedConfirmed)launchBrokerDirect();
    };
    connect(service,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,[finishStep](int code,QProcess::ExitStatus status){
        finishStep(status==QProcess::NormalExit&&code==0);
    });
    connect(service,&QProcess::errorOccurred,this,[finishStep](QProcess::ProcessError error){
        if(error==QProcess::FailedToStart)finishStep(false);
    });
    connect(&m_brokerLaunchTimer,&QTimer::timeout,this,[finishStep]{finishStep(false);});
    m_brokerLaunchTimer.start(3000);
    Q_UNUSED(afterImport);
    service->start(systemctl,{"--user","start","--no-block","pal-broker.service"});
}
// Broker is independent of the UI. Development launches use the same entry point as the service;
// a second broker for the same runtime waits for the first one's lock and leaves it running.
void Controller::launchBroker(bool initial){
    // Avoid a second concurrent launch from the broker retry timer while an earlier attempt is still running.
    if(!initial&&m_brokerLaunchProcess&&m_brokerLaunchProcess->state()!=QProcess::NotRunning)return;
    // Never fall back to a direct launch after managed systemd startup already succeeded unless overridden.
    if(!initial&&m_brokerLaunchManagedConfirmed&&managedBroker()){
        m_lastLaunch.start();
        cancelBrokerLaunch(false);
        startBrokerServiceStep(m_brokerLaunchGeneration,false);
        return;
    }
    m_lastLaunch.start();
    cancelBrokerLaunch(false);
    const quint64 generation=m_brokerLaunchGeneration;
    if(!managedBroker()){launchBrokerDirect();return;}
    if(!initial){startBrokerServiceStep(generation,false);return;}
    const QString systemctl=QStandardPaths::findExecutable("systemctl");
    if(systemctl.isEmpty()){launchBrokerDirect();return;}
    auto *envProc=new QProcess(this);
    m_brokerLaunchProcess=envProc;
    m_brokerLaunchTimer.setSingleShot(true);
    QObject::disconnect(&m_brokerLaunchTimer,nullptr,this,nullptr);
    auto proceed=[this,envProc,generation]{
        if(generation!=m_brokerLaunchGeneration||m_brokerLaunchProcess.data()!=envProc)return;
        m_brokerLaunchTimer.stop();
        m_brokerLaunchProcess=nullptr;
        retireRealtimeProcess(envProc,false);
        startBrokerServiceStep(generation,true);
    };
    connect(envProc,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,[proceed](int,QProcess::ExitStatus){proceed();});
    connect(envProc,&QProcess::errorOccurred,this,[proceed](QProcess::ProcessError error){if(error==QProcess::FailedToStart)proceed();});
    connect(&m_brokerLaunchTimer,&QTimer::timeout,this,proceed);
    m_brokerLaunchTimer.start(2000);
    envProc->start(systemctl,{"--user","import-environment","WAYLAND_DISPLAY","DISPLAY","HYPRLAND_INSTANCE_SIGNATURE"});
}
static QIcon companionTrayIcon() {
    const QImage face(QStringLiteral(":/pal/brand/pal_face_icon.png"));
    QIcon icon;
    // StatusNotifier hosts choose from the pixel sizes advertised by QIcon.
    for (const int size : {16, 22, 24, 32, 48, 64, 96, 128})
        icon.addPixmap(QPixmap::fromImage(face.scaled(size, size, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
    return icon;
}
void Controller::launchOverlay(bool toggle){
    if(!m_overlayProcess||m_overlayProcess->state()!=QProcess::NotRunning)return;
    m_overlayRestartTimer.stop();m_stoppingOverlay=false;
    QStringList arguments{"--overlay","--root",m_root};
    // `--toggle` is a one-shot request from the invoking CLI. A recovered host subscribes to the
    // same broker state, but must not replay that user action and close a panel the first host opened.
    if(toggle)arguments<<"--toggle";
    m_overlayProcess->setArguments(arguments);
    m_overlayUptime.invalidate();
    m_overlayProcess->start();
}
void Controller::scheduleOverlayRestart(){
    if(m_stoppingOverlay||!m_overlayProcess||m_overlayRestartTimer.isActive())return;
    // A host which stayed up for a minute was not part of the previous crash burst. Each burst is
    // still bounded: after three failed recoveries the workspace stays alive without spinning.
    if(m_overlayUptime.isValid()&&m_overlayUptime.elapsed()>=60000)m_overlayRestartAttempts=0;
    const int retryLimit=int(m_overlayRestartDelays.size());
    if(m_overlayRestartAttempts>=retryLimit){
        qCritical("PAL overlay stopped repeatedly; leaving the workspace running without further automatic restarts.");
        return;
    }
    const int delay=m_overlayRestartDelays.at(m_overlayRestartAttempts++);
    qWarning("PAL overlay stopped unexpectedly; restarting in %d ms (attempt %d of %d).",
             delay,m_overlayRestartAttempts,retryLimit);
    m_overlayRestartTimer.start(delay);
}
void Controller::stopOverlay(){
    m_stoppingOverlay=true;m_overlayRestartTimer.stop();
    if(!m_overlayProcess||m_overlayProcess->state()==QProcess::NotRunning)return;
    m_overlayProcess->terminate();
    if(!m_overlayProcess->waitForFinished(2000)){
        m_overlayProcess->kill();m_overlayProcess->waitForFinished(1000);
    }
}
void Controller::start(bool show,bool toggle,const QString &conversationFolder){
    m_pendingToggle=toggle;
    m_pendingConversationFolder=conversationFolder;
    if(!m_overlay){
        launchBroker(true);
        m_overlayProcess=new QProcess(this);m_overlayProcess->setProgram(qEnvironmentVariable("PAL_HOST_EXEC",QCoreApplication::applicationFilePath()));
        m_overlayProcess->setProcessChannelMode(QProcess::ForwardedChannels);
        connect(m_overlayProcess,&QProcess::started,this,[this]{m_overlayUptime.start();});
        connect(m_overlayProcess,&QProcess::finished,this,[this](int exitCode,QProcess::ExitStatus status){
            if(m_stoppingOverlay||(status==QProcess::NormalExit&&exitCode==0))return;
            scheduleOverlayRestart();
        });
        connect(m_overlayProcess,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            // Crashes also emit finished(); a process which could not start does not.
            if(error==QProcess::FailedToStart)scheduleOverlayRestart();
        });
        launchOverlay(toggle);
        m_tray=new QSystemTrayIcon(companionTrayIcon(),this);m_tray->setToolTip("PAL · your desktop companion");
        auto *menu = new QMenu();
        menu->addAction(tr("Open workspace"), this, [this] { expand(); });
        auto *visibility = menu->addAction(tr("Hide companion"), this, [this] {
            rpc("settings.update", {{"hidden", !m_state.value("settings").toMap().value("hidden").toBool()}});
        });
        menu->addSeparator();
        auto *pause = menu->addAction(tr("Pause AI actions"), this, [this] {
            rpc("settings.update", {{"paused", !m_state.value("settings").toMap().value("paused").toBool()}});
        });
        auto *remote = menu->addAction(tr("Disable remote access now"), this, [this] { rpc("remote.off", {}); });
        visibility->setObjectName("trayVisibility");
        pause->setObjectName("trayPause");
        const auto refreshActions = [this, visibility, pause, remote] {
            const auto settings = m_state.value("settings").toMap();
            visibility->setText(settings.value("hidden").toBool() ? tr("Show companion") : tr("Hide companion"));
            pause->setText(settings.value("paused").toBool() ? tr("Resume AI actions") : tr("Pause AI actions"));
            for (auto *action : {visibility, pause, remote}) action->setEnabled(connected());
        };
        connect(this, &Controller::stateChanged, menu, refreshActions);
        refreshActions();
        menu->addSeparator();
        menu->addAction(tr("Quit and keep sessions running"), this, [this] { quit(false); });
        menu->addAction(tr("Quit and stop sessions"), this, [this] { quit(true); });
        m_tray->setContextMenu(menu);
        m_tray->show();
        connect(m_tray, &QSystemTrayIcon::activated, this, [this](auto reason) {
            if (reason == QSystemTrayIcon::Trigger) expand();
        });
        if(show||!conversationFolder.isEmpty()) QTimer::singleShot(500,this,[this]{showWorkspace();});
    }
    connectBroker();
}
void Controller::connectBroker(){
    if(m_socket.state()==QLocalSocket::ConnectedState||m_socket.state()==QLocalSocket::ConnectingState)return;
    const auto runtime=runtimePath();
    if(QFileInfo::exists(runtime)&&!privateRuntime(runtime)){notify("PAL's runtime directory is not private to you; refusing to connect.");m_retry.start(5000);return;}
    m_socket.abort();m_socket.connectToServer(runtime+"/broker.sock");
}
void Controller::checkLiveness(){
    if(m_socket.state()!=QLocalSocket::ConnectedState){m_liveness.stop();return;}
    // A slow UI operation can delay both this timer and readyRead. Consume replies already waiting
    // before timing out the broker or its requests. Peek without consuming native bytes, then let
    // QLocalSocket own the read; an empty zero-time wait would itself report a socket timeout.
    const auto descriptor=m_socket.socketDescriptor();
    char waiting;
    if(m_socket.bytesAvailable()==0&&descriptor>=0&&::recv(int(descriptor),&waiting,1,MSG_PEEK|MSG_DONTWAIT)>0)
        m_socket.waitForReadyRead(0); // May synchronously emit readyRead and call receive().
    if(m_socket.bytesAvailable()>0)receive();
    if(m_socket.state()!=QLocalSocket::ConnectedState){m_liveness.stop();return;}
    const qint64 now=m_clock.elapsed();
    // A request the broker has not answered by its deadline ends as unconfirmed. Long jobs the user
    // started and can watch or cancel (a file transcription, a Satty edit) have no deadline.
    static const QSet<QString> longJobs{"transcription.importFile","screenshot.capture"};
    QList<int> expired;
    for(auto it=m_requests.cbegin();it!=m_requests.cend();++it)
        if(it.key()!=m_pingRequest&&!longJobs.contains(it->method)&&now-it->sent>=m_requestDeadlineMs)expired<<it.key();
    if(!expired.isEmpty())endRequests(expired,"PAL did not confirm this in time. It may still complete; nothing will be resent.","deadline");
    if(m_responsive&&m_lastInbound.elapsed()>=m_unresponsiveMs){
        m_responsive=false;
        ++m_connectionGeneration;
        for(auto &pending:m_pendingRealtimeStarts)pending.invalidated=true;
        stopRealtimeAudioInternal(false,false,QStringLiteral("unresponsive"));
        abandonCandidate();
        m_needsSubscribe=true;
        QList<int> pending=m_requests.keys();pending.removeAll(m_pingRequest);
        endRequests(pending,"PAL's session broker stopped responding before confirming this. It may still complete; nothing will be resent.","unresponsive");
        stopRoaming(false);refreshMotion();emit stateChanged();
        notify("PAL's session broker is not responding. Your drafts stay here.");
    }
    // One ping at a time, written directly: rpc() refuses new requests while the broker is unresponsive.
    if(m_pingRequest<0){
        m_pingRequest=++m_sequence;m_requests[m_pingRequest]={QStringLiteral("ping"),now};
        m_socket.write(QJsonDocument(QJsonObject{{"id",m_pingRequest},{"method","ping"},{"params",QJsonObject{}}}).toJson(QJsonDocument::Compact)+'\n');
    }
}
void Controller::endRequests(const QList<int> &ids,const QString &message,const QString &reason){
    for(const int id:ids){
        if(!m_requests.remove(id))continue;
        if(id==m_messagesRequest){m_messagesRequest=-1;m_liveMessages.clear();}
        if(id==m_olderRequest)m_olderRequest=-1;
        if(id==m_subscribeRequest){m_subscribeRequest=-1;m_needsSubscribe=true;}
        if(id==m_stateReloadRequest)m_stateReloadRequest=-1;
        if(m_candidate.active&&m_candidate.fieldRequests.contains(id)){
            const bool wasInitial=m_candidate.initialSubscribe;
            abandonCandidate();
            if(wasInitial)m_needsSubscribe=true;
        }
        m_pendingRealtimeStarts.remove(id);
        m_copies.remove(id);retainDeferredDraft(id);
        // An offline draft whose save went unconfirmed stays held, to be saved again or handed back.
        m_offlineFlushes.remove(id);
        if(m_quitStopRequests.contains(id))failQuitStop("PAL could not confirm that every session stopped. PAL is still open so you can retry or keep watching them.");
        emit result(id,QVariantMap{{"error",message},{"code","CONNECTION_LOST"},{"reason",reason}});
    }
}
void Controller::failPendingRequests(const QString &message){
    const auto pending=std::exchange(m_requests,{});
    // Offline flushes in flight ended with the connection; their conversations may flush again.
    m_messagesRequest=-1;m_olderRequest=-1;m_subscribeRequest=-1;m_stateReloadRequest=-1;
    m_pendingRealtimeStarts.clear();abandonCandidate();
    m_copies.clear();m_liveMessages.clear();m_offlineFlushes.clear();
    if(m_stopAndQuit)failQuitStop("PAL could not confirm that every session stopped. PAL is still open so you can retry or keep watching them.");
    for(const int id:m_deferredDrafts.keys())retainDeferredDraft(id);
    for(auto it=pending.cbegin();it!=pending.cend();++it)emit result(it.key(),QVariantMap{{"error",message},{"code","CONNECTION_LOST"}});
}
// Refetches the newest transcript page without clearing the selection or composer.
void Controller::reloadMessages(){
    m_liveMessages.clear();
    m_messagesRequest=m_selected.isEmpty()?-1:rpc("session.messages",{{"id",m_selected}});
}
void Controller::loadOlderMessages(){
    if(m_olderCursor<=0||m_olderRequest>=0||m_selected.isEmpty())return;
    m_olderRequest=rpc("session.messages",{{"id",m_selected},{"before",m_olderCursor}});
}
// Copies the complete stored text; a display copy may be shortened for transport.
void Controller::copyMessage(const QString &messageId){
    copySessionMessage(m_selected,messageId);
}
void Controller::copySessionMessage(const QString &sessionId,const QString &messageId,bool hideCitations){
    if(sessionId.isEmpty()||messageId.isEmpty()||!connected())return;
    const quint64 gen=++m_copyGeneration;
    const int id=rpc("session.messageText",{{"id",sessionId},{"messageId",messageId},{"offset",0}});
    if(id>=0){
        m_copies.insert(id,CopyState{gen,m_connectionGeneration,sessionId,messageId,{},false,0,-1,hideCitations,{}});
    }
}
QString Controller::displayText(const QString &text,bool showCitations) const{return showCitations?text:stripMemoryCitations(text);}
void Controller::openCompletion(const QString &completionId){
    for(const auto &entry:m_state.value("completions").toList()){
        const auto completion=entry.toMap();
        if(completion.value("id").toString()!=completionId)continue;
        select(completion.value("sessionId").toString());
        restorePanel();
        if(m_panel&&m_panel->rootObject())m_panel->rootObject()->setProperty("page",0);
        rpc("completion.dismiss",{{"id",completionId}});
        return;
    }
}
void Controller::openCompanionReply(const QString &replyId){
    for(const auto &entry:m_state.value("companionReplies").toList()){
        const auto reply=entry.toMap();
        if(reply.value("id").toString()!=replyId)continue;
        select(reply.value("sessionId").toString());
        restorePanel();
        if(m_panel&&m_panel->rootObject())m_panel->rootObject()->setProperty("page",0);
        rpc("companion.dismiss",{{"id",replyId}});
        return;
    }
}
// JavaScript leaves out what is undefined. Sent as null it is a value of its own, which many operations refuse.
static QVariant withoutUndefined(const QVariant &value){
    if(value.metaType()==QMetaType::fromType<QJSValue>())return withoutUndefined(value.value<QJSValue>().toVariant());
    if(value.metaType()==QMetaType::fromType<QVariantMap>()){
        QVariantMap kept;const auto map=value.toMap();
        for(auto entry=map.cbegin();entry!=map.cend();++entry)if(const auto item=withoutUndefined(entry.value());item.isValid())kept.insert(entry.key(),item);
        return kept;
    }
    if(value.metaType()==QMetaType::fromType<QVariantList>()){QVariantList kept;for(const auto &entry:value.toList())kept.append(withoutUndefined(entry));return kept;}
    return value;
}
int Controller::rpc(const QString &method,const QVariantMap &params){
    if(!connected()){notify("PAL is reconnecting to her session broker.");return -1;}
    const int id=++m_sequence;m_requests[id]={method,m_clock.elapsed()};
    m_socket.write(QJsonDocument(QJsonObject{{"id",id},{"method",method},{"params",QJsonObject::fromVariantMap(withoutUndefined(params).toMap())}}).toJson(QJsonDocument::Compact)+'\n');return id;
}
static QString normalizeDecimalRevision(const QVariant &value){
    QString digits;
    if(value.typeId()==QMetaType::QString){
        digits=value.toString().trimmed();
    }else if(value.canConvert<qlonglong>()){
        digits=QString::number(value.toLongLong());
    }else{
        return {};
    }
    if(digits.isEmpty())return {};
    for(const QChar ch:digits)if(!ch.isDigit())return {};
    int first=0;
    while(first+1<digits.size()&&digits.at(first)==QLatin1Char('0'))++first;
    return digits.mid(first);
}
static int compareDecimalRevision(const QVariant &a,const QVariant &b){
    const QString da=normalizeDecimalRevision(a),db=normalizeDecimalRevision(b);
    if(da.isEmpty()||db.isEmpty())return 0;
    if(da.size()!=db.size())return da.size()<db.size()?-1:1;
    return da.compare(db);
}
static bool strictInt(const QVariant &value,int *out){
    if(!value.isValid()||value.isNull()||value.typeId()==QMetaType::Bool)return false;
    if(value.typeId()==QMetaType::Double){
        const double d=value.toDouble();
        if(!std::isfinite(d)||std::floor(d)!=d||d<0||d>double(INT_MAX))return false;
        *out=int(d);return true;
    }
    bool ok=false;const qlonglong n=value.toLongLong(&ok);
    if(!ok||n<0||n>INT_MAX)return false;
    *out=int(n);return true;
}

void Controller::abandonCandidate(){
    m_candidate={};
}
void Controller::sendSubscribe(){
    if(!connected())return;
    abandonCandidate();
    m_stateReloadRequest=-1;
    m_stateRecoveryFailed=false;
    m_subscribeRequest=rpc("subscribe",{{"role",m_overlay?"overlay":"ui"},{"resync",true}});
}
void Controller::retryStateSync(){
    if(!connected()){connectBroker();return;}
    m_hydrationRetries=0;
    m_stateRecoveryFailed=false;
    sendSubscribe();
    emit stateChanged();
}
void Controller::stageSnapshot(const QVariantMap &raw,bool fromSubscribe){
    const bool hasRev=raw.contains("revision")&&!normalizeDecimalRevision(raw.value("revision")).isEmpty();
    if(!fromSubscribe&&hasRev&&m_state.contains("revision")&&!normalizeDecimalRevision(m_state.value("revision")).isEmpty()){
        if(compareDecimalRevision(raw.value("revision"),m_state.value("revision"))<=0)return;
    }
    if(m_candidate.active&&m_candidate.connectionGeneration==m_connectionGeneration&&hasRev&&m_candidate.revision.isValid()&&!normalizeDecimalRevision(m_candidate.revision).isEmpty()){
        const int cmp=compareDecimalRevision(raw.value("revision"),m_candidate.revision);
        if(cmp<0)return;
        if(cmp==0&&!fromSubscribe)return;
    }
    if(raw.isEmpty()||(!raw.contains("sessions")&&!raw.contains("hydration")&&!raw.contains("revision"))){
        const bool wasInitial=fromSubscribe||(m_candidate.active&&m_candidate.initialSubscribe)||m_needsSubscribe;
        abandonCandidate();
        recoverHydration(wasInitial,QStringLiteral("Received an invalid PAL state snapshot."));
        return;
    }
    const auto hydration=raw.value("hydration").toMap();
    const auto rawFields=hydration.value("fields").toList();
    QStringList fields;
    QSet<QString> uniqueFields;
    for(const auto &entry:rawFields){
        const QString name=entry.toString();
        if(name.isEmpty()||uniqueFields.contains(name)){
            const bool wasInitial=fromSubscribe||(m_candidate.active&&m_candidate.initialSubscribe)||m_needsSubscribe;
            abandonCandidate();
            recoverHydration(wasInitial,QStringLiteral("Invalid snapshot hydration metadata."));
            return;
        }
        uniqueFields.insert(name);
        fields<<name;
    }
    const bool initialSub=fromSubscribe||(m_candidate.active&&m_candidate.initialSubscribe)||m_needsSubscribe;
    if(fields.isEmpty()){
        abandonCandidate();
        m_hydrationRetries=0;
        commitState(raw,initialSub);
        return;
    }
    abandonCandidate();
    m_candidate.active=true;
    m_candidate.connectionGeneration=m_connectionGeneration;
    m_candidate.candidateId=++m_nextCandidateId;
    m_candidate.revision=raw.value("revision");
    m_candidate.state=raw;
    m_candidate.initialSubscribe=initialSub;
    for(const QString &field:fields){
        m_candidate.pendingFields.insert(field);
        m_candidate.fieldBuffers.insert(field,QString());
        m_candidate.expectedOffsets.insert(field,0);
        const int reqId=rpc("state.field",{{"revision",m_candidate.revision},{"field",field},{"offset",0}});
        if(reqId<0){
            abandonCandidate();
            recoverHydration(initialSub,QStringLiteral("Could not request deferred snapshot field."));
            return;
        }
        m_candidate.fieldRequests.insert(reqId,field);
    }
}
void Controller::handleStateFieldReply(int id,const QVariantMap &page,bool isError,const QString &errorCode,const QString &errorMessage){
    if(!m_candidate.active||m_candidate.connectionGeneration!=m_connectionGeneration||!m_candidate.fieldRequests.contains(id))return;
    const QString expectedField=m_candidate.fieldRequests.take(id);
    const bool wasInitial=m_candidate.initialSubscribe;
    if(isError){
        abandonCandidate();
        recoverHydration(wasInitial,errorCode==QStringLiteral("REVISION_CONFLICT")?QStringLiteral("Snapshot changed during hydration."):errorMessage);
        return;
    }
    int version=-1,offset=-1;
    if(!strictInt(page.value("version"),&version)||version!=1
        ||!page.contains("revision")||page.value("revision")!=m_candidate.revision
        ||page.value("field").toString()!=expectedField
        ||!m_candidate.pendingFields.contains(expectedField)
        ||!strictInt(page.value("offset"),&offset)
        ||offset!=m_candidate.expectedOffsets.value(expectedField)
        ||!page.contains("text")||page.value("text").typeId()!=QMetaType::QString
        ||!page.contains("next")){
        abandonCandidate();
        recoverHydration(wasInitial,QStringLiteral("Invalid snapshot field page."));
        return;
    }
    const QString text=page.value("text").toString();
    const bool done=page.value("next").isNull();
    int nextOffset=-1;
    if(!done){
        if(!strictInt(page.value("next"),&nextOffset)||nextOffset<=offset||nextOffset!=offset+text.size()){
            abandonCandidate();
            recoverHydration(wasInitial,QStringLiteral("Non-advancing snapshot field offset."));
            return;
        }
    }
    QString &buffer=m_candidate.fieldBuffers[expectedField];
    if(buffer.size()+text.size()>64*1024*1024){
        abandonCandidate();
        recoverHydration(wasInitial,QStringLiteral("Snapshot field exceeded safety limit."));
        return;
    }
    buffer+=text;
    m_candidate.expectedOffsets[expectedField]=buffer.size();
    if(!done){
        const int nextReq=rpc("state.field",{{"revision",m_candidate.revision},{"field",expectedField},{"offset",nextOffset}});
        if(nextReq<0){
            abandonCandidate();
            recoverHydration(wasInitial,QStringLiteral("Could not request next snapshot field page."));
            return;
        }
        m_candidate.fieldRequests.insert(nextReq,expectedField);
        return;
    }
    QJsonParseError parseError{};
    const auto doc=QJsonDocument::fromJson(("["+buffer+"]").toUtf8(),&parseError);
    if(parseError.error!=QJsonParseError::NoError||!doc.isArray()||doc.array().size()!=1){
        abandonCandidate();
        recoverHydration(wasInitial,QStringLiteral("Malformed snapshot field JSON."));
        return;
    }
    m_candidate.state[expectedField]=doc.array().at(0).toVariant();
    m_candidate.fieldBuffers.remove(expectedField);
    m_candidate.expectedOffsets.remove(expectedField);
    m_candidate.pendingFields.remove(expectedField);
    if(m_candidate.pendingFields.isEmpty()){
        auto complete=std::move(m_candidate.state);
        complete["hydration"]=QVariantMap{{"version",1},{"fields",QVariantList{}}};
        const bool runInit=m_candidate.initialSubscribe;
        abandonCandidate();
        m_hydrationRetries=0;
        commitState(complete,runInit);
    }
}
void Controller::recoverHydration(bool initialSubscribe,const QString &errorMessage){
    if(initialSubscribe)m_needsSubscribe=true;
    if(connected()&&m_hydrationRetries<3){
        if(m_subscribeRequest<0&&m_stateReloadRequest<0){
            ++m_hydrationRetries;
            if(initialSubscribe||m_needsSubscribe)sendSubscribe();
            else m_stateReloadRequest=rpc("state",{});
        }
        return;
    }
    if(initialSubscribe||!m_stateAuthoritative)m_stateAuthoritative=false;
    m_stateRecoveryFailed=true;
    emit stateChanged();
    notify(errorMessage.isEmpty()?QStringLiteral("Could not load complete PAL state. Retry to continue."):errorMessage+QStringLiteral(" Retry to reload state."));
}
void Controller::commitState(const QVariantMap &state,bool runSubscribeInit){
    m_stateRecoveryFailed=false;
    applyState(state);
    if(runSubscribeInit)finishSubscribeInit();
}
void Controller::finishSubscribeInit(){
    m_needsSubscribe=false;
    // A (re)subscription recovers the selected transcript, which the
    // snapshot does not carry, without disturbing selection or drafts.
    bool present=false;
    for(const auto &s:m_state.value("sessions").toList())if(s.toMap().value("id").toString()==m_selected)present=true;
    if(!present&&!m_selected.isEmpty()){
        const auto sessions=m_state.value("sessions").toList();
        const auto next=sessions.isEmpty()?QString():sessions.first().toMap().value("id").toString();
        m_selected=QStringLiteral("\u0001");select(next);
    }else reloadMessages();
    if(m_panel){
        rpc("ui.panel",{{"owner",m_overlay?"overlay":"ui"},{"visible",m_panel->isVisible()&&m_panel->visibility()!=QWindow::Minimized}});
        publishAttention();
    }
    flushOfflineDrafts();
    // `pal toggle` started this interface: the process that owns the compact panel opens it.
    const auto settings=m_state.value("settings").toMap();
    if(m_pendingToggle&&settings.value("topmost",true).toBool()==m_overlay){
        if(settings.value("hidden").toBool())rpc("settings.update",{{"hidden",false}});
        togglePanel();
    }
    m_pendingToggle=false;
    if(!m_overlay&&!m_pendingConversationFolder.isEmpty()){
        const auto folder=m_pendingConversationFolder;m_pendingConversationFolder.clear();
        showNewConversation(folder);
    }
}
void Controller::receive(){
    m_buffer+=m_socket.read(16*1024*1024+1-m_buffer.size());
    m_lastInbound.restart();
    if(!m_responsive&&m_socket.state()==QLocalSocket::ConnectedState){
        // Answering again: requests ended meanwhile stay ended; resubscribe cleanly with
        // the original role and resync flag so missed snapshots and offline drafts recover.
        m_responsive=true;m_hydrationRetries=0;m_stateRecoveryFailed=false;m_needsSubscribe=true;
        emit stateChanged();refreshMotion();sendSubscribe();notify("PAL's session broker is responding again.");
    }
    int newline;
    while((newline=m_buffer.indexOf('\n'))>=0){if(newline>16*1024*1024){m_buffer.clear();m_socket.abort();return;}auto line=m_buffer.left(newline);m_buffer.remove(0,newline+1);auto object=QJsonDocument::fromJson(line).object();
        if(object.contains("id")){
            int id=object["id"].toInt();
            // An answer to a request that already ended (deadline, unresponsive broker) changes nothing.
            if(!m_requests.contains(id))continue;
            QString method=m_requests.take(id).method;
            if(id==m_pingRequest){m_pingRequest=-1;continue;}
            if(id==m_subscribeRequest)m_subscribeRequest=-1;
            if(id==m_stateReloadRequest)m_stateReloadRequest=-1;
            // A saved offline draft is done; a refused one stays for its conversation's composer.
            if(m_offlineFlushes.contains(id)){
                const auto saved=m_offlineFlushes.take(id);
                const auto sessionId=saved.value("id").toString();
                if(!object.contains("error")&&m_offlineDrafts.value(sessionId)==saved)m_offlineDrafts.remove(sessionId);
            }
            if(object.contains("error")){
                const auto error=object["error"].toObject();
                if(id==m_messagesRequest)m_messagesRequest=-1;
                if(id==m_olderRequest)m_olderRequest=-1;
                m_pendingRealtimeStarts.remove(id);
                if(method=="state.field"){
                    handleStateFieldReply(id,{},true,error["code"].toString(),error["message"].toString());
                    continue;
                }
                if(method=="subscribe"||method=="state"){
                    recoverHydration(method=="subscribe"||m_needsSubscribe,error["message"].toString());
                    continue;
                }
                if(method=="session.messageText"&&m_copies.contains(id)){
                    const auto copy=m_copies.take(id);
                    if(copy.generation==m_copyGeneration&&copy.connectionGeneration==m_connectionGeneration){
                        notify(error["code"].toString()==QStringLiteral("REVISION_CONFLICT")
                            ?QStringLiteral("Message changed while copying. Copy again.")
                            :error["message"].toString());
                    }
                    emit result(id,QVariantMap{{"error",error["message"].toString()},{"code",error["code"].toString()}});continue;
                }
                m_copies.remove(id);retainDeferredDraft(id);
                if(m_quitStopRequests.contains(id))failQuitStop("PAL could not confirm that every session stopped: "+error["message"].toString());
                else notify(error["message"].toString());
                emit result(id,QVariantMap{{"error",error["message"].toString()},{"code",error["code"].toString()}});continue;
            }
            auto value=object["result"].toVariant();
            if(method=="realtime.start"&&m_pendingRealtimeStarts.contains(id)){
                const auto pending=m_pendingRealtimeStarts.take(id);
                bool surfaceVisible=!pending.surface.isNull();
                if(auto *item=qobject_cast<QQuickItem*>(pending.surface.data())){
                    surfaceVisible=item->isVisible()&&(!item->window()||item->window()->isVisible());
                }
                const bool valid=!pending.invalidated&&pending.connectionGeneration==m_connectionGeneration
                    &&connected()&&surfaceVisible&&pending.conversationId==m_selected;
                if(!valid){
                    const QString startedId=value.toMap().value("sessionId").toString();
                    if(!startedId.isEmpty()&&pending.connectionGeneration==m_connectionGeneration&&connected())
                        sendRealtimeStopOnce(startedId);
                    emit result(id,QVariantMap{{"stale",true},{"sessionId",startedId}});
                    continue;
                }
            }
            if(method=="subscribe"||method=="state"){
                stageSnapshot(value.toMap(),method=="subscribe");
            }
            if(method=="state.field"){
                handleStateFieldReply(id,value.toMap(),false,{},{});
            }
            if(method=="session.hydrate"){
                const auto hydrated=value.toMap().value("session").toMap();auto sessions=m_state.value("sessions").toList();
                for(auto &entry:sessions){auto summary=entry.toMap();if(summary.value("id")==hydrated.value("id")&&summary.value("draftRevision")==hydrated.value("draftRevision")){summary["draft"]=hydrated.value("draft");summary["draftAttachments"]=hydrated.value("draftAttachments");if(summary.value("revision")==hydrated.value("revision"))summary["view"]=hydrated.value("view");summary["draftIncluded"]=true;entry=summary;}}
                m_state["sessions"]=sessions;emit stateChanged();
            }
            if(method=="session.messages"&&id==m_messagesRequest){
                m_messagesRequest=-1;
                const auto page=value.toMap();
                QVariantList merged=page.value("messages").toList();
                QSet<QString> seen;
                // Records by ID: a newer live update received during the reload wins,
                // and messages that arrived after the page was read are kept.
                for(auto &entry:merged){
                    const auto id=entry.toMap().value("id").toString();seen.insert(id);
                    for(const auto &current:m_messages)if(current.toMap().value("id").toString()==id&&m_liveMessages.contains(id)&&newerMessage(current.toMap(),entry.toMap()))entry=current;
                }
                for(const auto &current:m_messages)if(m_liveMessages.contains(current.toMap().value("id").toString())&&!seen.contains(current.toMap().value("id").toString()))merged.append(current);
                m_liveMessages.clear();
                m_olderCursor=page.value("hasMore").toBool()?page.value("before").toLongLong():0;
                m_messages=merged;m_transcript.reset(m_messages);emit messagesChanged();
            }
            if(method=="session.messages"&&id==m_olderRequest){
                m_olderRequest=-1;
                const auto page=value.toMap();QVariantList older;
                for(const auto &entry:page.value("messages").toList()){
                    bool present=false;for(const auto &current:m_messages)if(current.toMap().value("id")==entry.toMap().value("id"))present=true;
                    if(!present)older.append(entry);
                }
                m_olderCursor=page.value("hasMore").toBool()?page.value("before").toLongLong():0;
                m_messages=older+m_messages;m_transcript.prepend(older);emit messagesChanged();
            }
            if(method=="session.messageText"&&m_copies.contains(id)){
                auto copy=m_copies.take(id);const auto chunk=value.toMap();
                if(copy.generation!=m_copyGeneration||copy.connectionGeneration!=m_connectionGeneration){
                    // Obsolete copy superseded by a newer copy or reconnect: never touch clipboard.
                }else{
                    int off=-1,len=-1,nextOff=-1;
                    const bool validBase=chunk.value("id").toString()==copy.messageId
                        &&strictInt(chunk.value("offset"),&off)&&off==copy.expectedOffset
                        &&chunk.contains("text")&&chunk.value("text").typeId()==QMetaType::QString
                        &&strictInt(chunk.value("length"),&len)&&len>=0
                        &&(copy.expectedLength<0||copy.expectedLength==len);
                    const bool done=!chunk.contains("next")||chunk.value("next").isNull();
                    const QString chunkText=chunk.value("text").toString();
                    const bool hasRev=chunk.contains("revision")&&chunk.value("revision").typeId()==QMetaType::QString&&!chunk.value("revision").toString().isEmpty();
                    const QString rev=hasRev?chunk.value("revision").toString():QString();
                    bool validRev=true;
                    if(hasRev){
                        if(!copy.hasRevision){copy.revision=rev;copy.hasRevision=true;}
                        else if(copy.revision!=rev)validRev=false;
                    }else if(!done||copy.hasRevision){
                        validRev=false;
                    }
                    bool validNext=false;
                    if(done){
                        validNext=(copy.text.size()+chunkText.size()==len);
                    }else{
                        validNext=strictInt(chunk.value("next"),&nextOff)&&nextOff>off&&nextOff==off+chunkText.size()&&nextOff<len;
                    }
                    if(!validBase||!validRev||!validNext){
                        notify(!hasRev&&!done
                            ?QStringLiteral("Multi-part copy cannot be verified on this older broker.")
                            :QStringLiteral("Message changed while copying. Copy again."));
                    }else{
                        copy.text+=chunkText;
                        copy.expectedLength=len;
                        if(done){
                            const auto text=copy.hideCitations?stripMemoryCitations(copy.text):copy.text;
                            QGuiApplication::clipboard()->setText(text);
                            notify("Copied to clipboard");
                        }else{
                            copy.expectedOffset=nextOff;
                            QVariantMap req{{"id",copy.sessionId},{"messageId",copy.messageId},{"offset",nextOff}};
                            if(copy.hasRevision)req["expectedRevision"]=copy.revision;
                            const int next=rpc("session.messageText",req);
                            if(next>=0)m_copies.insert(next,copy);
                        }
                    }
                }
            }
            if(method=="session.create")select(value.toMap().value("id").toString());
            confirmQuitStop(id);
            emit result(id,value);
            if(m_deferredDrafts.contains(id)){
                auto draft=m_deferredDrafts.take(id);
                draft["expectedRevision"]=value.toMap().value("draftRevision","0");
                keepOfflineDraft(draft.value("id").toString(),draft);
                sendHeldDraft(draft);
            }
        }else{
            QString method=object["method"].toString();auto params=object["params"].toObject().toVariantMap();
            if(method=="state"){
                stageSnapshot(params,false);
            }
            // The broker dropped message copies this host was too busy to read: reread the open transcript.
            if(method=="resync"){reloadMessages();emit terminalEvent(QVariantMap{{"kind","resync"}});}
            if(method=="terminal")emit terminalEvent(params);
            if(method=="realtime.desktop"){
                const auto id=params.value("sessionId").toString();const auto event=params.value("event").toMap();
                if(id==m_realtimeSession){
                    const auto type=event.value("type").toString();
                    if(type=="audio"&&m_realtimePlayback){
                        const auto audio=QByteArray::fromBase64(event.value("audio").toByteArray());
                        if(!audio.isEmpty()&&audio.size()<=64*1024){
                            if(m_realtimePlaybackStarted&&m_realtimePlayback->state()==QProcess::Running){
                                m_realtimePlayback->write(audio);
                            }else if(m_realtimePlaybackPending.size()+audio.size()<=64*1024){
                                m_realtimePlaybackPending.append(audio);
                            }
                            const qint64 now=m_clock.elapsed(),duration=(qint64(audio.size())*1000)/(qMax(1,m_realtimeOutputRate)*2);
                            m_realtimePlaybackUntil=qMax(now,m_realtimePlaybackUntil)+duration;
                        }
                    }else if(type=="turn-complete"){
                        m_realtimePlaybackCompletePending=true;scheduleRealtimePlaybackComplete();
                    }else if(type=="interrupted")interruptRealtimeAudio();
                    else if(type=="state"&&event.value("state").toString()=="closed")stopRealtimeAudioInternal(false,false,QStringLiteral("closed"));
                }
                emit realtimeEvent(params);
            }
            if(method=="message")observeConversation(params);
            if(method=="message"&&params.value("sessionId").toString()==m_selected){
                // An older revision can arrive after a newer page; it never overwrites it.
                bool found=false,stale=false;
                for(auto &m:m_messages){if(m.toMap().value("id")==params.value("id")){found=true;if(newerMessage(params,m.toMap()))m=params;else stale=true;break;}}
                if(m_messagesRequest>=0)m_liveMessages.insert(params.value("id").toString());
                if(!found)m_messages.append(params);
                if(!stale){m_transcript.upsert(params);emit messagesChanged();}
            }
            if(method=="notice"){
                auto kind=params.value("kind").toString();notify(params.value("text").toString());
                // A background completion must not replace the work being watched.
                if(kind=="error"||kind=="interrupted"||kind=="approval")m_successTimer.stop();
                const auto reactionContext=m_director.context();
                if(kind=="complete"&&reactionContext.visible&&reactionContext.connected&&!reactionContext.busy&&!reactionContext.problem&&!reactionContext.waiting&&!reactionContext.dragging&&!reactionContext.quiet&&!reactionContext.reduced&&reactionContext.intensity>0){
                    // Allow adjacent terminal faults/new work to cancel the reaction.
                    m_successSession=params.value("sessionId").toString();m_successTimer.start();
                }
                else if(kind=="interrupted")playMotion("interrupted");
                else if(kind=="approval")playMotion("approval");
                else if(kind=="error")playMotion("error");
                else if(kind=="timer")playMotion("timer");
                if(m_tray&&(kind=="approval"||!m_state.value("settings").toMap().value("quiet").toBool()))m_tray->showMessage("PAL",params.value("text").toString(),QSystemTrayIcon::Information,5000);
            }
            if(method=="ui"){
                QString command=params.value("command").toString();bool top=m_state.value("settings").toMap().value("topmost",true).toBool();
                if(command=="expand"){if(m_overlay)closePanel();else showWorkspace();}
                if(command=="newConversation"){if(m_overlay)closePanel();else showNewConversation(params.value("cwd").toString());}
                if(command=="toggle"&&top==m_overlay)togglePanel();
                if(command=="animate"&&top==m_overlay)playMotion(params.value("name").toString());
                if(command=="attention"){
                    m_attention[params.value("owner").toString()]=params;
                    if(params.contains("mood")&&params.value("owner").toString()==moodOwner())receiveMood(params.value("sessionId").toString(),params.value("mood").toMap());
                    m_state["attention"]=m_attention;emit stateChanged();
                    refreshMotion();
                }
                if(command=="panel"){
                    auto panels=m_state.value("panels").toMap();panels[params.value("owner").toString()]=params.value("visible");
                    m_state["panels"]=panels;emit stateChanged();refreshMotion();
                }
                if(command=="quit"&&!m_overlay)quit(params.value("stopTasks").toBool());
            }
        }
    }
    if(m_buffer.size()>16*1024*1024){m_buffer.clear();m_socket.abort();return;}
    if(m_socket.bytesAvailable()>0)QMetaObject::invokeMethod(this,[this]{receive();},Qt::QueuedConnection);
}
void Controller::applyState(const QVariantMap &state){
    const auto before=m_director.context();
    const auto oldSettings=m_state.value("settings").toMap();
    const auto oldAvatarId=avatar().value("id");
    auto incoming=state;
    auto rows=incoming.value("sessions").toList();
    const auto previousRows=m_state.value("sessions").toList();
    for(auto &row:rows){auto summary=row.toMap();if(summary.value("draftIncluded",true).toBool())continue;
        for(const auto &oldRow:previousRows){const auto old=oldRow.toMap();if(old.value("id")==summary.value("id")&&old.value("draftRevision")==summary.value("draftRevision")&&old.value("draftIncluded",true).toBool()){
            for(const auto &key:{"draft","draftAttachments"})summary[key]=old.value(key);if(old.value("revision")==summary.value("revision"))summary["view"]=old.value("view");summary["draftIncluded"]=true;row=summary;break;
        }}
    }
    incoming["sessions"]=rows;m_state=incoming;
    m_stateAuthoritative=true;
    auto settings=m_state.value("settings").toMap();
    settings["avatar"]=canonicalAvatar(settings.value("avatar").toString());m_state["settings"]=settings;
    applyTheme();
    QSet<QString> pendingQuestions;
    for(const auto &entry:state.value("approvals").toList())pendingQuestions.insert(entry.toMap().value("id").toString());
    bool draftsChanged=false;
    for(auto it=m_questionDrafts.begin();it!=m_questionDrafts.end();){
        if(!pendingQuestions.contains(it.key())){it=m_questionDrafts.erase(it);draftsChanged=true;}else ++it;
    }
    if(draftsChanged)emit questionDraftsChanged();
    if(m_tray){QStringList names;for(const auto &device:state.value("remote").toMap().value("connected").toList())names<<device.toMap().value("name").toString();m_tray->setToolTip(names.isEmpty()?"PAL · your desktop companion":"PAL · Remote connected: "+names.join(", "));}
    m_attention=state.value("attention").toMap();
    const auto moodAttention=m_attention.value(moodOwner()).toMap();
    if(moodAttention.contains("mood"))receiveMood(moodAttention.value("sessionId").toString(),moodAttention.value("mood").toMap());
    if(m_selected.isEmpty()&&!state.value("sessions").toList().isEmpty())select(state.value("sessions").toList().first().toMap().value("id").toString());
    // A provider's interrupt acknowledgement only means it accepted the request. Stop-and-quit
    // waits for this authoritative state snapshot to say the affected turn is no longer active.
    settleQuitStops();
    emit stateChanged();
    if(avatar().value("id")!=oldAvatarId)emit avatarChanged();
    syncPet();
    if(oldSettings.value("showMemoryCitations").toBool()!=showMemoryCitations())emit citationDisplayChanged();
    refreshMotion();
    const auto after=m_director.context();
    if(!before.busy&&after.busy&&!m_toast.isEmpty()) { m_toastTimer.stop();m_toast.clear();emit toastChanged(); }
    if(!before.visible&&after.visible)playMotion("greeting");
    else if(!before.waiting&&after.waiting)playMotion("approval");
    else if(!before.busy&&after.busy)playMotion("send");
    else if((before.quiet||before.reduced)&&!after.quiet&&!after.reduced)playMotion("wake");
    else if(!oldSettings.isEmpty()&&oldSettings.value("scale")!=state.value("settings").toMap().value("scale"))playMotion("resize");
}
void Controller::applyTheme(){
    const auto selected=avatar();
    const auto id=selected.value("id").toString();
    const QString themeId=m_themes.contains(id)?id:m_defaultAvatar;
    if(m_themeId==themeId)return;
    m_themeId=themeId;m_theme=m_themes.value(themeId).toMap();
    const auto color=[this](const char *token){return QColor(m_theme.value(QLatin1String(token)).toString());};
    QPalette palette;
    // Native menus, file pickers, tooltips and unstyled Quick controls use this too.
    const std::pair<QPalette::ColorRole,const char*> roles[]={
        {QPalette::Window,"background"},{QPalette::WindowText,"text"},
        {QPalette::Base,"input"},{QPalette::AlternateBase,"surface"},{QPalette::Text,"text"},
        {QPalette::Button,"raised"},{QPalette::ButtonText,"text"},{QPalette::BrightText,"text"},
        {QPalette::Highlight,"selected"},{QPalette::HighlightedText,"text"},
        {QPalette::Accent,"accent"},{QPalette::Link,"accentText"},{QPalette::LinkVisited,"warm"},
        {QPalette::ToolTipBase,"raised"},{QPalette::ToolTipText,"text"},{QPalette::PlaceholderText,"muted"},
        {QPalette::Light,"borderHover"},{QPalette::Midlight,"border"},{QPalette::Mid,"line"},
        {QPalette::Dark,"subtle"},{QPalette::Shadow,"sidebar"}
    };
    for(const auto &[role,token]:roles)palette.setColor(role,color(token));
    for(const auto role:{QPalette::Text,QPalette::WindowText,QPalette::ButtonText})palette.setColor(QPalette::Disabled,role,color("muted"));
    QApplication::setPalette(palette);

    QIcon icon(m_root+"/assets/pal-emblem.png");
    {
        // Every selected avatar, including the unmasked default, supplies its
        // live icon. The application emblem remains the missing-art fallback.
        const QImage atlas(m_root+"/assets/"+selected.value("portrait").toString());
        if(!atlas.isNull()){
            icon=QIcon();
            const auto face=atlas.copy(0,0,atlas.width()/4,atlas.height()/3);
            for(const int size:{16,22,24,32,48,64,128,256}){
                QPixmap frame(size,size);frame.fill(Qt::transparent);
                QPainter painter(&frame);painter.setRenderHint(QPainter::Antialiasing);painter.setRenderHint(QPainter::SmoothPixmapTransform);
                QPainterPath clip;clip.addRoundedRect(QRectF(0,0,size,size),size*.24,size*.24);
                painter.setClipPath(clip);painter.fillRect(frame.rect(),color("portraitSurface"));
                painter.drawImage(frame.rect(),face);painter.end();icon.addPixmap(frame);
            }
        }
    }
    QGuiApplication::setWindowIcon(icon);
    for(QQuickView *view:{m_panel,m_pet,m_petMirror.data(),m_bubble})
        if(view)view->setIcon(icon);
    emit themeChanged();
}
QVariantMap Controller::session()const{for(auto s:m_state.value("sessions").toList())if(s.toMap().value("id").toString()==m_selected)return s.toMap();return {};}
void Controller::setQuestionDraft(const QString &approvalId,const QVariantMap &answers){
    // Shared only in this UI process; private answers never enter persisted settings.
    bool pending=false;
    for(const auto &entry:m_state.value("approvals").toList())if(entry.toMap().value("id").toString()==approvalId){pending=true;break;}
    if(!pending||m_questionDrafts.value(approvalId)==answers)return;
    m_questionDrafts.insert(approvalId,answers);emit questionDraftsChanged();
}
int Controller::transcriptRow(const QString &messageId) const{
    for(int row=0;row<m_replies.rowCount();++row)if(m_replies.data(m_replies.index(row,0),Qt::UserRole+1).toMap().value("id").toString()==messageId)return row;
    return -1;
}
void Controller::deferDraft(int afterRequest,const QVariantMap &params){
    // Without its predecessor there is no confirmed revision to build on; never save blind.
    if(m_requests.contains(afterRequest))m_deferredDrafts.insert(afterRequest,params);
}
void Controller::retainDeferredDraft(int request){
    const auto draft=m_deferredDrafts.take(request);
    if(!draft.isEmpty())keepOfflineDraft(draft.value("id").toString(),draft);
}
void Controller::select(const QString &id){if(m_selected==id)return;m_selected=id;m_messages.clear();m_olderCursor=0;m_olderRequest=-1;m_transcript.reset({});emit messagesChanged();emit stateChanged();if(!id.isEmpty())rpc("session.hydrate",{{"id",id}});reloadMessages();publishAttention();refreshMotion();}
QQuickView *Controller::view(const QString &file,bool layer,const QString &title){
    auto v=new QQuickView(&m_qmlEngine,nullptr);v->setColor(Qt::transparent);v->setResizeMode(QQuickView::SizeRootObjectToView);v->setTitle(title);
    v->rootContext()->setContextProperty("App",this);
    if(layer&&qGuiApp->platformName().startsWith("wayland")){
        auto shell=LayerShellQt::Window::get(v);shell->setScope(title.startsWith("PAL Pet")?"pal-pet":title=="PAL Approval"?"pal-approval":"pal-panel");shell->setLayer(LayerShellQt::Window::LayerOverlay);shell->setExclusiveZone(-1);
        shell->setAnchors(LayerShellQt::Window::Anchors(LayerShellQt::Window::AnchorTop)|LayerShellQt::Window::AnchorLeft);
        shell->setKeyboardInteractivity(title.startsWith("PAL Pet")?LayerShellQt::Window::KeyboardInteractivityNone:LayerShellQt::Window::KeyboardInteractivityOnDemand);
        shell->setActivateOnShow(!title.startsWith("PAL Pet")&&title!="PAL Approval");shell->setCloseOnDismissed(false);
    }else if(title=="PAL Pet")v->setFlags(Qt::Tool|Qt::FramelessWindowHint|Qt::WindowDoesNotAcceptFocus);
    else if(title=="PAL Panel"||title=="PAL Approval")v->setFlags(Qt::Tool|Qt::FramelessWindowHint);
    if (file == "Panel.qml") v->setInitialProperties({{"prepareAsynchronously", true}});
    v->setSource(QUrl::fromLocalFile(m_root+"/qml/"+file));
    if (file == "Panel.qml" && v->rootObject())
        connect(v->rootObject(), SIGNAL(contentReadyChanged()), this, SLOT(showCompactWhenReady()));
    if(title=="PAL Pet Mirror"&&v->rootObject())v->rootObject()->setProperty("motionDriver",false);
    if(title=="PAL"||title=="PAL Panel")connect(v,&QWindow::visibilityChanged,this,[this,v]{
        if(connected())rpc("ui.panel",{{"owner",m_overlay?"overlay":"ui"},{"visible",v->isVisible()&&v->visibility()!=QWindow::Minimized}});
        publishAttention();
        refreshMotion();
    });
    return v;
}
void Controller::syncPet(){
    if(m_state.isEmpty())return;const auto s=m_state.value("settings").toMap();const bool top=s.value("topmost",true).toBool();
    const bool visible=top==m_overlay&&!s.value("hidden").toBool();
    if (!visible) {
        if (top == m_overlay && !m_pet && !m_petWarmup) {
            // A hidden companion needs no artwork or window. Compile its QML in the
            // background so the first tray reveal can use the engine's component cache.
            m_petWarmup = std::make_unique<QQmlComponent>(&m_qmlEngine,
                QUrl::fromLocalFile(m_root + "/qml/Pet.qml"), QQmlComponent::Asynchronous);
        }
        if (top != m_overlay || (m_pet && m_pet->isVisible())) m_compactShowPending = false;
        if (m_pet) m_pet->hide();
        if (m_panel && !m_expanded) m_panel->hide();
        return;
    }
    if (!m_pet) {
        m_pet = view("Pet.qml", m_overlay, "PAL Pet");
        m_petWarmup.reset();
    }
    qreal scale=s.value("scale",1).toDouble();
    const QSize petSize(qRound(192*scale),qRound(208*scale));
    m_pet->setMinimumSize(petSize);m_pet->setMaximumSize(petSize);m_pet->resize(petSize);
    const auto p=s.value("position").toMap();
    if(!m_screen){for(auto screen:qGuiApp->screens())if(screen->name()==p.value("output").toString())m_screen=screen;if(!m_screen)m_screen=qGuiApp->screenAt(cursorPosition());if(!m_screen)m_screen=qGuiApp->primaryScreen();}
    QScreen *target=m_screen;if(!target)return;
    if(!m_dragging&&!m_roamStep)for(auto screen:qGuiApp->screens())if(screen->name()==p.value("output").toString())target=screen;
    auto g=target->geometry();
    // Only a changed saved position, size or output layout moves the pet. Re-applying an older saved
    // position on every unrelated state update would snap a pet that just roamed or settled back to it.
    if(!m_pendingPosition.isEmpty()&&p==m_pendingPosition){m_placedPosition=p;m_placedArea=g;m_pendingPosition.clear();}
    if(!m_dragging&&!m_roamStep&&!m_settling&&(p!=m_placedPosition||scale!=m_placedScale||g!=m_placedArea)){
        placePet(g.topLeft()+QPoint(qRound(p.value("x",.86).toDouble()*std::max(0,g.width()-m_pet->width())),qRound(p.value("y",.78).toDouble()*std::max(0,g.height()-m_pet->height()))),target,false);
        m_placedPosition=p;m_placedScale=scale;m_placedArea=g;m_pendingPosition.clear();
    }
    updateMask();if(!m_pet->isVisible()){
        // A rule installed after mapping is too late for the initial maximized configure.
        // Keep the fixed-size floating companion movable from its first Wayland frame.
        if(!m_overlay&&qGuiApp->platformName().startsWith("wayland")&&!qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"))
            hyprRule(R"(hl.window_rule({name="pal-floating-pet",match={title="^PAL Pet$"},float=true,no_initial_focus=true,suppress_event="maximize fullscreen"}))","windowrulev2 float,title:^(PAL Pet)$");
        if (!m_panel) {
            // After the pet is on screen, compile and incubate the compact chat in spare frame time.
            // An earlier click uses the same view, and can still close it while it is loading.
            connect(m_pet, &QQuickWindow::frameSwapped, this, [this] {
                if (!m_panel && m_pet->isVisible()) m_panel = view("Panel.qml", m_overlay, "PAL Panel");
            }, Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
        }
        m_pet->show();if(!m_overlay&&qGuiApp->platformName().startsWith("wayland")){
        QTimer::singleShot(150,this,[this]{hyprDispatch("hl.dsp.window.float({window=\"title:^PAL Pet$\",action=\"set\"})","setfloating title:^PAL Pet$");placePet(m_petPosition,m_screen,false);});
    }}
}
void Controller::updateMask(){
    const auto selected=avatar();
    const QString identity=selected.value("id").toString();
    if(!m_pet||(m_maskSize==m_pet->size()&&m_maskAvatar==identity))return;
    m_maskSize=m_pet->size();
    m_maskAvatar=identity;
    QImage mask(":/pal/avatar-startup/" + identity + "-mask.png");
    if (mask.isNull()) {
        // A custom data root can add an avatar after this executable was built.
        const auto definition = selected.value("puppet").toMap();
        mask = AvatarStartup::render(definition, m_root + "/assets/" + definition.value("texture").toString()).mask;
    }
    mask=mask.scaled(m_pet->width(),m_pet->height(),Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
    QRegion region;
    for(int y=0;y<mask.height();++y){
        int start=-1;
        for(int x=0;x<=mask.width();++x){
            bool on=x<mask.width()&&qAlpha(mask.pixel(x,y))>40;
            if(on&&start<0)start=x;
            if(!on&&start>=0){region+=QRect(start,y,x-start,1);start=-1;}
        }
    }
    const int margin=std::max(2,qRound(m_pet->width()/192.*12));
    region=region.united(region.translated(-margin,0)).united(region.translated(margin,0));
    region=region.united(region.translated(0,-margin)).united(region.translated(0,margin));
    const qreal badgeScale=std::clamp(m_pet->width()/192.,.8,1.5);
    const qreal badgeWidth=116*badgeScale,badgeRight=std::max(4.,m_pet->width()*.07);
    // QML margins are fractional; include the antialiased border as well as
    // rounding outwards so the software renderer's last column stays clickable.
    region+=QRectF(std::max(0.,m_pet->width()-badgeRight-badgeWidth),0,badgeWidth,34*badgeScale)
        .adjusted(-1,0,1,1).toAlignedRect();
    m_pet->setMask(region.intersected(QRect(QPoint(0,0),m_pet->size())));
}
void Controller::placePet(QPoint global,QScreen *screen,bool persist,bool roaming){
    if(!m_pet||!screen)return;auto g=screen->geometry();
    // Resting placement stays on its output; roaming keeps the continuous follower
    // point, so a seam crossing never jumps by the pet's width or height.
    global=Placement::pet(global,m_pet->size(),g,roaming?Placement::Mode::Roaming:Placement::Mode::Resting);
    if(m_screen!=screen){m_pet->hide();m_screen=screen;}
    m_petPosition=global;m_pet->setScreen(screen);
    // With per-output QPA scaling, changing a created window's screen rescales its logical size
    // without moving it. The configured size stays authoritative for the follower and placement.
    if(const QSize size=m_pet->minimumSize();!size.isEmpty()&&m_pet->size()!=size)m_pet->resize(size);
    if(m_overlay&&qGuiApp->platformName().startsWith("wayland")){
        auto shell=LayerShellQt::Window::get(m_pet);shell->setScreen(screen);shell->setDesiredSize(m_pet->size());shell->setMargins(QMargins(global.x()-g.x(),global.y()-g.y(),0,0));
    }else {m_pet->setPosition(global);if(m_pet->isVisible()&&qGuiApp->platformName().startsWith("wayland"))hyprDispatch(QString("hl.dsp.window.move({window=\"title:^PAL Pet$\",x=%1,y=%2,relative=false})").arg(global.x()).arg(global.y()).toUtf8(),QString("movewindowpixel exact %1 %2,title:^PAL Pet$").arg(global.x()).arg(global.y()).toUtf8());}
    if(persist){QVariantMap p{{"output",screen->name()},{"x",double(global.x()-g.x())/std::max(1,g.width()-m_pet->width())},{"y",double(global.y()-g.y())/std::max(1,g.height()-m_pet->height())}};rpc("settings.update",{{"position",p}});m_pendingPosition=p;}
    syncPetMirror(roaming);
    if(m_panel&&m_panel->isVisible()&&!m_expanded)positionPanel();
    if(m_bubble&&m_bubble->isVisible())positionApprovalBubble();
}
// A layer-shell surface belongs to one output. While a roaming pet straddles a seam,
// a synchronized, input-transparent mirror on the neighbouring output draws the part
// that the primary surface's output clips; it is retired once the pet has crossed.
void Controller::syncPetMirror(bool roaming){
    QScreen *other=nullptr;
    if(roaming&&m_pet&&m_pet->isVisible()&&m_screen&&m_overlay&&qGuiApp->platformName().startsWith("wayland")){
        const QRect rect(m_petPosition,m_pet->size());
        for(auto screen:qGuiApp->screens())if(screen!=m_screen&&screen->geometry().intersects(rect))other=screen;
    }
    if(!other){if(m_petMirror)m_petMirror->hide();return;}
    if(!m_petMirror){
        m_petMirror=view("Pet.qml",true,"PAL Pet Mirror");m_petMirror->setFlag(Qt::WindowTransparentForInput);
        if(m_petMirror->rootObject()&&m_pet->rootObject())
            m_petMirror->rootObject()->setProperty("motionSource",m_pet->rootObject()->property("animationPlayer"));
    }
    const auto size=m_pet->size();m_petMirror->setMinimumSize(size);m_petMirror->setMaximumSize(size);m_petMirror->resize(size);
    const auto origin=other->geometry().topLeft();
    auto shell=LayerShellQt::Window::get(m_petMirror);shell->setScreen(other);shell->setDesiredSize(size);
    shell->setMargins(QMargins(m_petPosition.x()-origin.x(),m_petPosition.y()-origin.y(),0,0));
    if(m_petMirror->screen()!=other){m_petMirror->hide();m_petMirror->setScreen(other);}
    if(!m_petMirror->isVisible())m_petMirror->show();
}
QPoint Controller::cursorPosition()const{
    // Qt's Wayland global cursor is surface-relative; Hyprland provides authoritative output coordinates.
    auto o=QJsonDocument::fromJson(hyprQuery("j/cursorpos")).object();if(o.contains("x"))return {o["x"].toInt(),o["y"].toInt()};return QCursor::pos();
}
void Controller::beginDrag(qreal x,qreal y){stopRoaming(false);m_dragging=true;m_dragClock.start();m_dragOffset={qRound(x),qRound(y)};closePanel();refreshMotion();}
void Controller::drag(qreal,qreal){
    if(!m_dragging||!m_pet)return;
    const auto cursor=cursorPosition();auto screen=qGuiApp->screenAt(cursor);if(!screen)screen=m_screen;
    const auto previous=m_petPosition;const double dt=std::max(.008,m_dragClock.restart()/1000.);
    placePet(cursor-m_dragOffset,screen,false);m_pet->show();
    const QPointF speed=(m_petPosition-previous)/dt;
    m_petVelocity=QPointF(std::clamp(speed.x(),-180.,180.),std::clamp(speed.y(),-180.,180.));
    emit motionDynamicsChanged();
}
void Controller::endDrag(){if(!m_dragging)return;m_dragging=false;m_petVelocity={};emit motionDynamicsChanged();placePet(m_petPosition,m_screen,true);refreshMotion();playMotion("land");}
void Controller::setPetInteracting(bool interacting){m_petInteracting=interacting;refreshMotion();}
void Controller::setListening(bool listening){if(m_listening==listening)return;m_listening=listening;publishAttention();refreshMotion();}
void Controller::publishAttention(){
    if(!connected())return;
    const bool visible=m_panel&&m_panel->isVisible()&&m_panel->visibility()!=QWindow::Minimized;
    rpc("ui.attention",{{"owner",m_overlay?"overlay":"ui"},{"sessionId",m_selected},{"listening",m_listening&&visible}});
}
void Controller::saveHomePosition(){
    if(!m_screen||!m_pet)return;
    auto homes=m_state.value("settings").toMap().value("homePositions").toMap();
    const auto g=m_screen->geometry();
    homes.insert(m_screen->name(),QVariantMap{{"x",std::clamp(double(m_petPosition.x()-g.x())/std::max(1,g.width()-m_pet->width()),0.,1.)},{"y",std::clamp(double(m_petPosition.y()-g.y())/std::max(1,g.height()-m_pet->height()),0.,1.)}});
    rpc("settings.update",{{"homePositions",homes}});notify("Home position saved for this monitor.");
}
void Controller::goHomePosition(){
    auto screen=qGuiApp->screenAt(cursorPosition());if(!screen)screen=m_screen;if(!screen)return;
    const auto homes=m_state.value("settings").toMap().value("homePositions").toMap();
    if(!homes.contains(screen->name())){notify("Save a home position on this monitor first.");return;}
    auto p=homes.value(screen->name()).toMap();p.insert("output",screen->name());
    rpc("settings.update",{{"position",p},{"roaming",false},{"hidden",false}});
}
void Controller::dockPet(const QString &edge){
    if(!m_screen||!m_pet||(edge!="left"&&edge!="right"))return;
    const auto g=m_screen->availableGeometry();
    stopRoaming(false);rpc("settings.update",{{"roaming",false}});
    placePet(QPoint(edge=="left"?g.left():g.right()-m_pet->width()+1,std::clamp(m_petPosition.y(),g.top(),std::max(g.top(),g.bottom()-m_pet->height()+1))),m_screen,true);
}
void Controller::resizePet(qreal factor){rpc("settings.update",{{"scale",std::clamp(factor,.5,3.)}});}
void Controller::togglePanel(){
    if(m_compactShowPending || (m_panel&&m_panel->isVisible())){closePanel();return;}
    if(m_panel&&m_expanded){emit flushDrafts();delete m_panel;m_panel=nullptr;}
    m_expanded=false;if(!m_panel)m_panel=view("Panel.qml",m_overlay,"PAL Panel");
    stopRoaming(true);
    m_compactShowPending = true;
    preview("listen");
    showCompactWhenReady();
}
void Controller::showCompactWhenReady() {
    if (!m_compactShowPending || m_expanded || !m_panel || !m_panel->rootObject()
            || !m_panel->rootObject()->property("contentReady").toBool()) return;
    m_compactShowPending = false;
    // Map only when the composer and its keyboard target exist.
    // One placement rectangle sizes and positions the panel, so short outputs stay valid.
    m_panel->resize(Placement::compactPanel(m_screen?m_screen->availableGeometry():QRect(0,0,464,912),m_petPosition,m_pet?m_pet->size():QSize(192,208),QSize(440,860)).size());positionPanel();m_panel->show();m_panel->requestActivate();floatPanel();refreshMotion();
}
void Controller::positionPanel(){if(!m_panel||m_expanded||!m_screen)return;auto g=m_screen->geometry();const auto rect=Placement::compactPanel(m_screen->availableGeometry(),m_petPosition,m_pet?m_pet->size():QSize(192,208),QSize(440,860));
    const bool layer=m_overlay&&qGuiApp->platformName().startsWith("wayland");
    // The output comes first: moving between scales resizes a window to keep its physical size.
    m_panel->setScreen(m_screen);
    // An ordinary window cannot place itself on Wayland: a fixed size lets Hyprland keep it
    // compact once floated, and the compositor moves it beside the pet.
    if(!layer&&qGuiApp->platformName().startsWith("wayland")){m_panel->setMaximumSize(QSize(QWIDGETSIZE_MAX,QWIDGETSIZE_MAX));m_panel->setMinimumSize(rect.size());m_panel->setMaximumSize(rect.size());}
    if(m_panel->size()!=rect.size())m_panel->resize(rect.size());const int x=rect.x(),y=rect.y();
    if(layer){auto shell=LayerShellQt::Window::get(m_panel);shell->setScreen(m_screen);shell->setDesiredSize(m_panel->size());shell->setMargins({x-g.x(),y-g.y(),0,0});return;}
    m_panel->setPosition(x,y);
    if(m_panel->isVisible()&&qGuiApp->platformName().startsWith("wayland")&&!qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"))
        hyprDispatch(QString("hl.dsp.window.move({window=\"title:^PAL Panel$\",x=%1,y=%2,relative=false})").arg(x).arg(y).toUtf8(),QString("movewindowpixel exact %1 %2,title:^PAL Panel$").arg(x).arg(y).toUtf8());
}
// Without always-on-top the compact panel is a normal window; Hyprland would otherwise tile it.
void Controller::floatPanel(){
    if(m_overlay||m_expanded||!m_panel||!qGuiApp->platformName().startsWith("wayland")||qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"))return;
    QTimer::singleShot(100,this,[this]{
        if(!m_panel||m_expanded||!m_panel->isVisible())return;
        hyprDispatch("hl.dsp.window.float({window=\"title:^PAL Panel$\",action=\"set\"})","setfloating title:^PAL Panel$");
        positionPanel();
    });
}
void Controller::syncApprovalBubble(){
    const auto panels=m_state.value("panels").toMap();
    const bool ownPanel=m_panel&&m_panel->isVisible()&&m_panel->visibility()!=QWindow::Minimized;
    const bool panelVisible=ownPanel||panels.value(m_overlay?"ui":"overlay").toBool();
    const bool hasReplies=!m_state.value("companionReplies").toList().isEmpty();
    const auto completions=m_state.value("completions").toList();
    const bool hasCompletion=std::any_of(completions.cbegin(),completions.cend(),[](const QVariant &v){return !v.toMap().value("companion").toBool();});
    const bool hasApprovals=!m_state.value("approvals").toList().isEmpty();
    const bool show=connected()&&m_pet&&m_pet->isVisible()&&!m_dragging
        &&(hasReplies||(!panelVisible&&(hasApprovals||hasCompletion)));
    if(m_bubble&&m_bubble->rootObject())m_bubble->rootObject()->setProperty("panelOpen",panelVisible);
    if(!show){if(m_bubble)m_bubble->hide();return;}
    if(!m_bubble){
        m_bubble=view("ApprovalBubble.qml",m_overlay,"PAL Approval");
        m_bubble->setTransientParent(m_pet);
        // A compositor close/minimize must not strand an unresolved request.
        // Queue this so intentional hides can finish updating panel visibility first.
        connect(m_bubble,&QWindow::visibilityChanged,this,[this]{
            QTimer::singleShot(0,this,&Controller::syncApprovalBubble);
        });
        if(m_bubble->rootObject()){
            m_bubble->rootObject()->setProperty("panelOpen",panelVisible);
            connect(m_bubble->rootObject(),&QQuickItem::implicitHeightChanged,this,&Controller::positionApprovalBubble);
        }
    }
    // Neither replies nor requests take the keyboard from the user's current app: the bubble is
    // answered with the pointer, or from a panel, and accepts focus only while the pointer is over
    // it (setBubbleFocusable). Layer-shell already uses on-demand focus without activate-on-show.
    if(!m_overlay||!qGuiApp->platformName().startsWith("wayland"))
        m_bubble->setFlag(Qt::WindowDoesNotAcceptFocus,!m_bubbleFocusable);
    positionApprovalBubble();
    if(!m_bubble->isVisible()||m_bubble->visibility()==QWindow::Minimized){
        // Hyprland focuses every new window; this one must open without taking the keyboard.
        if(!m_overlay&&qGuiApp->platformName().startsWith("wayland")&&!qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"))
            hyprRule("hl.window_rule({name=\"pal-approval-bubble\",match={title=\"^PAL Approval$\"},no_initial_focus=true})","windowrulev2 noinitialfocus,title:^(PAL Approval)$");
        m_bubble->showNormal();
        if(!m_overlay&&qGuiApp->platformName().startsWith("wayland"))QTimer::singleShot(100,this,[this]{
            if(!m_bubble||!m_bubble->isVisible())return;
            hyprDispatch("hl.dsp.window.float({window=\"title:^PAL Approval$\",action=\"set\"})","setfloating title:^PAL Approval$");
            positionApprovalBubble();
        });
    }
}
void Controller::setBubbleFocusable(bool focusable){
    if(m_bubbleFocusable==focusable)return;
    m_bubbleFocusable=focusable;
    if(m_bubble&&(!m_overlay||!qGuiApp->platformName().startsWith("wayland")))m_bubble->setFlag(Qt::WindowDoesNotAcceptFocus,!focusable);
}
void Controller::positionApprovalBubble(){
    if(!m_bubble||!m_screen||!m_bubble->rootObject())return;
    const auto g=m_screen->availableGeometry().adjusted(12,12,-12,-12);
    const int w=std::min(392,g.width());
    const int h=std::min(qRound(m_bubble->rootObject()->implicitHeight()),g.height());
    m_bubble->setMinimumSize({w,h});m_bubble->setMaximumSize({w,h});m_bubble->resize(w,h);
    const bool onLeft=m_petPosition.x()-g.left()>=w||g.right()-m_petPosition.x()-m_pet->width()<w;
    const int x=std::clamp(onLeft?m_petPosition.x()-w:m_petPosition.x()+m_pet->width(),g.left(),g.left()+g.width()-w);
    const int head=m_petPosition.y()+qRound(m_pet->height()*.3);
    const int y=std::clamp(head-h/2,g.top(),g.top()+g.height()-h);
    m_bubble->rootObject()->setProperty("tailOnRight",onLeft);
    m_bubble->rootObject()->setProperty("tailY",std::clamp(head-y,24,std::max(24,h-24)));
    m_bubble->setScreen(m_screen);
    if(m_overlay&&qGuiApp->platformName().startsWith("wayland")){
        auto shell=LayerShellQt::Window::get(m_bubble);shell->setScreen(m_screen);shell->setDesiredSize({w,h});
        const auto origin=m_screen->geometry().topLeft();shell->setMargins({x-origin.x(),y-origin.y(),0,0});
    }else{
        m_bubble->setPosition(x,y);
        if(m_bubble->isVisible()&&qGuiApp->platformName().startsWith("wayland"))hyprDispatch(QString("hl.dsp.window.move({window=\"title:^PAL Approval$\",x=%1,y=%2,relative=false})").arg(x).arg(y).toUtf8(),QString("movewindowpixel exact %1 %2,title:^PAL Approval$").arg(x).arg(y).toUtf8());
    }
}
void Controller::closePanel(){m_compactShowPending=false;emit flushDrafts();if(m_panel)m_panel->hide();refreshMotion();}
void Controller::restorePanel(){if(m_compactShowPending)return;if(!m_panel||(!m_expanded&&!m_panel->isVisible())){togglePanel();return;}m_panel->show();m_panel->requestActivate();floatPanel();refreshMotion();}
void Controller::expand(){
    emit flushDrafts();
    if(connected()){rpc("ui.expand");return;}
    // Without the broker the interface process opens its own workspace; the overlay asks it to.
    if(!m_overlay){showWorkspace();return;}
    if(signalInterface(runtimePath(),SIGUSR1)){closePanel();return;}
    notify("PAL is reconnecting to her session broker.");
}
void Controller::showWorkspaceLocally(){if(!m_overlay)showWorkspace();}
void Controller::showNewConversation(const QString &folder){
    showWorkspace();
    emit newConversationRequested(folder);
}
bool Controller::signalInterface(const QString &runtime,int signal){
    QLockFile lock(runtime+"/ui.lock");qint64 pid=0;QString host,application;
    if(!lock.getLockInfo(&pid,&host,&application)||pid<=1||pid==QCoreApplication::applicationPid()||host!=QSysInfo::machineHostName()||application!="pal")return false;
    // A recycled process ID never receives the signal: it must still be this user's PAL.
    const QFileInfo process("/proc/"+QString::number(pid));
    if(!process.exists()||process.ownerId()!=::getuid()||QFileInfo(process.filePath()+"/exe").symLinkTarget()!=QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath())return false;
    return ::kill(pid_t(pid),signal)==0;
}
void Controller::keepOfflineDraft(const QString &sessionId,const QVariantMap &params){
    if(sessionId.isEmpty())return;
    auto draft=params;draft["id"]=sessionId;m_offlineDrafts.insert(sessionId,draft);
}
QVariantMap Controller::takeOfflineDraft(const QString &sessionId){return m_offlineDrafts.take(sessionId);}
void Controller::sendHeldDraft(const QVariantMap &draft){
    auto params=draft;params.remove("attachments");
    const int request=rpc("session.draft",params);
    if(request>=0)m_offlineFlushes.insert(request,draft);
}
// After reconnecting, drafts typed offline are saved against the revision they were edited from.
// A conversation changed elsewhere meanwhile keeps its offline text for the composer's conflict choice.
void Controller::flushOfflineDrafts(){
    const auto sessions=m_state.value("sessions").toList();
    for(auto it=m_offlineDrafts.cbegin();it!=m_offlineDrafts.cend();++it){
        if(std::any_of(m_offlineFlushes.cbegin(),m_offlineFlushes.cend(),[&](const auto &draft){return draft.value("id").toString()==it.key();}))continue;
        QVariantMap session;for(const auto &entry:sessions)if(entry.toMap().value("id").toString()==it.key()){session=entry.toMap();break;}
        if(session.isEmpty()||session.value("draftRevision").toString()!=it.value().value("expectedRevision").toString())continue;
        sendHeldDraft(it.value());
    }
}
QUrl Controller::layoutSettingsUrl() const {
    QString directory = qEnvironmentVariable("PAL_STATE_DIR");
    if (directory.isEmpty()) directory = qEnvironmentVariable("CERE_STATE_DIR");
    if (directory.isEmpty()) {
        const auto state = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation);
        directory = state + "/pal";
        const auto current = directory + "/desktop-layout.ini";
        const auto legacy = state + "/cere/desktop-layout.ini";
        if (!QFile::exists(current) && QFile::exists(legacy)) {
            QDir().mkpath(directory);
            QFile::copy(legacy, current);
        }
    }
    return QUrl::fromLocalFile(directory + "/desktop-layout.ini");
}

void Controller::showWorkspace() {
    m_compactShowPending = false;
    stopRoaming(true);
    if (m_panel && !m_expanded) {
        emit flushDrafts();
        delete m_panel;
        m_panel = nullptr;
    }
    m_expanded = true;
    if (!m_panel) {
        auto *window = view("Workspace.qml", false, "PAL");
        m_panel = window;
        // Store logical size only. The compositor places toplevels and owns tiling.
        auto *layout = new QSettings(layoutSettingsUrl().toLocalFile(), QSettings::IniFormat, window);
        const QSize minimum(720, 520);
        const auto limitMinimum = [window, minimum](QScreen *screen) {
            window->setMinimumSize(screen ? minimum.boundedTo(screen->availableSize()) : minimum);
        };
        limitMinimum(window->screen());
        connect(window, &QWindow::screenChanged, window, limitMinimum);
        auto size = layout->value("workspace/size", QSize(1040, 780)).toSize();
        size = size.expandedTo(window->minimumSize());
        if (window->screen()) size = size.boundedTo(window->screen()->availableSize());
        window->resize(size);
        if (layout->value("workspace/maximized", false).toBool()) window->setWindowState(Qt::WindowMaximized);
        auto *saveSize = new QTimer(window);
        saveSize->setInterval(200);
        saveSize->setSingleShot(true);
        const auto rememberSize = [window, layout] {
            if (window->windowState() == Qt::WindowNoState)
                layout->setValue("workspace/size", window->size());
        };
        connect(window, &QWindow::widthChanged, saveSize, [saveSize] { saveSize->start(); });
        connect(window, &QWindow::heightChanged, saveSize, [saveSize] { saveSize->start(); });
        connect(saveSize, &QTimer::timeout, window, rememberSize);
        connect(window, &QWindow::windowStateChanged, layout, [layout](Qt::WindowState state) {
            if (state == Qt::WindowMaximized || state == Qt::WindowNoState)
                layout->setValue("workspace/maximized", state == Qt::WindowMaximized);
        });
        connect(window, &QWindow::visibleChanged, this, [this, rememberSize](bool visible) {
            if (!visible) rememberSize();
            refreshMotion();
        });
    }
    m_panel->setVisible(true);
    m_panel->requestActivate();
    refreshMotion();
    preview("listen");
}
void Controller::copy(const QString &text){QGuiApplication::clipboard()->setText(text);notify("Copied to clipboard");preview("copy");}
void Controller::openPath(const QString &path){QDesktopServices::openUrl(QUrl::fromLocalFile(path));}
// Prose may break a long URL or path anywhere, but a table column keeps its widest word, as
// with word wrapping: columns grow toward their natural width as the view allows, and a table
// that still does not fit scrolls horizontally instead of crushing words into letters.
static void fitTable(QTextTable *table,const QFont &base,qreal available,const QVariantMap &theme,qreal spacing){
    static const QRegularExpression space("\\s+");
    // Qt's default Markdown grid uses platform gray, even on dark character palettes.
    auto format = table->format();
    format.setBorderCollapse(true);
    format.setBorder(1);
    format.setBorderBrush(QColor(theme.value("line").toString()));
    format.setBackground(QColor(theme.value("surface").toString()));
    format.setCellPadding(spacing);
    format.setCellSpacing(0);
    format.setTopMargin(spacing);
    format.setBottomMargin(spacing);
    const int columns=table->columns();
    QList<qreal> least(columns,0),natural(columns,0);
    for(int row=0;row<table->rows();++row)for(int column=0;column<columns;++column){
        auto cell=table->cellAt(row,column);
        if(!cell.isValid()||cell.column()!=column||cell.columnSpan()!=1)continue;
        for(auto it=cell.begin();!it.atEnd();++it){
            const auto block=it.currentBlock();qreal line=0;
            for(auto part=block.begin();!part.atEnd();++part){
                const auto fragment=part.fragment();if(!fragment.isValid())continue;
                const QFontMetricsF metrics(fragment.charFormat().font().resolve(base));
                line+=metrics.horizontalAdvance(fragment.text());
                for(const auto &word:fragment.text().split(space,Qt::SkipEmptyParts))least[column]=std::max(least[column],metrics.horizontalAdvance(word));
            }
            natural[column]=std::max(natural[column],line);
        }
    }
    const qreal chrome=2*(format.cellPadding()+format.border())+format.cellSpacing()+2;
    qreal leastSum=0,naturalSum=0;
    for(int column=0;column<columns;++column){natural[column]=std::max(natural[column],least[column]);leastSum+=least[column]+chrome;naturalSum+=natural[column]+chrome;}
    QList<QTextLength> widths;
    for(int column=0;column<columns;++column){
        const qreal share=naturalSum<=available?1:leastSum>=available?0:(available-leastSum)/std::max<qreal>(1,naturalSum-leastSum);
        widths<<QTextLength(QTextLength::FixedLength,std::ceil(least[column]+(natural[column]-least[column])*share)+chrome);
    }
    format.setColumnWidthConstraints(widths);
    if (table->format() != format) table->setFormat(format);
}
static bool codeBlock(const QTextBlock &block) {
    if (!block.isValid()) return false;
    const auto format = block.blockFormat();
    return format.hasProperty(QTextFormat::BlockCodeFence) || format.hasProperty(QTextFormat::BlockCodeLanguage);
}

QString Controller::messageCodeAt(QQuickTextDocument *quickDocument, int position) const {
    if (!quickDocument) return {};
    auto block = quickDocument->textDocument()->findBlock(position);
    if (!codeBlock(block)) return {};
    while (codeBlock(block.previous())) block = block.previous();
    QStringList lines;
    while (codeBlock(block)) {
        lines.append(block.text());
        block = block.next();
    }
    return lines.join('\n');
}

// A wheel event can carry both axes. A horizontal Flickable will consume angle deltas
// even when the horizontal component is only a small fraction of the vertical one.
class MessageWheelFilter final : public QObject {
public:
    using QObject::QObject;
protected:
    bool eventFilter(QObject *, QEvent *event) override {
        if (event->type() != QEvent::Wheel) return false;
        auto wheel = static_cast<QWheelEvent *>(event);
        if (wheel->phase() == Qt::ScrollBegin || wheel->phase() == Qt::ScrollEnd) return false;
        const QPoint delta = wheel->pixelDelta().isNull() ? wheel->angleDelta() : wheel->pixelDelta();
        if (std::abs(delta.y()) <= std::abs(delta.x())) return false;
        wheel->ignore(); // Let Qt deliver the original event and momentum to the vertical view.
        return true;
    }
};

void Controller::routeMessageWheel(QObject *viewport) {
    if (viewport) viewport->installEventFilter(new MessageWheelFilter(viewport));
}

QVariantList Controller::formatMessage(QQuickTextDocument *quickDocument, qreal proseWidth, qreal spacing,
                                       qreal headerHeight, qreal lineHeight) {
    if (!quickDocument) return {};
    QVariantList codeHeaders;
    auto document=quickDocument->textDocument();
    // A wide table or code block widens the whole document; a right margin keeps every other
    // block at the visible width so reading never needs horizontal scrolling.
    const qreal overflow=proseWidth>0&&document->textWidth()>proseWidth?std::floor(document->textWidth()-proseWidth):0;
    const QColor linkColor(m_theme.value("accentText").toString());
    QList<QPair<int,int>> links;
    QTextCursor edit(document);edit.beginEditBlock();
    for(auto block=document->begin();block.isValid();block=block.next()){
        auto format=block.blockFormat();
        const bool code=codeBlock(block);
        const bool inTable=QTextCursor(block).currentTable()!=nullptr;
        const bool firstCodeLine = code && !codeBlock(block.previous());
        if (firstCodeLine) {
            codeHeaders.append(QVariantMap{{"position", block.position()},
                {"language", format.stringProperty(QTextFormat::BlockCodeLanguage)}});
        }
        qreal gap = block == document->begin() || inTable || code || block.textList() ? 0 : spacing;
        if (format.headingLevel() && block != document->begin()) gap = spacing * 2;
        format.setTopMargin(gap + (firstCodeLine ? headerHeight : 0));
        format.setLineHeight(100 * lineHeight, QTextBlockFormat::ProportionalHeight);
        format.setBottomMargin(0);
        if (code) {
            format.setBackground(QColor(m_theme.value("codeSurface").toString()));
            format.setNonBreakableLines(true);
            format.setLeftMargin(spacing);
            format.setRightMargin(spacing);
        }
        else if(!inTable)format.setRightMargin(overflow);
        if (block.blockFormat() != format) { QTextCursor cursor(block);cursor.setBlockFormat(format); }
        // Markdown anchors keep an explicit foreground from their first parse.
        // Changing TextArea.palette.link alone leaves old replies in the old colour.
        for(auto it=block.begin();!it.atEnd();++it){
            const auto fragment=it.fragment();const auto style=fragment.charFormat();
            if(style.isAnchor()&&!style.anchorHref().isEmpty()&&style.foreground().color()!=linkColor)
                links.append({fragment.position(),fragment.length()});
        }
    }
    // Collect ranges before editing: merging adjacent fragments invalidates their iterators.
    QTextCharFormat link;link.setForeground(linkColor);
    for(const auto &[position,length]:links){QTextCursor cursor(document);cursor.setPosition(position);cursor.setPosition(position+length,QTextCursor::KeepAnchor);cursor.mergeCharFormat(link);}
    if(proseWidth>0)for(auto frame:document->rootFrame()->childFrames())if(auto table=qobject_cast<QTextTable*>(frame))fitTable(table,document->defaultFont(),proseWidth,m_theme,spacing);
    edit.endEditBlock();
    return codeHeaders;
}
void Controller::openMessageLink(const QString &link,const QString &directory){
    if(link.startsWith('#'))return;
    const auto url=QUrl::fromLocalFile(QDir(directory).absolutePath()+"/").resolved(QUrl(link));
    const auto scheme=url.scheme().toLower();
    if(url.isValid()&&(scheme=="https"||scheme=="http"||scheme=="mailto"||(scheme=="file"&&url.isLocalFile())))QDesktopServices::openUrl(url);
}
QString Controller::clipboardText() const { return QGuiApplication::clipboard()->text().left(100000); }
QVariantMap Controller::clipboardContent(){
    QVariantMap result{{"paths",QVariantList{}},{"text",QString()},{"error",QString()},{"handled",false}};
    const QMimeData *mime=QGuiApplication::clipboard()->mimeData();
    if(!mime)return result;

    QList<QUrl> urls=mime->urls();
    bool hasFilePayload=mime->hasUrls();
    // GNOME/Nemo and older KDE file managers may advertise their file list in a
    // desktop-specific format instead of exposing it through QMimeData::urls().
    if(urls.isEmpty())for(const auto &format:{QByteArray("x-special/gnome-copied-files"),QByteArray("application/x-kde4-urilist")}){
        if(!mime->hasFormat(format))continue;
        hasFilePayload=true;
        const auto lines=mime->data(format).split('\n');
        for(auto line:lines){
            line=line.trimmed();
            if(line.isEmpty()||line.startsWith('#')||line=="copy"||line=="cut")continue;
            urls.append(QUrl::fromEncoded(line));
        }
        if(!urls.isEmpty())break;
    }
    // Browsers can include the source URL alongside copied image pixels.
    // Prefer those pixels when the URL is remote; local file lists retain names.
    const bool localFiles=!urls.isEmpty()&&std::all_of(urls.cbegin(),urls.cend(),[](const QUrl &url){return url.isValid()&&url.isLocalFile()&&(url.host().isEmpty()||url.host().compare("localhost",Qt::CaseInsensitive)==0);});
    if(hasFilePayload&&(!mime->hasImage()||localFiles)){
        result["handled"]=true;
        if(urls.isEmpty()){result["error"]="The copied file list is empty or unavailable.";return result;}
        QVariantList paths;QSet<QString> seen;
        for(const auto &url:urls){
            if(!url.isValid()||!url.isLocalFile()||(!url.host().isEmpty()&&url.host().compare("localhost",Qt::CaseInsensitive)!=0)){
                result["error"]="Only local files can be pasted into a chat.";return result;
            }
            const QFileInfo info(url.toLocalFile());
            const QString path=info.canonicalFilePath();
            if(path.isEmpty()||!info.exists()){result["error"]="A copied file is no longer available.";return result;}
            if(!info.isFile()){result["error"]="Only files can be pasted into a chat.";return result;}
            if(!info.isReadable()){result["error"]="A copied file cannot be read.";return result;}
            if(path.size()>4096){result["error"]="A copied file path is too long.";return result;}
            if(!seen.contains(path)){seen.insert(path);paths.append(path);}
            if(paths.size()>8){result["error"]="Paste up to eight files at a time.";return result;}
        }
        result["paths"]=paths;
        return result;
    }

    if(mime->hasImage()){
        result["handled"]=true;
        const QImage image=qvariant_cast<QImage>(mime->imageData());
        if(image.isNull()){result["error"]="The clipboard image could not be read.";return result;}
        if(qint64(image.width())*qint64(image.height())>40000000){result["error"]="The clipboard image is too large to attach.";return result;}
        const QString runtime=runtimePath();
        if(!QFileInfo(runtime).isDir()||!privateRuntime(runtime)){result["error"]="PAL's private runtime directory is unavailable.";return result;}
        const QString directory=runtime+"/clipboard";
        if(!QDir().mkpath(directory)||!QFile::setPermissions(directory,QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner)){
            result["error"]="PAL could not prepare the clipboard image.";return result;
        }
        const QString path=directory+"/"+QUuid::createUuid().toString(QUuid::WithoutBraces)+".png";
        QSaveFile file(path);file.setDirectWriteFallback(false);
        if(!file.open(QIODevice::WriteOnly)||!file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner)||!image.save(&file,"PNG")||!file.commit()){
            file.cancelWriting();result["error"]="PAL could not save the clipboard image.";return result;
        }
        QFile::setPermissions(path,QFileDevice::ReadOwner|QFileDevice::WriteOwner);
        if(QFileInfo(path).size()>20*1024*1024){QFile::remove(path);result["error"]="The clipboard image is larger than 20 MiB.";return result;}
        result["paths"]=QVariantList{path};
        // attachments.import copies the file into durable private storage. Retain
        // this handoff path long enough for the asynchronous broker request.
        QTimer::singleShot(5*60*1000,this,[path]{QFile::remove(path);});
        return result;
    }

    result["text"]=mime->text().left(100000);
    return result;
}
QString Controller::chooseFolder(){return QFileDialog::getExistingDirectory(nullptr,"Choose a trusted project folder",QDir::homePath());}
QString Controller::chooseImage(){return QFileDialog::getOpenFileName(nullptr,"Attach an image",QDir::homePath(),"Images (*.png *.jpg *.jpeg *.webp)");}
QString Controller::chooseFile(){return QFileDialog::getOpenFileName(nullptr,"Open a local file",QDir::homePath());}
QString Controller::chooseSavePath(const QString &suggestedName){
    const QString name=QFileInfo(suggestedName).fileName().isEmpty()?QStringLiteral("export"):QFileInfo(suggestedName).fileName();
    return QFileDialog::getSaveFileName(nullptr,"Save a copy",QDir::home().filePath(name));
}
QString Controller::chooseWorkflow(){return QFileDialog::getOpenFileName(nullptr,"Import a ComfyUI workflow (Export (API))",QDir::homePath(),"ComfyUI API workflow (*.json)");}
QString Controller::chooseProviderImportJson(){return chooseJson("Preview provider accounts from PyGPT");}
QString Controller::chooseJson(const QString &title){
    const auto path=QFileDialog::getOpenFileName(nullptr,title,QDir::homePath(),"JSON (*.json);;All files (*)");
    if(path.isEmpty())return {};QFile file(path);
    if(!file.open(QIODevice::ReadOnly)){notify("PAL could not open "+QFileInfo(path).fileName()+".");return {};}
    const auto value=file.read(2*1024*1024+1);
    if(value.size()>2*1024*1024){notify("Choose a JSON file of 2 MB or less.");return {};}
    return QString::fromUtf8(value);
}
void Controller::sendRealtimeStopOnce(const QString &sessionId){
    if(sessionId.isEmpty()||!connected()||m_stoppedRealtimeSessions.contains(sessionId))return;
    if(m_stoppedRealtimeSessions.size()>256)m_stoppedRealtimeSessions.clear();
    m_stoppedRealtimeSessions.insert(sessionId);
    rpc("realtime.stop",{{"sessionId",sessionId}});
}
int Controller::beginRealtimeStart(QObject *surface,const QString &conversationId,const QString &surfaceId,const QVariantMap &params){
    if(!connected()||conversationId.isEmpty()||surfaceId.isEmpty())return -1;
    // Invalidate any prior pending start on this surface (replacement).
    for(auto &pending:m_pendingRealtimeStarts)if(pending.surfaceId==surfaceId)pending.invalidated=true;
    const int id=rpc("realtime.start",params);
    if(id<0)return -1;
    m_pendingRealtimeStarts.insert(id,{id,conversationId,surfaceId,QPointer<QObject>(surface),m_connectionGeneration,false});
    return id;
}
void Controller::cancelRealtimeStart(const QString &surfaceId){
    if(surfaceId.isEmpty())return;
    for(auto &pending:m_pendingRealtimeStarts)if(pending.surfaceId==surfaceId)pending.invalidated=true;
    if(!m_realtimeSession.isEmpty()&&m_realtimeSurfaceId==surfaceId)stopRealtimeAudioInternal(true,false,QStringLiteral("cancelled"));
}
void Controller::retireRealtimeProcess(QProcess *process,bool synchronous){
    if(!process)return;
    QObject::disconnect(process,nullptr,this,nullptr);
    if(process->state()==QProcess::NotRunning){
        if(synchronous)delete process;else process->deleteLater();
        return;
    }
    if(synchronous){
        process->kill();
        process->waitForFinished(500);
        delete process;
        return;
    }
    connect(process,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),process,&QObject::deleteLater);
    connect(process,&QProcess::errorOccurred,process,[process](QProcess::ProcessError error){
        if(error==QProcess::FailedToStart)process->deleteLater();
    });
    process->kill();
    QTimer::singleShot(1500,process,[p=QPointer<QProcess>(process)]{if(p)p->deleteLater();});
}
bool Controller::startRealtimePlayback(quint64 generation){
    const quint64 playGen=++m_realtimePlaybackGeneration;
    m_realtimePlaybackStarted=false;
    m_realtimePlaybackPending.clear();
    if(m_realtimePlayback){
        retireRealtimeProcess(m_realtimePlayback,false);
        m_realtimePlayback=nullptr;
    }
    QString program=QStandardPaths::findExecutable("pw-play");QStringList args;
    if(!program.isEmpty())args={"--format=s16","--rate="+QString::number(m_realtimeOutputRate),"--channels=1","-"};
    else{program=QStandardPaths::findExecutable("aplay");args={"-q","-t","raw","-f","S16_LE","-r",QString::number(m_realtimeOutputRate),"-c","1"};}
    if(program.isEmpty())return false;
    auto *proc=new QProcess(this);
    m_realtimePlayback=proc;
    proc->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    connect(proc,&QProcess::started,this,[this,proc,generation,playGen]{
        if(generation!=m_realtimeGeneration||playGen!=m_realtimePlaybackGeneration||proc!=m_realtimePlayback||m_realtimeSession.isEmpty())return;
        m_realtimePlaybackStarted=true;
        if(!m_realtimePlaybackPending.isEmpty()){
            proc->write(m_realtimePlaybackPending);
            m_realtimePlaybackPending.clear();
        }
        checkRealtimeReady(generation);
    });
    connect(proc,&QProcess::errorOccurred,this,[this,proc,generation,playGen](QProcess::ProcessError error){
        if(generation!=m_realtimeGeneration||playGen!=m_realtimePlaybackGeneration||proc!=m_realtimePlayback||m_realtimeSession.isEmpty())return;
        const QString msg=error==QProcess::FailedToStart?QStringLiteral("PAL could not start an audio playback program (pw-play or aplay)."):QStringLiteral("Realtime audio playback stopped.");
        failRealtimeAudio(generation,msg);
    });
    connect(proc,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,[this,proc,generation,playGen](int,QProcess::ExitStatus){
        if(generation!=m_realtimeGeneration||playGen!=m_realtimePlaybackGeneration||proc!=m_realtimePlayback||m_realtimeSession.isEmpty())return;
        failRealtimeAudio(generation,QStringLiteral("Realtime audio playback exited unexpectedly."));
    });
    proc->start(program,args,QIODevice::ReadWrite);
    return true;
}
void Controller::checkRealtimeReady(quint64 generation){
    if(generation!=m_realtimeGeneration||m_realtimeSession.isEmpty()||m_realtimeAudioReadyEmitted)return;
    if(!m_realtimePlaybackStarted||!m_realtimeCaptureStarted)return;
    m_realtimeStartTimer.stop();
    m_realtimeAudioReadyEmitted=true;
    emit realtimeAudioReady(m_realtimeSession);
}
void Controller::failRealtimeAudio(quint64 generation,const QString &message){
    if(generation!=m_realtimeGeneration||m_realtimeSession.isEmpty())return;
    notify(message);
    stopRealtimeAudioInternal(connected(),false,message);
}
bool Controller::startRealtimeAudio(const QString &sessionId,int inputRate,int outputRate,const QString &surfaceId){
    if(sessionId.isEmpty()||!connected()||inputRate<8000||inputRate>48000||outputRate<8000||outputRate>48000)return false;
    QString capProgram=QStandardPaths::findExecutable("pw-record");QStringList capArgs;
    if(!capProgram.isEmpty())capArgs={"--format=s16","--rate="+QString::number(inputRate),"--channels=1","-"};
    else{capProgram=QStandardPaths::findExecutable("arecord");capArgs={"-q","-t","raw","-f","S16_LE","-r",QString::number(inputRate),"-c","1"};}
    if(capProgram.isEmpty()){notify("PAL could not start an audio capture program (pw-record or arecord).");return false;}
    stopRealtimeAudioInternal(false,false);
    const quint64 gen=++m_realtimeGeneration;
    m_realtimeSession=sessionId;m_realtimeSurfaceId=surfaceId;m_realtimeOutputRate=outputRate;m_realtimePlaybackUntil=m_clock.elapsed();
    m_realtimePlaybackStarted=false;m_realtimeCaptureStarted=false;m_realtimeAudioReadyEmitted=false;
    if(!startRealtimePlayback(gen)){m_realtimeSession.clear();m_realtimeSurfaceId.clear();notify("PAL could not start an audio playback program (pw-play or aplay).");return false;}
    auto *cap=new QProcess(this);
    m_realtimeCapture=cap;
    cap->setProcessChannelMode(QProcess::SeparateChannels);
    connect(cap,&QProcess::started,this,[this,cap,gen]{
        if(gen!=m_realtimeGeneration||cap!=m_realtimeCapture||m_realtimeSession.isEmpty())return;
        m_realtimeCaptureStarted=true;
        checkRealtimeReady(gen);
    });
    connect(cap,&QProcess::readyReadStandardOutput,this,[this,cap,gen]{
        if(gen!=m_realtimeGeneration||cap!=m_realtimeCapture||m_realtimeSession.isEmpty())return;
        if(!connected()){stopRealtimeAudioInternal(false,false,QStringLiteral("disconnected"));return;}
        auto bytes=cap->readAllStandardOutput();
        while(!bytes.isEmpty()){
            if(gen!=m_realtimeGeneration||m_realtimeSession.isEmpty()||!connected())return;
            const auto chunk=bytes.left(32*1024);bytes.remove(0,chunk.size());
            rpc("realtime.audio",{{"sessionId",m_realtimeSession},{"audio",QString::fromLatin1(chunk.toBase64())}});
        }
    });
    connect(cap,&QProcess::errorOccurred,this,[this,cap,gen](QProcess::ProcessError error){
        if(gen!=m_realtimeGeneration||cap!=m_realtimeCapture||m_realtimeSession.isEmpty())return;
        const QString msg=error==QProcess::FailedToStart?QStringLiteral("PAL could not open the microphone for realtime voice."):QStringLiteral("Realtime microphone capture stopped.");
        failRealtimeAudio(gen,msg);
    });
    connect(cap,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),this,[this,cap,gen](int,QProcess::ExitStatus){
        if(gen!=m_realtimeGeneration||cap!=m_realtimeCapture||m_realtimeSession.isEmpty())return;
        failRealtimeAudio(gen,QStringLiteral("Realtime microphone capture stopped."));
    });
    m_realtimeStartTimer.start(2000);
    cap->start(capProgram,capArgs,QIODevice::ReadOnly);
    return true;
}
void Controller::scheduleRealtimePlaybackComplete(){
    if(!m_realtimePlaybackCompletePending||m_realtimeSession.isEmpty())return;
    const qint64 remaining=m_realtimePlaybackUntil-m_clock.elapsed();
    if(remaining>0||(m_realtimePlayback&&m_realtimePlayback->bytesToWrite()>0)){m_realtimeDrain.start(int(qMax<qint64>(20,remaining+80)));return;}
    m_realtimePlaybackCompletePending=false;rpc("realtime.playbackComplete",{{"sessionId",m_realtimeSession}});
}
void Controller::interruptRealtimeAudio(){
    m_realtimeDrain.stop();m_realtimePlaybackCompletePending=false;m_realtimePlaybackUntil=m_clock.elapsed();
    if(m_realtimeSession.isEmpty())return;
    if(!startRealtimePlayback(m_realtimeGeneration))failRealtimeAudio(m_realtimeGeneration,QStringLiteral("PAL could not restart realtime audio playback."));
}
void Controller::stopRealtimeAudio(bool notifyBroker){
    stopRealtimeAudioInternal(notifyBroker,false);
}
void Controller::stopRealtimeAudioInternal(bool notifyBroker,bool synchronous,const QString &reason){
    const auto id=m_realtimeSession;
    ++m_realtimeGeneration;
    ++m_realtimePlaybackGeneration;
    m_realtimeSession.clear();m_realtimeSurfaceId.clear();
    m_realtimeStartTimer.stop();m_realtimeDrain.stop();
    m_realtimePlaybackCompletePending=false;
    m_realtimePlaybackStarted=false;m_realtimeCaptureStarted=false;m_realtimeAudioReadyEmitted=false;
    m_realtimePlaybackPending.clear();
    auto *capture=std::exchange(m_realtimeCapture,nullptr);
    auto *playback=std::exchange(m_realtimePlayback,nullptr);
    retireRealtimeProcess(capture,synchronous);
    retireRealtimeProcess(playback,synchronous);
    if(!id.isEmpty())emit realtimeAudioStopped(id,reason);
    if(notifyBroker&&!id.isEmpty())sendRealtimeStopOnce(id);
}
QString Controller::saveTextAs(const QString &suggestedName,const QString &text){
    // The dialog confirms overwriting; QSaveFile replaces the file only once the whole text is written.
    const auto filter=suggestedName.endsWith(".json")?QStringLiteral("PAL package (*.json)"):suggestedName.endsWith(".md")?QStringLiteral("Markdown (*.md);;Text (*.txt)"):QStringLiteral("Text (*.txt);;Markdown (*.md)");
    const auto path=QFileDialog::getSaveFileName(nullptr,"Save a copy",QDir::home().filePath(suggestedName),filter);
    if(path.isEmpty())return {};
    QSaveFile file(path);
    if(!file.open(QIODevice::WriteOnly)||file.write(text.toUtf8())<0||!file.commit()){notify("Could not save "+QFileInfo(path).fileName()+": "+file.errorString());return {};}
    return path;
}
void Controller::notify(const QString &text){m_toast=text;emit toastChanged();m_toastTimer.start(8000);}
void Controller::confirmQuitStop(int request){
    if(!m_quitStopRequests.remove(request))return;
    settleQuitStops();
}
void Controller::settleQuitStops(){
    if(!m_stopAndQuit||!m_stateAuthoritative)return;
    if(!m_quitStopRequests.isEmpty())return;
    static const QSet<QString> active{QStringLiteral("starting"),QStringLiteral("working"),QStringLiteral("waiting"),QStringLiteral("stopping")};
    for(auto it=m_quitStopSessions.begin();it!=m_quitStopSessions.end();){
        bool stillActive=false;
        for(const auto &entry:m_state.value("sessions").toList()){
            const auto session=entry.toMap();
            if(session.value("id").toString()==*it){stillActive=active.contains(session.value("status").toString());break;}
        }
        if(stillActive)++it;else it=m_quitStopSessions.erase(it);
    }
    if(!m_quitStopSessions.isEmpty())return;
    m_quitStopTimer.stop();
    QCoreApplication::quit();
}
void Controller::failQuitStop(const QString &message){
    if(!m_stopAndQuit)return;
    m_stopAndQuit=false;m_quitStopRequests.clear();m_quitStopSessions.clear();m_quitStopTimer.stop();notify(message);
}
void Controller::quit(bool stopTasks){
    emit flushDrafts();
    if(m_overlay){rpc("ui.quit",{{"stopTasks",stopTasks}});return;}
    if(!stopTasks){QCoreApplication::quit();return;}
    if(m_stopAndQuit)return;
    if(!connected()){notify("PAL could not confirm that every session stopped while reconnecting. PAL is still open so you can retry.");return;}
    if(!m_stateAuthoritative){notify("PAL is still loading current session state. Retry once state is ready.");return;}
    static const QSet<QString> active{QStringLiteral("starting"),QStringLiteral("working"),QStringLiteral("waiting"),QStringLiteral("stopping")};
    QStringList activeSessions;
    for(const auto &entry:m_state.value("sessions").toList()){
        const auto session=entry.toMap();
        if(!active.contains(session.value("status").toString()))continue;
        activeSessions<<session.value("id").toString();
    }
    if(activeSessions.isEmpty()){QCoreApplication::quit();return;}
    m_stopAndQuit=true;
    for(const auto &id:activeSessions){
        const int request=rpc("session.stop",{{"id",id}});
        if(request<0){failQuitStop("PAL could not confirm that every session stopped. PAL is still open so you can retry.");return;}
        m_quitStopRequests.insert(request);m_quitStopSessions.insert(id);
    }
    if(m_quitStopRequests.isEmpty()){QCoreApplication::quit();return;}
    m_socket.flush();m_quitStopTimer.start();
}
void Controller::refreshMotion(){
    syncApprovalBubble();
    const auto settings=m_state.value("settings").toMap();
    MotionDirector::Context context;
    context.visible=m_pet&&m_pet->isVisible()&&!settings.value("hidden").toBool()&&settings.value("topmost",true).toBool()==m_overlay;
    context.quiet=settings.value("quiet").toBool();context.reduced=settings.value("reducedMotion").toBool();
    context.intensity=settings.value("motionIntensity",.7).toDouble();
    context.idleEnergy=settings.value("idleEnergy",m_animations.value("defaultIdleProfile")).toString();
    if(context.idleEnergy!=m_director.context().idleEnergy)m_idleTimer.stop();
    context.connected=connected();context.dragging=m_dragging;context.hovered=m_petHovered;
    context.waiting=!m_state.value("approvals").toList().isEmpty();
    const auto panels=m_state.value("panels").toMap();
    context.interacting=m_petInteracting;
    context.panel=(m_panel&&m_panel->isVisible())||(m_bubble&&m_bubble->isVisible())||panels.value(m_overlay?"ui":"overlay").toBool();
    for(const auto &s:m_state.value("sessions").toList())
        if(QStringList{"working","starting","stopping"}.contains(s.toMap().value("status").toString()))context.busy=true;
    const auto focus=actingSession();
    const auto mood=m_conversationMoods.value(focus).toMap();
    context.moodSession=focus;context.mood=mood.value("mood","neutral").toString();
    // Selecting an old conversation may restore its expression, never replay
    // the reaction that accompanied that reply when it was live.
    context.moodReactive=mood.value("reactive").toBool()&&focus==m_director.context().moodSession;
    context.expressive=settings.value("expressiveCues",true).toBool();
    for(const auto &entry:m_state.value("sessions").toList()){
        const auto s=entry.toMap();if(s.value("id").toString()!=focus)continue;
        if(QStringList{"working","starting"}.contains(s.value("status").toString()))context.activity=s.value("activity","thinking").toString();
        context.problem=s.value("status").toString()=="error";
        // Session-level attention states can outlive the broker connection or
        // the transient status clip. They still exclude conversational acting.
        if(QStringList{"waiting","interrupted","disconnected"}.contains(s.value("status").toString()))context.expressive=false;
    }
    const bool ownPanel=m_panel&&m_panel->isVisible()&&m_panel->visibility()!=QWindow::Minimized;
    const auto other=m_attention.value(m_overlay?"ui":"overlay").toMap();
    context.listening=(ownPanel&&m_listening)||(panels.value(m_overlay?"ui":"overlay").toBool()&&other.value("listening").toBool());
    const bool paused=!context.visible||!context.connected||context.quiet||context.reduced||context.intensity<=0;
    if(paused!=m_motionPaused){
        m_motionPaused=paused;m_followClock.start();m_settleClock.start();emit motionDynamicsChanged();
    }
    const bool canFollow=context.visible&&context.connected&&!context.quiet&&!context.reduced&&context.intensity>0&&!context.waiting&&!context.busy&&!context.dragging&&!context.panel&&!context.interacting&&settings.value("roaming").toBool();
    if(!canFollow){
        m_roamTimer.stop();
    }
    if(m_roamStep&&!canFollow){
        m_follower.reset(m_petPosition);m_roamStep=false;m_petVelocity={};m_petSubpixel={};emit motionDynamicsChanged();
        if(!context.dragging&&context.connected)settleOrPersist();else syncPetMirror(false);
    }
    context.roaming=m_roamStep;context.roamLeft=m_roamLeft;
    if(!context.visible||!context.connected||context.quiet||context.reduced||context.intensity<=0||context.busy||context.waiting||context.problem||context.dragging)m_successTimer.stop();
    m_director.setContext(context);m_director.reactMood(m_reactionClock.elapsed());publishMotion();
    emit moodContextChanged();
    if(canFollow&&!m_roamTimer.isActive())m_roamTimer.start();
}
QString Controller::actingSession() const {
    if(m_panel&&m_panel->isVisible()&&m_panel->visibility()!=QWindow::Minimized)return m_selected;
    const auto owner=m_overlay?"ui":"overlay";
    if(m_state.value("panels").toMap().value(owner).toBool()){
        const auto id=m_attention.value(owner).toMap().value("sessionId").toString();
        if(!id.isEmpty())return id;
    }
    // Without an open conversation, attend to the most recently updated live task.
    for(const auto &entry:m_state.value("sessions").toList()){
        const auto s=entry.toMap();
        if(QStringList{"starting","working","waiting","stopping"}.contains(s.value("status").toString()))return s.value("id").toString();
    }
    return m_selected;
}
QString Controller::moodOwner() const {
    const auto panels=m_state.value("panels").toMap();
    return panels.value("ui").toBool()?"ui":panels.value("overlay").toBool()?"overlay":
        m_state.value("settings").toMap().value("topmost",true).toBool()?"overlay":"ui";
}
bool Controller::moodSourceEnabled() const {
    if(!connected()||!m_state.value("settings").toMap().value("expressiveCues",true).toBool())return false;
    const auto panels=m_state.value("panels").toMap();const auto owner=moodOwner();
    return owner==(m_overlay?"overlay":"ui")&&
        (panels.value(owner).toBool()||m_director.context().visible);
}
QString Controller::bodyMood() const {
    const auto c=m_director.context();
    return c.expressive&&c.visible&&!c.quiet&&!c.reduced&&c.intensity>0&&c.connected&&
        !c.waiting&&!c.problem&&!c.busy&&!c.dragging&&!c.roaming?c.mood:QString("neutral");
}
void Controller::receiveMood(const QString &sessionId,const QVariantMap &sample){
    if(sessionId.isEmpty()||!m_animations.value("bodyMoods").toMap().value("moods").toMap().contains(sample.value("mood").toString()))return;
    if(m_conversationMoods.value(sessionId).toMap()==sample)return;
    m_conversationMoods[sessionId]=sample;emit conversationMoodsChanged();
}
void Controller::setConversationMood(const QString &sessionId,const QVariantMap &sample){
    if(!moodSourceEnabled()||sessionId!=actingSession())return;
    if(m_conversationMoods.value(sessionId).toMap()==sample)return;
    receiveMood(sessionId,sample);refreshMotion();
    rpc("ui.attention",{{"owner",m_overlay?"overlay":"ui"},{"sessionId",sessionId},
        {"listening",m_listening},{"mood",sample}});
}
void Controller::observeConversation(const QVariantMap &message){
    emit conversationMessage(message);
    const auto sid=message.value("sessionId").toString(),id=message.value("id").toString();
    const auto role=message.value("role").toString();
    if(sid!=actingSession()||(role!="user"&&role!="assistant")||m_cuedMessages.value(sid)==id)return;
    const auto settings=m_state.value("settings").toMap();
    if(!settings.value("expressiveCues",true).toBool())return;
    // Assistant prose belongs to the shared settled classifier, even when it
    // returns neutral. Opening cues remain a fallback if that source is absent,
    // and still provide the narrow user-support cue.
    if(role=="assistant"&&m_sharedMoodReady)return;
    const auto cue=MotionDirector::conversationalCue(message.value("text").toString(),role=="user");
    if(role=="user")m_tenderSession=cue=="tender"?sid:QString();
    if(cue.isEmpty())return;
    if(cue=="tender")m_tenderSession=sid;
    // Never accumulate hidden reactions or repeat a cue for every streaming delta.
    if(m_cuedMessages.size()>128)m_cuedMessages.clear();
    m_cuedMessages[sid]=id;
    const auto context=m_director.context();
    if(!context.visible||context.quiet||context.reduced||context.intensity<=0||context.waiting||context.problem||context.busy)return;
    const auto now=m_reactionClock.elapsed();
    if(m_lastReaction.contains("conversation")&&now-m_lastReaction.value("conversation")<m_animations.value("bodyMoods").toMap().value("fallbackCooldownMs").toInt())return;
    m_lastReaction["conversation"]=now;
    playMotion(cue);
}
void Controller::publishMotion(){
    if(m_motionRevision!=m_director.revision()||m_motion!=m_director.name()){
        m_motionRevision=m_director.revision();m_motion=m_director.name();m_motionToken=m_motionRevision;
        m_motionTimer.stop();
        if(m_director.duration()>0)m_motionTimer.start(m_director.duration());
        emit motionChanged();
    }
    if(m_director.canIdle()){
        if(!m_idleTimer.isActive())m_idleTimer.start(m_director.nextIdleDelay());
    }else m_idleTimer.stop();
}
void Controller::playMotion(const QString &motion){
    const auto now=m_reactionClock.elapsed();
    const int cooldown=motion=="attentive"?6000:motion=="resize"?600:motion=="music"?3000:250;
    if(m_lastReaction.contains(motion)&&now-m_lastReaction.value(motion)<cooldown)return;
    if(m_director.play(motion)){m_lastReaction[motion]=now;publishMotion();}
}
void Controller::restoreMotion(){m_director.finish(m_motionToken);refreshMotion();}
void Controller::preview(const QString &state){
    if(!m_animations.value("clips").toMap().contains(state))return;
    if(m_state.value("settings").toMap().value("topmost",true).toBool()==m_overlay)playMotion(state);
    else rpc("ui.animate",{{"name",state}});
}
void Controller::setPetHovered(bool hovered){
    if(m_petHovered==hovered)return;
    m_petHovered=hovered;refreshMotion();
}
void Controller::clickPet(){
    togglePanel();
    // Opening the panel may request listen; the explicit click reaction follows it.
    preview("clickBlush");
}
void Controller::stopRoaming(bool persist){
    m_follower.reset(m_petPosition);m_petVelocity={};m_petSubpixel={};
    emit motionDynamicsChanged();
    if(!persist){m_settling=false;emit motionDynamicsChanged();}
    if(!m_roamStep)return;
    m_roamStep=false;emit motionDynamicsChanged();
    if(persist&&connected())settleOrPersist();else syncPetMirror(false);
    refreshMotion();
}
// A pet stopped mid-crossing keeps its visible point, then settles wholly onto the
// output holding its center at no more than the roaming speed before persisting.
void Controller::settleOrPersist(){
    if(!m_pet||!m_screen)return;
    const auto target=Placement::pet(m_petPosition,m_pet->size(),m_screen->geometry(),Placement::Mode::Resting);
    if(target==m_petPosition){m_settling=false;emit motionDynamicsChanged();placePet(target,m_screen,true);return;}
    m_settling=true;m_settleTarget=target;m_settlePosition=m_petPosition;m_settleClock.start();emit motionDynamicsChanged();
}
void Controller::roam(){
    auto s=m_state.value("settings").toMap();
    if((!m_director.canIdle()&&!m_roamStep)||!s.value("roaming").toBool()||!m_screen||!m_pet)return;
    const auto active=QJsonDocument::fromJson(hyprQuery("j/activewindow")).object();
    if(active["fullscreen"].toInt()!=0){stopRoaming(true);return;}
    m_followCursor=cursorPosition();m_followScreen=qGuiApp->screenAt(m_followCursor);
    if(!m_followScreen){stopRoaming(true);return;}
    if(!m_roamStep){
        m_follower.reset(m_petPosition);m_followClock.start();
        // Only animate when there is distance to cover. Stationary pets sample
        // the pointer at 5 Hz instead of running a permanent frame timer.
        if(!m_follower.advance(m_followCursor,m_pet->size(),m_followScreen->geometry(),0))return;
        m_roamLeft=m_followCursor.x()<m_petPosition.x()+m_pet->width()/2;
        m_roamStep=true;refreshMotion();emit motionDynamicsChanged();
    }
}
// Called by the primary pet's FrameAnimation, paced by the display instead of
// an unrelated 16 ms timer. The mirror must never advance the follower twice.
void Controller::advancePetMotion(){
    if(m_motionPaused)return;
    if(m_roamStep){followMouse();return;}
    if(!m_settling)return;
    if(!m_pet||!m_screen||m_dragging){m_settling=false;emit motionDynamicsChanged();return;}
    const double dt=std::clamp(m_settleClock.restart()/1000.,0.,.05);
    const QPointF delta=QPointF(m_settleTarget)-m_settlePosition;
    const double distance=std::hypot(delta.x(),delta.y());
    const bool arrived=distance<=75*dt;
    m_settlePosition=arrived?QPointF(m_settleTarget):m_settlePosition+delta*(75*dt/distance);
    const QPoint next=m_settlePosition.toPoint();
    m_petSubpixel=arrived?QPointF():m_settlePosition-next;
    placePet(next,m_screen,arrived,!arrived);
    if(arrived)m_settling=false;
    emit motionDynamicsChanged();
}
void Controller::followMouse(){
    if(!m_followScreen||!m_screen||!m_pet){stopRoaming(false);return;}
    const bool moving=m_follower.advance(m_followCursor,m_pet->size(),m_followScreen->geometry(),m_followClock.restart()/1000.);
    const QPoint position=m_follower.position().toPoint();
    m_petVelocity=m_follower.velocity();m_petSubpixel=m_follower.position()-position;
    emit motionDynamicsChanged();
    const QPoint center=position+QPoint(m_pet->width()/2,m_pet->height()/2);
    QScreen *screen=qGuiApp->screenAt(center);if(!screen)screen=m_screen;
    if(position!=m_petPosition||screen!=m_screen){placePet(position,screen,false,true);m_pet->show();}
    if(!moving){stopRoaming(true);playMotion("land");return;}
    if(std::abs(m_follower.velocity().x())>2){
        const bool left=m_follower.velocity().x()<0;
        if(left!=m_roamLeft){m_roamLeft=left;refreshMotion();}
    }
}
bool Controller::autostartEnabled()const{
    const auto directory=QStandardPaths::writableLocation(QStandardPaths::ConfigLocation)+"/autostart/";
    return QFile::exists(directory+"pal.desktop")||QFile::exists(directory+"cere.desktop");
}
static QString desktopExecArgument(QString value){
    // Desktop Entry Exec is not shell syntax: percent starts a field code even inside quotes.
    if(value.contains('\n')||value.contains('\r'))return {};
    // Quote the argument first, then encode that complete token as a Desktop Entry string.
    value.replace("\\","\\\\").replace("\"","\\\"").replace("`","\\`").replace("$","\\$").replace("%","%%");
    value.replace("\\","\\\\");
    return "\""+value+"\"";
}
bool Controller::setAutostart(bool enabled){
    const QString dir=QStandardPaths::writableLocation(QStandardPaths::ConfigLocation)+"/autostart";
    const QString path=dir+"/pal.desktop";
    const QString legacy=dir+"/cere.desktop";
    if(!enabled){
        const bool currentRemoved=!QFile::exists(path)||QFile::remove(path);
        const bool legacyRemoved=!QFile::exists(legacy)||QFile::remove(legacy);
        if(currentRemoved&&legacyRemoved){emit autostartChanged();return true;}
        notify("Could not remove login startup");return false;
    }
    if(!QDir().mkpath(dir)){notify("Could not create login startup directory");return false;}
    QSaveFile file(path);
    if(!file.open(QIODevice::WriteOnly)){notify("Could not update login startup");return false;}
    const auto program=QCoreApplication::applicationFilePath(),root=desktopExecArgument(m_root);
    auto executable=desktopExecArgument(program);
    if(executable.isEmpty()||root.isEmpty()){notify("Login startup path cannot contain a newline");return false;}
    if(program.contains('%')||program.contains('=')){
        // Resolve a fixed program first; pass the actual binary and its arguments as distinct argv.
        executable="/bin/sh -c "+desktopExecArgument("exec \"$@\"")+" pal "+executable;
    }
    const QString entry=QString("[Desktop Entry]\nType=Application\nName=PAL\nExec=%1 --root %2\nIcon=pal\nTerminal=false\n").arg(executable,root);
    if(file.write(entry.toUtf8())!=entry.toUtf8().size()||!file.commit()){notify("Could not update login startup");return false;}
    if(QFile::exists(legacy)&&!QFile::remove(legacy)){notify("PAL was enabled at login, but the legacy Cere startup entry could not be removed.");}
    emit autostartChanged();return true;
}
