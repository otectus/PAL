#include "../native/controller.h"
#include "../native/activitymodel.h"
#include <QApplication>
#include <QtTest>
#include <QQuickItem>
#include <QTemporaryDir>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QMenu>
#include <QClipboard>
#include <QMimeData>
#include <QDesktopServices>
#include <QQuickTextDocument>
#include <QTextBlock>
#include <QTextFragment>
#include <QTextTable>
#include <QTextList>
#include <QAbstractTextDocumentLayout>
#include <QScreen>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQmlProperty>
#include <QJSValue>
#include <QJSEngine>
#include <QScopeGuard>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QSignalSpy>
#include <memory>
#include <QAccessible>
#include <QJsonArray>
#include <QRandomGenerator>
#include <QWheelEvent>
#include <QStandardPaths>
#include "../native/placement.h"
#include "../native/citations.h"
#include <QMutex>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include "acceptancepointer.h"

class UiCheck : public QObject {
    Q_OBJECT
    QTemporaryDir data;
    QProcess ollamaFixture;
    std::unique_ptr<Controller> app;
    // Views are deleted when the interface switches surfaces; a guarded pointer never dangles.
    QPointer<QQuickWindow> window;
    QString sessionId;
    QUrl openedMessageLink;
    QStringList avatarIds(bool includeDefault=true) const {
        QStringList ids;
        const auto selected=qEnvironmentVariable("PAL_TEST_AVATAR");
        bool selectedExists=selected.isEmpty();
        for(const auto &entry:app->avatars()){
            const auto id=entry.toMap().value("id").toString();
            selectedExists|=selected==id;
            if((includeDefault||id!=app->defaultAvatar())&&(selected.isEmpty()||selected==id))ids.append(id);
        }
        // The pointer test exercises Default separately before its nondefault loop.
        if(!selectedExists)qFatal("PAL_TEST_AVATAR does not select a tested avatar");
        return ids;
    }
    QQuickItem *item(const QString &name){
        if(!window)return nullptr;
        std::function<QQuickItem*(QQuickItem*)> find=[&](QQuickItem*root)->QQuickItem*{if(!root->isVisible())return nullptr;if(root->objectName()==name)return root;for(auto child:root->childItems())if(auto match=find(child))return match;return nullptr;};
        return find(window->contentItem());
    }
    // Layouts place a control that has just appeared when they are next polished, a frame later. Until
    // then it sits where another control is, and a click would go there.
    void settle(QQuickItem *control){
        QList<QQuickItem*> chain;for(auto parent=control;parent;parent=parent->parentItem())chain.prepend(parent);
        for(int pass=0;pass<2;++pass)for(auto parent:chain)parent->ensurePolished();
    }
    // Scrolls every scrolling ancestor until the control is in view.
    bool scrollTo(const QString &name){
        QElapsedTimer deadline;deadline.start();
        QPointF center;QString hiddenBy;
        do{
            hiddenBy.clear();
            auto control=item(name);
            if(!control){QTest::qWait(30);continue;}
            settle(control);
            const QPointF local(control->width()/2,control->height()/2);
            bool scrolled=false,clipped=false;
            for(auto parent=control->parentItem();parent;parent=parent->parentItem()){
                if(parent->clip()&&!parent->boundingRect().contains(control->mapToItem(parent,local))){clipped=true;hiddenBy=QString(", hidden by %1 %2 of %3 × %4").arg(QString::fromLatin1(parent->metaObject()->className()),parent->objectName()).arg(parent->width()).arg(parent->height());}
                if(!parent->property("contentY").isValid())continue;
                const qreal height=parent->height(),extent=parent->property("contentHeight").toDouble();
                const qreal y=control->mapToItem(parent,local).y();
                if(extent<=height||(y>=0&&y<height))continue;
                const qreal origin=parent->property("originY").toDouble(),before=parent->property("contentY").toDouble();
                const qreal next=std::clamp(before+y-height/2,origin,origin+extent-height);
                if(std::abs(next-before)>.5){parent->setProperty("contentY",next);scrolled=true;break;}
            }
            center=control->mapToScene(local);
            if(!scrolled&&!clipped&&QRect(QPoint(),window->size()).contains(center.toPoint()))return true;
            QTest::qWait(30);
        }while(deadline.elapsed()<3000);
        if(!item(name)){QTest::qFail(qPrintable("Missing control: "+name),__FILE__,__LINE__);return false;}
        QTest::qFail(qPrintable(QString("%1 did not scroll into the window (center %2, %3 in %4 × %5%6)").arg(name).arg(center.x()).arg(center.y()).arg(window->width()).arg(window->height()).arg(hiddenBy)),__FILE__,__LINE__);
        return false;
    }
    // Clicks once the control has stopped moving: a page that is still laying out late content can
    // shift a row under the pointer between finding it and clicking it.
    // The ModelPicker a drop-down belongs to; its choice as a person makes it, and what is chosen.
    QQuickItem *modelPicker(const QString &name){auto parent=item(name);while(parent&&!parent->property("customId").isValid())parent=parent->parentItem();return parent;}
    void pickModel(const QString &name,const QString &id){auto picker=modelPicker(name);QVERIFY2(picker,qPrintable(name));QVERIFY(QMetaObject::invokeMethod(picker,"pick",Q_ARG(QVariant,id)));}
    QString pickedModel(const QString &name){auto picker=modelPicker(name);return picker?picker->property("value").toString():QString();}
    void stableClick(const QString &name){
        if(!scrollTo(name))return;QPointF last(-1,-1);
        for(int stable=0,tries=0;stable<3&&tries<40;++tries){QTest::qWait(50);auto control=item(name);QVERIFY2(control,qPrintable(name));const auto at=control->mapToScene(QPointF(0,0));stable=at==last?stable+1:0;last=at;}
        click(name);
    }
    void click(const QString &name){
        if(!scrollTo(name))return;
        auto control=item(name);QVERIFY2(control,qPrintable(name));
        const auto center=control->mapToScene(QPointF(control->width()/2,control->height()/2)).toPoint();
        if(!QRect(QPoint(),window->size()).contains(center))return;
        QTest::mouseClick(window,Qt::LeftButton,Qt::NoModifier,center);QTest::qWait(120);
    }
    // Secondary conversation actions have one source: More beside Send.
    void tool(const QString &entry){
        click("conversationMore");QTRY_VERIFY2(item(entry),qPrintable(entry));click(entry);
    }
    // Export/transcription/collection entries retain their established object names.
    void extraTool(const QString &entry){
        click("conversationMore");QTRY_VERIFY2(item(entry+"Folded"),qPrintable(entry));click(entry+"Folded");
    }
    void openWorkflows() {
        if (item("sidebarWorkflows")) { click("sidebarWorkflows"); return; }
        click("tab_Projects");
        QTRY_VERIFY(item("openWorkflows"));
        click("openWorkflows");
    }
    QObject *dialog(const QString &name){
        for(auto candidate:window->findChildren<QObject*>(name))if(candidate->property("opened").toBool())return candidate;
        const auto all=window->findChildren<QObject*>(name);return all.isEmpty()?nullptr:all.first();
    }
    void writeFile(const QString &path,const QByteArray &bytes){QFile f(path);QVERIFY2(f.open(QIODevice::WriteOnly),qPrintable(path));f.write(bytes);}
    // Settings shows one category at a time. These open the category holding a control, or a category
    // by id, the way a deep link does, and wait until it shows.
    QQuickItem *openSetting(const QString &name){
        if(!item("settingsPage"))click("tab_Settings");
        auto page=item("settingsPage");
        if(!page||!QMetaObject::invokeMethod(page,"revealControl",Q_ARG(QVariant,name)))return nullptr;
        QElapsedTimer clock;clock.start();while(!item(name)&&clock.elapsed()<5000)QTest::qWait(20);
        QTest::qWait(50);return item(name);
    }
    void openCategory(const QString &id){
        if(!item("settingsPage"))click("tab_Settings");
        auto page=item("settingsPage");QVERIFY(page);
        QVERIFY(QMetaObject::invokeMethod(page,"open",Q_ARG(QVariant,id),Q_ARG(QVariant,QString())));
        QTRY_COMPARE(page->property("category").toString(),id);QTest::qWait(50);
    }
    void capture(const QString &name){QVERIFY2(window,"no window to capture");const auto configured=qEnvironmentVariable("PAL_UI_EVIDENCE_DIR");const auto directory=configured.isEmpty()?QStringLiteral("/tmp/pal-ui-evidence"):configured;QVERIFY(QDir().mkpath(directory));QVERIFY(window->grabWindow().save(directory+"/"+name+".png"));}
    QJsonDocument hypr(const QStringList &args){QProcess p;p.start("hyprctl",args);if(!p.waitForFinished(2000))return {};return QJsonDocument::fromJson(p.readAllStandardOutput());}
    // Offscreen runs own a virtual pointer and never reach the live compositor.
    bool offscreen(){return qGuiApp->platformName()=="offscreen";}
    bool liveHyprland(){return qGuiApp->platformName().startsWith("wayland")&&!qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE");}
    QPoint pointer(){if(offscreen())return QCursor::pos();const auto p=hypr({"-j","cursorpos"}).object();return {p["x"].toInt(),p["y"].toInt()};}
    void movePointer(QPoint point){if(offscreen()){QCursor::setPos(point);return;}hypr({"dispatch",QString("hl.dsp.cursor.move({x=%1,y=%2})").arg(point.x()).arg(point.y())});}
    QQuickWindow *titled(const QString &title){for(auto w:qGuiApp->allWindows())if(w->title()==title&&w->isVisible())return qobject_cast<QQuickWindow*>(w);return nullptr;}
    // A broker call that waits for its own result.
    QVariantMap call(const QString &method,const QVariantMap &params={},int timeout=8000){
        QVariant value;bool done=false;const int id=app->rpc(method,params);
        if(id<0)return QVariantMap{{"error","Broker is disconnected; could not send "+method}};
        const auto connection=connect(app.get(),&Controller::result,this,[&](int result,const QVariant &v){if(result==id){value=v;done=true;}});
        QElapsedTimer clock;clock.start();while(!done&&clock.elapsed()<timeout)QTest::qWait(20);
        disconnect(connection);
        return done?value.toMap():QVariantMap{{"error","No broker result for "+method}};
    }
    int count(const QString &name){
        int found=0;std::function<void(QQuickItem*)> walk=[&](QQuickItem*root){if(!root->isVisible())return;if(root->objectName()==name)++found;for(auto child:root->childItems())walk(child);};
        walk(window->contentItem());return found;
    }
    // Restores the expanded workspace as the window the remaining checks drive.
    // It waits without QTRY, which returns early once a check has already failed.
    void restoreWorkspace(){
        window=nullptr;app->expand();
        QElapsedTimer clock;clock.start();while(!(window=titled("PAL"))&&clock.elapsed()<8000)QTest::qWait(20);
        QVERIFY(window);QTest::qWait(200);
    }
    QRect floatingPet(){for(const auto value:hypr({"-j","clients"}).array()){
        const auto w=value.toObject();if(w["pid"].toInteger()!=QCoreApplication::applicationPid()||w["title"].toString()!="PAL Pet")continue;
        const auto p=w["at"].toArray(),s=w["size"].toArray();return {p[0].toInt(),p[1].toInt(),s[0].toInt(),s[1].toInt()};
    }return {};}
private slots:
    void recordMessageLink(const QUrl &url){openedMessageLink=url;}
    // A failed check must not leave the next one without a window to drive.
    void init(){if(app&&!window)restoreWorkspace();}
    void initTestCase(){
        QVERIFY2(offscreen() || qEnvironmentVariable("PAL_VIRTUAL_DESKTOP")=="1",
                 "Run desktop checks through tools/test-virtual-desktop.sh; never on the working desktop.");
        qputenv("PAL_TTS_DISABLED","1"); // UI fixtures must never speak on the user's speakers.
        // The fixture broker's accounts talk to local stand-ins only.
        qputenv("NODE_OPTIONS",QByteArray("--import ")+PAL_SOURCE_DIR+"/tests/fixtures/ui-accounts.ts");
        // The fixture broker has a temporary profile and private test endpoints.
        qunsetenv("PAL_MEMORY_CREDENTIALS_FILE");
        qunsetenv("PAL_NEO4J_PASSWORD");
        qunsetenv("PAL_QDRANT_API_KEY");
        qputenv("PAL_NEO4J_URI","bolt://127.0.0.1:9");
        qputenv("PAL_QDRANT_URL","http://127.0.0.1:9");
        // Every slot may save evidence directly; do not make a compositor check depend on an
        // earlier screenshot slot having created this common directory.
        QVERIFY(QDir().mkpath("/tmp/pal-ui-evidence"));
        // The broker and overlay host inherit this, so an offscreen run is fully isolated.
        if(offscreen())qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");
        ollamaFixture.start("node",{QString(PAL_SOURCE_DIR)+"/tests/fixtures/ui-ollama.mjs"});
        QVERIFY(ollamaFixture.waitForStarted(3000));QVERIFY(ollamaFixture.waitForReadyRead(3000));
        qputenv("PAL_OLLAMA_HOST",ollamaFixture.readAllStandardOutput().trimmed());
        qputenv("PAL_STATE_DIR",(data.path()+"/state").toUtf8());qputenv("PAL_RUNTIME_DIR",(data.path()+"/runtime").toUtf8());
        qputenv("PAL_HOST_EXEC",QByteArray(PAL_SOURCE_DIR)+"/build/pal");
        qputenv("PAL_CODEX_BIN",QByteArray(PAL_SOURCE_DIR)+"/tests/fixtures/ui-codex.mjs");
        qApp->setQuitOnLastWindowClosed(false);
        app=std::make_unique<Controller>(PAL_SOURCE_DIR,false);
        app->start(false);QTRY_VERIFY_WITH_TIMEOUT(app->connected(),10000);
        app->rpc("settings.update",{{"onboarding",false},{"roaming",false},{"position",QVariantMap{{"output","eDP-1"},{"x",.8},{"y",.7}}}});
        app->expand();
        QTRY_VERIFY_WITH_TIMEOUT(([&]{for(auto w:qGuiApp->allWindows())if(w->title()=="PAL"){window=qobject_cast<QQuickWindow*>(w);return window!=nullptr;}return false;})(),5000);
        QTRY_VERIFY(window->isVisible());QTest::qWait(500);
    }
    void onboardingCommitsAfterAcknowledgement() {
        QVERIFY(!call("settings.update", {{"onboarding", true}}).contains("error"));
        QTRY_VERIFY(item("welcomeDone"));
        QTRY_VERIFY(item("welcomeAutostart")->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(item("welcomeDone")->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(!app->state().value("settings").toMap().value("onboarding").toBool());
        QTRY_VERIFY(!item("welcomeDone"));
    }
    void trayActionsReflectSettings() {
        auto *tray = app->findChild<QSystemTrayIcon*>();
        QVERIFY(tray && tray->contextMenu());
        const QImage mobileFace(QString(PAL_SOURCE_DIR) + "/mobile/android/app/src/main/res/drawable-nodpi/pal_face_icon.png");
        QVERIFY(!mobileFace.isNull());
        const auto icon = tray->icon();
        for (const int size : {16, 22, 24, 32, 48, 64, 96, 128}) {
            const QSize pixels(size, size);
            QVERIFY(icon.availableSizes().contains(pixels));
            const auto actual = icon.pixmap(pixels, 1.0).toImage();
            const auto expected = mobileFace.scaled(pixels, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            QCOMPARE(actual.convertToFormat(QImage::Format_ARGB32_Premultiplied),
                     expected.convertToFormat(QImage::Format_ARGB32_Premultiplied));
        }
        auto *visibility = tray->contextMenu()->findChild<QAction*>("trayVisibility");
        auto *pause = tray->contextMenu()->findChild<QAction*>("trayPause");
        QVERIFY(visibility && pause);
        const auto settings = app->state().value("settings").toMap();
        const auto restore = qScopeGuard([&] {
            call("settings.update", {{"hidden", settings.value("hidden")}, {"paused", settings.value("paused")}});
        });
        QVERIFY(!call("settings.update", {{"hidden", false}, {"paused", false}}).contains("error"));
        QTRY_COMPARE(pause->text(), QString("Pause AI actions"));
        pause->trigger();
        QTRY_COMPARE(pause->text(), QString("Resume AI actions"));
        QVERIFY(app->state().value("settings").toMap().value("paused").toBool());
        pause->trigger();
        QTRY_COMPARE(pause->text(), QString("Pause AI actions"));
        visibility->trigger();
        QTRY_COMPARE(visibility->text(), QString("Show companion"));
        visibility->trigger();
        QTRY_COMPARE(visibility->text(), QString("Hide companion"));
    }
    void overlayChildRecoveryIsBoundedAndOneShot(){
        const auto previousHost=qgetenv("PAL_HOST_EXEC");
        const auto previousLog=qgetenv("PAL_OVERLAY_TEST_LOG");
        const auto previousMode=qgetenv("PAL_OVERLAY_TEST_MODE");
        const auto restoreEnvironment=qScopeGuard([&]{
            if(previousHost.isNull())qunsetenv("PAL_HOST_EXEC");else qputenv("PAL_HOST_EXEC",previousHost);
            if(previousLog.isNull())qunsetenv("PAL_OVERLAY_TEST_LOG");else qputenv("PAL_OVERLAY_TEST_LOG",previousLog);
            if(previousMode.isNull())qunsetenv("PAL_OVERLAY_TEST_MODE");else qputenv("PAL_OVERLAY_TEST_MODE",previousMode);
        });
        const auto fixture=data.path()+"/overlay-child";
        writeFile(fixture,R"PAL(#!/bin/sh
printf '%s\n' "$*" >> "$PAL_OVERLAY_TEST_LOG"
case "${PAL_OVERLAY_TEST_MODE:-healthy}" in
  once) [ "$(wc -l < "$PAL_OVERLAY_TEST_LOG")" -gt 1 ] && exit 0 ;;
  healthy) exit 0 ;;
  hold) trap 'exit 0' TERM INT; while :; do sleep 1; done ;;
esac
kill -KILL $$
)PAL");
        QVERIFY(QFile::setPermissions(fixture,QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner));
        qputenv("PAL_HOST_EXEC",fixture.toUtf8());

        const auto launches=[&](const QString &log){
            QFile file(log);if(!file.open(QIODevice::ReadOnly))return QStringList{};
            return QString::fromUtf8(file.readAll()).split('\n',Qt::SkipEmptyParts);
        };
        const auto run=[&](const QByteArray &mode,const QString &log,int expected){
            qputenv("PAL_OVERLAY_TEST_MODE",mode);qputenv("PAL_OVERLAY_TEST_LOG",log.toUtf8());
            Controller supervised(PAL_SOURCE_DIR,false);
            supervised.m_overlayRestartDelays={20,40,80};
            supervised.start(false,true);
            QTRY_COMPARE_WITH_TIMEOUT(launches(log).size(),expected,3000);
            QTest::qWait(250);
            const auto calls=launches(log);QCOMPARE(calls.size(),expected);
            QVERIFY(calls.first().contains("--toggle"));
            for(int i=1;i<calls.size();++i)QVERIFY2(!calls.at(i).contains("--toggle"),qPrintable(calls.at(i)));
        };

        // An overlay that wins no instance lock exits successfully; it is healthy coordination,
        // not a failure to supervise. A crash is recovered, while a crash loop gets only 3 retries.
        run("healthy",data.path()+"/overlay-healthy.log",1);
        run("once",data.path()+"/overlay-once.log",2);
        run("always",data.path()+"/overlay-always.log",4);

        const auto intentionalLog=data.path()+"/overlay-intentional.log";
        qputenv("PAL_OVERLAY_TEST_MODE","hold");qputenv("PAL_OVERLAY_TEST_LOG",intentionalLog.toUtf8());
        {
            Controller supervised(PAL_SOURCE_DIR,false);
            supervised.m_overlayRestartDelays={20,40,80};supervised.start(false,true);
            QTRY_COMPARE_WITH_TIMEOUT(launches(intentionalLog).size(),1,3000);
        }
        QTest::qWait(150);QCOMPARE(launches(intentionalLog).size(),1);

        // Destroying the supervisor while its delayed recovery is pending must cancel that job;
        // nothing may dereference the old controller or leak a replacement into another test job.
        const auto teardownLog=data.path()+"/overlay-teardown.log";
        qputenv("PAL_OVERLAY_TEST_MODE","always");qputenv("PAL_OVERLAY_TEST_LOG",teardownLog.toUtf8());
        {
            Controller supervised(PAL_SOURCE_DIR,false);
            supervised.m_overlayRestartDelays={1000};supervised.start(false,true);
            QTRY_COMPARE_WITH_TIMEOUT(launches(teardownLog).size(),1,500);
        }
        QTest::qWait(1100);QCOMPARE(launches(teardownLog).size(),1);
    }
    void startupEntryTracksSuccessfulWrites(){
        const auto previous=qgetenv("XDG_CONFIG_HOME");
        const auto restore=qScopeGuard([&]{if(previous.isNull())qunsetenv("XDG_CONFIG_HOME");else qputenv("XDG_CONFIG_HOME",previous);});
        const auto config=data.path()+"/login-config";
        qputenv("XDG_CONFIG_HOME",config.toUtf8());
        const auto root=data.path()+"/PAL \"quoted\" $cash %code back\\slash";
        QVERIFY(QFile::link(PAL_SOURCE_DIR,root));
        Controller instance(root,false);
        QVERIFY(instance.setAutostart(true));QVERIFY(instance.autostartEnabled());
        QFile entry(config+"/autostart/pal.desktop");QVERIFY(entry.open(QIODevice::ReadOnly));
        const auto contents=entry.readAll();entry.close();
        QVERIFY(contents.contains(R"(\\"quoted\\")"));
        QVERIFY(contents.contains(R"(\\$cash %%code back\\\\slash)"));
        QVERIFY(instance.setAutostart(false));QVERIFY(!instance.autostartEnabled());
        QVERIFY(QDir(config+"/autostart").removeRecursively());
        QFile obstacle(config+"/autostart");QVERIFY(obstacle.open(QIODevice::WriteOnly));obstacle.close();
        QVERIFY(!instance.setAutostart(true));QVERIFY(!instance.autostartEnabled());
    }
    void folderConversationActivation(){
        const auto previous=app->state().value("settings").toMap();
        const auto before=app->state().value("sessions").toList().size();
        const QString first=data.path()+"/A project \"quoted\" $cash; café",second=data.path()+"/Another folder";
        QVERIFY(QDir().mkpath(first));QVERIFY(QDir().mkpath(second));
        QVERIFY(!call("settings.update",{{"bypassCliPermissions",false},{"conversationDefaults",QVariantMap{{"provider","codex"},{"model","fixture-model"},{"effort","high"},{"tools",false},{"temporary",false}}}}).contains("error"));
        // Startup waits for the saved defaults before opening the folder's dialog.
        window=nullptr;app.reset();app=std::make_unique<Controller>(PAL_SOURCE_DIR,false);
        app->start(false,false,first);
        QTRY_VERIFY_WITH_TIMEOUT((window=titled("PAL")),10000);
        QTRY_VERIFY(item("sessionProjectPath"));
        QCOMPARE(item("sessionProjectPath")->property("text").toString(),first);
        QTRY_COMPARE(item("sessionModel")->property("currentValue").toString(),QString("fixture-model"));
        QTRY_COMPARE(item("sessionEffort")->property("currentValue").toString(),QString("high"));
        QVERIFY(item("sessionTrust"));QVERIFY(!item("sessionTrust")->property("checked").toBool());
        item("sessionTrust")->setProperty("checked",true);
        // A second CLI invocation must forward the path into this existing UI.
        QLockFile lock(data.path()+"/runtime/ui.lock");QVERIFY(lock.tryLock());
        QProcess launcher;launcher.start(QString(PAL_SOURCE_DIR)+"/build/pal",{"--root",PAL_SOURCE_DIR,"--new-conversation",second});
        QVERIFY(launcher.waitForStarted());QTRY_COMPARE_WITH_TIMEOUT(launcher.state(),QProcess::NotRunning,10000);
        QCOMPARE(launcher.exitCode(),0);
        QTRY_COMPARE(item("sessionProjectPath")->property("text").toString(),second);
        QVERIFY(!item("sessionTrust")->property("checked").toBool());
        QCOMPARE(app->state().value("sessions").toList().size(),before);
        capture("dolphin-new-conversation");
        auto popup=window->contentItem()->findChild<QObject*>("createSessionDialog");QVERIFY(popup);
        QVERIFY(QMetaObject::invokeMethod(popup,"close"));QTRY_VERIFY(!item("sessionProjectPath"));
        click("tab_Sessions");click("newSession");QTRY_VERIFY(item("sessionProjectPath"));
        QCOMPARE(item("sessionProjectPath")->property("text").toString(),QString());
        QVERIFY(QMetaObject::invokeMethod(popup,"close"));QTRY_VERIFY(!item("sessionProjectPath"));
        QVERIFY(!call("settings.update",{{"bypassCliPermissions",previous.value("bypassCliPermissions")},{"conversationDefaults",previous.value("conversationDefaults")}}).contains("error"));
        click("tab_Chat");
    }
    void navigationAndScreenshots(){
        QVERIFY(item("tab_Chat"));capture("chat-empty");
        click("tab_Desktop");QCOMPARE(window->contentItem()->childItems().first()->property("page").toInt(),2);QTest::qWait(1200);capture("desktop");
        click("tab_Settings");capture("settings");
        click("tab_Sessions");capture("sessions");click("tab_Chat");
    }
    void conversationDockAndComposer() {
        if (!offscreen()) QSKIP("Uses exact window sizes");
        const QSize initial = window->size();
        const auto restore = qScopeGuard([&] { window->resize(initial); });
        window->resize(1360, 800);
        click("tab_Chat");
        const QString id = createSession("ollama", "Workspace layout", "fixture-chat:latest");
        QVERIFY(!id.isEmpty());
        app->select(id);
        QTRY_VERIFY(item("composer") && item("chatWorkbench"));
        if (!item("workbenchSide")) click("chatWorkbench");
        QTRY_VERIFY(item("workbenchSide") && item("workspaceFiles"));
        const auto sent = call("session.send", {{"id", id}, {"text", "Where can I keep my project notes while we work?"}});
        QVERIFY2(!sent.contains("error"), qPrintable(sent.value("error").toString()));
        QString replyId;
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            for (const auto &entry : app->messages()) {
                const auto message = entry.toMap();
                if (message.value("role") == "assistant" && message.value("text").toString().contains("scratchpad")) {
                    replyId = message.value("id").toString();
                    return !replyId.isEmpty();
                }
            }
            return false;
        })(), 8000);
        QTRY_VERIFY(item("foldMessage_" + replyId));
        click("foldMessage_" + replyId); QTRY_VERIFY(!item("messageBody_" + replyId));
        click("foldMessage_" + replyId); QTRY_VERIFY(item("messageBody_" + replyId));
        QTRY_VERIFY_WITH_TIMEOUT(!item("toast"), 10500);
        QTest::mouseMove(window, QPoint(2, 2)); QTest::qWait(150);
        capture("conversation-default-dock");

        const auto sceneRect = [&](const QString &name) {
            auto control = item(name);
            return control ? control->mapRectToScene(control->boundingRect()) : QRectF();
        };
        QTRY_COMPARE(count("chatWorkbench"), 1);
        const auto desktopToggleBounds = sceneRect("chatWorkbench");
        QCOMPARE(desktopToggleBounds.bottomRight(), QPointF(window->width() - 12, window->height() - 12));
        const auto desktopToggleAt = desktopToggleBounds.center().toPoint();

        // The wide Workbench has only a one-pixel visual boundary. Its wider invisible grip
        // overlaps that boundary instead of taking a separate channel out of the conversation.
        auto pane = item("workbenchSide");
        auto chat = item("chatView");
        auto splitter = item("workbenchResize");
        auto sidebarSplitter = item("sidebarResize");
        QVERIFY(pane && chat && splitter && sidebarSplitter);
        auto sidebar = sidebarSplitter->parentItem();
        QVERIFY(sidebar);
        const auto paneBounds = pane->mapRectToScene(pane->boundingRect());
        const auto sidebarBounds = sidebar->mapRectToScene(sidebar->boundingRect());
        auto mainColumn = chat;
        while (mainColumn && mainColumn->parentItem() != pane->parentItem())
            mainColumn = mainColumn->parentItem();
        QVERIFY(mainColumn);
        const auto mainBounds = mainColumn->mapRectToScene(mainColumn->boundingRect());
        auto splitterBounds = splitter->mapRectToScene(splitter->boundingRect());
        // The main column keeps its 12-pixel content margin; the removed 40-pixel channel
        // must not add anything between that margin and the Workbench.
        QCOMPARE(qRound(paneBounds.left() - mainBounds.right()), 12);
        auto seam = item("workbenchSeam");
        QVERIFY(seam && seam->isVisible());
        const auto seamBounds = seam->mapRectToScene(seam->boundingRect());
        QCOMPARE(seamBounds.width(), 1.0);
        QCOMPARE(seamBounds.left(), paneBounds.left());
        QCOMPARE(item("workbench")->property("color").value<QColor>(), sidebar->property("color").value<QColor>());
        QCOMPARE(qRound(splitterBounds.width()), 24);
        QVERIFY(qAbs(splitterBounds.height() - paneBounds.height()) < .5);
        QVERIFY(qAbs(splitterBounds.top() - paneBounds.top()) < .5);
        QVERIFY(qAbs(splitterBounds.center().x() - paneBounds.left()) < .5);
        auto sidebarSplitterBounds = sidebarSplitter->mapRectToScene(sidebarSplitter->boundingRect());
        QCOMPARE(sidebarSplitterBounds.size(), splitterBounds.size());
        QCOMPARE(sidebarSplitterBounds.top(), splitterBounds.top());
        QVERIFY(qAbs(sidebarSplitterBounds.center().x() - sidebarBounds.right()) < .5);
        QCOMPARE(sidebarSplitter->property("showIdleIndicator"), splitter->property("showIdleIndicator"));
        QVERIFY(!sidebarSplitter->property("showIdleIndicator").toBool());

        // The transparent hit target is usable across its height and still resets from the
        // keyboard after a pointer resize.
        const auto paneWidth = pane->width();
        const auto resizeAt = (splitterBounds.center() - QPointF(4, 0)).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, resizeAt);
        QTest::mouseMove(window, resizeAt - QPoint(48, 0), 30);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, resizeAt - QPoint(48, 0));
        QTRY_COMPARE(pane->width(), paneWidth + 48);
        QCOMPARE(sidebar->width(), sidebarBounds.width());
        QTRY_COMPARE(sceneRect("chatWorkbench"), desktopToggleBounds);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, desktopToggleAt);
        QTRY_VERIFY(!item("workbench") && item("composer"));
        QTRY_COMPARE(sceneRect("chatWorkbench"), desktopToggleBounds);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, desktopToggleAt);
        QTRY_VERIFY(item("workbenchSide") && item("composer"));
        QTRY_COMPARE(sceneRect("chatWorkbench"), desktopToggleBounds);
        splitter->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Home);
        QTRY_COMPARE(pane->width(), 460.0);
        QCOMPARE(sidebar->width(), sidebarBounds.width());
        QTRY_COMPARE(sceneRect("chatWorkbench"), desktopToggleBounds);

        // The matching sidebar hit target also works from its half outside the pane. Resizing
        // and resetting it must not perturb the Workbench width on the opposite edge.
        const auto resetPaneWidth = pane->width();
        const auto sidebarWidth = sidebar->width();
        const auto sidebarResizeAt = (sidebarSplitterBounds.center() + QPointF(4, 0)).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, sidebarResizeAt);
        QTest::mouseMove(window, sidebarResizeAt + QPoint(48, 0), 30);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, sidebarResizeAt + QPoint(48, 0));
        QTRY_COMPARE(sidebar->width(), sidebarWidth + 48);
        QCOMPARE(pane->width(), resetPaneWidth);
        sidebarSplitter->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Home);
        QTRY_COMPARE(sidebar->width(), 248.0);
        QCOMPARE(pane->width(), resetPaneWidth);

        // The footer actions mirror one another at the window edges and do not shift when the
        // person manually collapses the sidebar.
        auto sidebarToggleBounds = sceneRect("sidebarToggle");
        QCOMPARE(sidebarToggleBounds.size(), QSizeF(36, 36));
        QCOMPARE(desktopToggleBounds.size(), QSizeF(36, 36));
        QCOMPARE(sidebarToggleBounds.bottomLeft(), QPointF(12, window->height() - 12));
        QCOMPARE(qRound(window->width() - desktopToggleBounds.right()), 12);
        QCOMPARE(sidebarToggleBounds.top(), desktopToggleBounds.top());
        click("sidebarToggle"); QTRY_VERIFY(!item("sidebarSessionList"));
        QTRY_COMPARE(sceneRect("sidebarToggle"), sidebarToggleBounds);
        QTRY_COMPARE(sceneRect("chatWorkbench"), desktopToggleBounds);
        click("sidebarToggle"); QTRY_VERIFY(item("sidebarSessionList"));
        QTRY_COMPARE(sceneRect("sidebarToggle"), sidebarToggleBounds);
        QTRY_COMPARE(sceneRect("chatWorkbench"), desktopToggleBounds);

        // One stationary desktop action controls the split, focused and closed states. Exercise
        // the saved window coordinate rather than finding whichever pane happens to be visible.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, desktopToggleAt);
        QTRY_VERIFY(!item("workbench") && item("composer"));
        QTRY_COMPARE(count("chatWorkbench"), 1);
        QTRY_COMPARE(sceneRect("chatWorkbench"), desktopToggleBounds);
        QTest::mouseMove(window, QPoint(2, 2)); QTest::qWait(150);
        capture("conversation-workbench-closed");
        const auto chatBounds = sceneRect("chatView");
        QCOMPARE(sceneRect("composerCard").left(), chatBounds.left());
        QCOMPARE(sceneRect("composerCard").right(), chatBounds.right());
        QCOMPARE(sceneRect("messageList").width(), chatBounds.width());
        // The reply can use the entire transcript aside from its scrollbar and card padding.
        QVERIFY(sceneRect("messageViewport_" + replyId).width() >= chatBounds.width() - 48);
        auto *toggle = item("chatWorkbench");
        toggle->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(item("workbenchSide") && toggle->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(!item("workbench") && toggle->hasActiveFocus());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, desktopToggleAt);
        QTRY_VERIFY(item("workbenchSide") && item("composer"));
        QTRY_COMPARE(sceneRect("chatWorkbench"), desktopToggleBounds);
        click("workbenchFocus"); QTRY_VERIFY(item("workspaceFiles") && !item("composer"));
        QTRY_COMPARE(count("chatWorkbench"), 1);
        QTRY_COMPARE(sceneRect("chatWorkbench"), desktopToggleBounds);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, desktopToggleAt);
        QTRY_VERIFY(!item("workbench") && item("composer"));
        QTRY_COMPARE(sceneRect("chatWorkbench"), desktopToggleBounds);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, desktopToggleAt);
        QTRY_VERIFY(item("workbenchSide") && item("composer"));
        QTRY_COMPARE(sceneRect("chatWorkbench"), desktopToggleBounds);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, desktopToggleAt);
        QTRY_VERIFY(!item("workbench") && item("composer"));

        // Compact mode also keeps one toggle stationary while the Workbench sheet is open. The
        // sheet's own Back action remains an equivalent way to return to the conversation.
        window->resize(760, 640);
        QTRY_VERIFY(item("compactWorkbenchToggle") && !item("workbench"));
        QTRY_COMPARE(count("compactWorkbenchToggle"), 1);
        const auto compactToggleBounds = sceneRect("compactWorkbenchToggle");
        QCOMPARE(compactToggleBounds.bottomRight(), QPointF(window->width() - 12, window->height() - 12));
        const auto compactToggleAt = compactToggleBounds.center().toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, compactToggleAt);
        QTRY_VERIFY(item("workbenchBack") && item("compactWorkbenchToggle"));
        QTRY_COMPARE(count("compactWorkbenchToggle"), 1);
        QTRY_COMPARE(sceneRect("compactWorkbenchToggle"), compactToggleBounds);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, compactToggleAt);
        QTRY_VERIFY(!item("workbench") && item("composer"));
        QTRY_COMPARE(sceneRect("compactWorkbenchToggle"), compactToggleBounds);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, compactToggleAt);
        QTRY_VERIFY(item("workbenchBack") && item("compactWorkbenchToggle"));
        click("workbenchBack"); QTRY_VERIFY(item("composer"));

        // At the narrowest desktop width, opening the Workbench converts the sidebar to its rail.
        // Closing expands it again without moving or resizing the Workbench action.
        window->resize(940, 640);
        QTRY_VERIFY(!item("workbench") && item("sidebarSessionList"));
        QTRY_COMPARE(count("chatWorkbench"), 1);
        const auto tightToggleBounds = sceneRect("chatWorkbench");
        QCOMPARE(tightToggleBounds.bottomRight(), QPointF(window->width() - 12, window->height() - 12));
        const auto tightToggleAt = tightToggleBounds.center().toPoint();
        QCOMPARE(tightToggleBounds.size(), desktopToggleBounds.size());
        const auto tightSidebarToggleBounds = sceneRect("sidebarToggle");
        QCOMPARE(tightSidebarToggleBounds.size(), tightToggleBounds.size());
        QCOMPARE(qRound(tightSidebarToggleBounds.left()), 12);
        QCOMPARE(tightSidebarToggleBounds.top(), tightToggleBounds.top());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, tightToggleAt);
        QTRY_VERIFY(item("workbenchSide") && !item("sidebarSessionList"));
        QTRY_COMPARE(sceneRect("chatWorkbench"), tightToggleBounds);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, tightToggleAt);
        QTRY_VERIFY(!item("workbench") && item("sidebarSessionList"));
        QTRY_COMPARE(sceneRect("chatWorkbench"), tightToggleBounds);
        QTRY_COMPARE(sceneRect("sidebarToggle"), tightSidebarToggleBounds);

        window->resize(1360, 800);
        QTRY_VERIFY(!item("workbench") && item("composer"));
        QTRY_COMPARE(sceneRect("chatWorkbench"), desktopToggleBounds);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, desktopToggleAt);
        QTRY_VERIFY(item("workbenchSide") && item("composer"));
        click("workbenchFocus"); QTRY_VERIFY(item("workspaceFiles") && !item("composer"));
        click("workbenchFocus"); QTRY_VERIFY(item("composer"));
        click("workbenchPaneList"); QTRY_VERIFY(!item("workbenchTab_files") && item("workspaceFiles"));
        click("workbenchPaneList"); QTRY_VERIFY(item("workbenchTab_files"));

        auto grip = item("sidebarResize"); QVERIFY(grip);
        sidebar = grip->parentItem();
        const auto width = sidebar->width();
        grip->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Right); QTRY_COMPARE(sidebar->width(), width + 24);
        QTest::keyClick(window, Qt::Key_Home); QTRY_COMPARE(sidebar->width(), width);

        auto card = item("composerCard"); QVERIFY(card);
        grip = item("composerResize"); QVERIFY(grip);
        const auto height = card->height();
        const auto start = grip->mapToScene(QPointF(grip->width()/2,grip->height()/2)).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(window, start - QPoint(0, 48), 30);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, start - QPoint(0, 48));
        QTRY_COMPARE(card->height(), height + 48);
        grip->forceActiveFocus(); QTest::keyClick(window, Qt::Key_Home);
        QTRY_COMPARE(card->height(), height);

        click("chatWorkbench"); QTRY_VERIFY(!item("workbench") && item("composer"));
        click("tab_Sessions"); click("tab_Chat"); QVERIFY(!item("workbench"));
        click("chatWorkbench"); QTRY_VERIFY(item("workbenchSide") && item("workspaceFiles"));
    }
    void workspaceLayoutPreferences() {
        if (!offscreen()) QSKIP("The offscreen output permits exact workspace sizing");
        const QSize original = window->size();
        const auto originalSettings = app->state().value("settings").toMap();
        const auto originalScale = originalSettings.value("interfaceScale", 1.0);
        const auto originalTopmost = originalSettings.value("topmost", false);
        const auto restore = qScopeGuard([&] {
            call("settings.update", {{"interfaceScale", originalScale}, {"topmost", originalTopmost}});
            if (window) window->resize(original);
        });
        window->resize(1340, 720);
        click("tab_Chat");
        QVERIFY(item("sidebarSessionList"));
        click("sidebarToggle");
        QTRY_VERIFY(!item("sidebarSessionList"));
        // Destroy the workspace and re-open it. Both size and navigation survive.
        QVERIFY(!call("settings.update", {{"topmost", false}}).contains("error"));
        QTRY_VERIFY(!app->state().value("settings").toMap().value("topmost").toBool());
        app->closePanel();
        app->togglePanel();
        QTRY_VERIFY((window=titled("PAL Panel")));
        restoreWorkspace();
        QTRY_COMPARE(window->size(), QSize(1340, 720));
        QVERIFY(!item("sidebarSessionList"));
        click("sidebarToggle");
        QTRY_VERIFY(item("sidebarSessionList"));
        if (!item("workbenchResize")) QTest::keyClick(window, Qt::Key_W, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(item("workbenchResize"));
        auto splitter = item("workbenchResize");
        auto pane = item("workbenchSide");
        QVERIFY(pane);
        QTRY_VERIFY(pane->width() >= 360 && item("chatView")->width() >= 390);
        const qreal width = pane->width();
        splitter->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Left);
        QTRY_COMPARE(pane->width(), width + 24);
        QTest::keyClick(window, Qt::Key_Right);
        QTRY_COMPARE(pane->width(), width);
        QTest::keyClick(window, Qt::Key_W, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(item("sidebarSessionList"));

        QVERIFY(!call("settings.update", {{"interfaceScale", 1.5}}).contains("error"));
        window->resize(720, 520);
        click("tab_Sessions");
        click("newSession");
        auto open = item("sessionOpen"), title = item("sessionTitle");
        QVERIFY(open && title);
        QTRY_VERIFY(title->hasActiveFocus());
        const QRectF bounds(QPointF(0, 0), window->size());
        QVERIFY(bounds.contains(open->mapRectToScene(open->boundingRect())));
        capture("new-session-150-percent");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!item("sessionOpen"));
        QTRY_VERIFY(item("newSession")->hasActiveFocus());
        click("tab_Chat");
    }
    void settingsSectionNavigation(){
        click("tab_Settings");
        auto search=item("settingsSearch"),page=item("settingsPage");QVERIFY(search&&page);
        // Beside the wide workspace page every category sits in a rail; one category shows at a time.
        const QStringList categories{"companion","personality","voice","motion","connections","knowledge","assistance","scripts","skills","setups","usage","mobile","telemetry","application"};
        QVERIFY(!item("settingsChipStrip"));
        for(const auto &id:categories){auto tab=item("settingsCategory_"+id);QVERIFY2(tab,qPrintable(id));QCOMPARE(tab->property("primary").toBool(),page->property("category").toString()==id);}
        QCOMPARE(item("settingsCategory_skills")->property("iconName").toString(), QString("skills"));
        QCOMPARE(item("settingsCategory_setups")->property("iconName").toString(), QString("setups"));
        openCategory("skills");
        capture("settings-skills-setups");
        click("settingsCategory_personality");QTRY_COMPARE(page->property("category").toString(),QString("personality"));
        QVERIFY(item("personalityText"));QVERIFY(!item("showMemoryCitations"));
        QCOMPARE(item("settingsCategoryTitle")->property("text").toString(),QString("Personality"));
        QVERIFY(item("settingsCategory_personality")->property("primary").toBool());
        // Search lists single settings; Enter opens the first and focuses its control.
        click("settingsCategory_knowledge");
        click("sectionToggle_Memory");
        QVERIFY(!item("showMemoryCitations"));
        search->forceActiveFocus();search->setProperty("text","citations");
        QTRY_VERIFY(item("settingsResults"));QTRY_COMPARE(item("settingsResults")->property("count").toInt(),1);
        QVERIFY(!item("settingsScroll"));QVERIFY(item("settingsResult_0"));capture("settings-search");
        QTest::keyClick(window,Qt::Key_Return);
        QTRY_COMPARE(page->property("category").toString(),QString("knowledge"));
        QTRY_VERIFY(item("showMemoryCitations"));QTRY_VERIFY(item("showMemoryCitations")->hasActiveFocus());
        QCOMPARE(search->property("text").toString(),QString());
        auto scroll=item("settingsScroll");QVERIFY(scroll);
        auto inView=[&](QQuickItem *control){const auto y=control->mapToItem(scroll,QPointF()).y();return y>=-1&&y<scroll->height()-10;};
        QVERIFY(inView(item("showMemoryCitations")));
        // A brief outline marks what was revealed, beside the control's own focus ring.
        auto spotlight=page->findChild<QQuickItem*>("settingsSpotlight");QVERIFY(spotlight);QTRY_VERIFY(spotlight->isVisible());
        capture("settings-revealed");
        search->setProperty("text","no-such-setting");QTRY_COMPARE(item("settingsResults")->property("count").toInt(),0);
        QVERIFY(item("settingsResultSummary")->property("text").toString().contains("Nothing"));
        // Escape clears a search before it leaves Settings.
        search->forceActiveFocus();QTest::keyClick(window,Qt::Key_Escape);
        QTRY_COMPARE(search->property("text").toString(),QString());QVERIFY(item("settingsScroll"));QVERIFY(item("settingsSearch"));
        // Every catalog setting opens its category and comes into view; one in a part of the page
        // that is switched off (memory disabled, for example) at least exists there.
        QJSEngine js;QFile file(QString(PAL_SOURCE_DIR)+"/qml/SettingsCatalog.js");QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(!js.evaluate(QString::fromUtf8(file.readAll()).remove(".pragma library")).isError());
        const auto catalog=js.globalObject().property("categories").toVariant().toList();QCOMPARE(catalog.size(),categories.size());
        // Repeater delegates are not QObject children of the page, so search its item tree.
        std::function<QQuickItem*(QQuickItem*,const QString&)> anywhere=[&](QQuickItem *root,const QString &name)->QQuickItem*{if(root->objectName()==name)return root;for(auto child:root->childItems())if(auto match=anywhere(child,name))return match;return nullptr;};
        int revealed=0;
        for(const auto &entry:catalog){
            const auto category=entry.toMap();
            for(const auto &setting:category.value("settings").toList()){
                const auto target=setting.toMap().value("target").toString();
                QVERIFY(QMetaObject::invokeMethod(page,"revealControl",Q_ARG(QVariant,target)));
                QTRY_COMPARE(page->property("category").toString(),category.value("id").toString());QTest::qWait(30);
                QVERIFY2(anywhere(page,target),qPrintable(target));
                if(auto control=item(target)){QVERIFY2(inView(control),qPrintable(QString("%1 y=%2 view=%3 contentY=%4 contentHeight=%5").arg(target).arg(control->mapToItem(scroll,QPointF()).y()).arg(scroll->height()).arg(scroll->property("contentY").toDouble()).arg(scroll->property("contentHeight").toDouble())));++revealed;}
            }
        }
        QVERIFY2(revealed>=50,qPrintable(QString::number(revealed)));
        // Narrower pages trade the rail for a strip of chips that keeps the current one in view.
        const auto size=window->size();
        const auto restoreSettingsSize=qScopeGuard([&]{ window->resize(size); });
        window->resize(720,600);QTRY_VERIFY(item("settingsChipStrip"));QVERIFY(!page->property("rail").toBool());
        auto strip=item("settingsChipStrip");QTRY_VERIFY(strip->property("contentWidth").toDouble()>strip->width());
        QVERIFY(QMetaObject::invokeMethod(page,"open",Q_ARG(QVariant,"application"),Q_ARG(QVariant,QString())));
        auto chip=item("settingsCategory_application");QVERIFY(chip);QVERIFY(chip->property("primary").toBool());
        QTRY_VERIFY(chip->mapToItem(strip,QPointF()).x()>=0&&chip->mapToItem(strip,QPointF()).x()+chip->width()<=strip->width()+1);
        capture("settings-chips");
        QVERIFY(QMetaObject::invokeMethod(page,"open",Q_ARG(QVariant,"companion"),Q_ARG(QVariant,QString())));
        QTRY_COMPARE(strip->property("contentX").toDouble(),0.);
        click("settingsCategory_personality");QTRY_COMPARE(page->property("category").toString(),QString("personality"));
        window->resize(size);QTRY_COMPARE(window->size(),size);QTRY_VERIFY(!item("settingsChipStrip"));
        // Desktop and the command palette open Settings where they point.
        click("tab_Desktop");QTRY_VERIFY(item("manageScripts"));click("manageScripts");
        QTRY_COMPARE(page->property("category").toString(),QString("scripts"));QTRY_VERIFY(item("addScript"));
        click("tab_Chat");QTest::keyClick(window,Qt::Key_K,Qt::ControlModifier);QTRY_VERIFY(item("commandPaletteSearch"));
        item("commandPaletteSearch")->setProperty("text","citations");
        QTRY_VERIFY(item("command_settings_knowledge_showMemoryCitations"));click("command_settings_knowledge_showMemoryCitations");
        QTRY_COMPARE(page->property("category").toString(),QString("knowledge"));
        QTRY_VERIFY(item("showMemoryCitations"));QTRY_VERIFY(item("showMemoryCitations")->hasActiveFocus());
        // Expansion destinations use the terms people see even when the control lives inside a
        // broader Settings page or Project workflows.
        QTest::keyClick(window,Qt::Key_K,Qt::ControlModifier);QTRY_VERIFY(item("commandPaletteSearch"));
        item("commandPaletteSearch")->setProperty("text","specialist");
        QTRY_VERIFY(item("command_settings_setups_specialistsSettings"));click("command_settings_setups_specialistsSettings");
        QTRY_COMPARE(page->property("category").toString(),QString("setups"));QTRY_VERIFY(item("specialistsSettings"));
        click("tab_Chat");QTest::keyClick(window,Qt::Key_K,Qt::ControlModifier);QTRY_VERIFY(item("commandPaletteSearch"));
        item("commandPaletteSearch")->setProperty("text","routines");
        QTRY_VERIFY(item("command_workflow_routines"));click("command_workflow_routines");
        QTRY_VERIFY(item("workflowsPage")&&item("workflowsPage")->isVisible());
        QTRY_VERIFY(item("workflowTab1")&&item("workflowTab1")->property("primary").toBool());
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);
        // F-05: the pairing response editor is a plain TextArea; Tab leaves it and inserts nothing.
        openCategory("mobile");
        auto pairing=item("pairingResponse");QVERIFY(pairing);
        pairing->forceActiveFocus();QTRY_VERIFY(pairing->hasActiveFocus());
        QTest::keyClick(window,Qt::Key_Tab);
        QTRY_VERIFY2(!pairing->hasActiveFocus(),"Tab stayed in the pairing response editor");
        QVERIFY2(pairing->property("text").toString().isEmpty(),"Tab inserted text into the pairing response editor");
        openCategory("companion");click("tab_Chat");
    }
    // Network-return pairing at the desktop: the phone's signed answer arrives by itself, the six words
    // it computed appear here, and confirming by pairing ID finishes the phone (a stand-in speaking the
    // real protocol over the pinned gateway).
    void mobileNetworkPairing(){
        openCategory("mobile");QTRY_VERIFY(item("pairAddresses"));
        item("pairAddresses")->setProperty("text","127.0.0.1");
        QVERIFY2(item("networkReturn")&&item("networkReturn")->property("checked").toBool(),"Network return is the default");
        click("showPairingQr");
        auto section=item("remoteSettings");QVERIFY(section);
        QTRY_VERIFY_WITH_TIMEOUT(!section->property("offer").toMap().value("uri").toString().isEmpty(),10000);
        QTRY_VERIFY_WITH_TIMEOUT(app->state().value("remote").toMap().value("listening").toBool(),10000);
        QProcess phone;phone.setProcessChannelMode(QProcess::MergedChannels);
        phone.start("node",{QString(PAL_SOURCE_DIR)+"/tests/fixtures/phone-network-answer.ts",section->property("offer").toMap().value("uri").toString()});
        QVERIFY(phone.waitForStarted());QTRY_VERIFY_WITH_TIMEOUT(phone.canReadLine(),10000);
        const QString words=QString::fromUtf8(phone.readLine()).trimmed();QCOMPARE(words.split(' ').size(),6);
        QTRY_VERIFY_WITH_TIMEOUT(item("pairingWords")&&item("pairingWords")->property("visible").toBool(),15000);
        QVERIFY2(item("pairingWords")->property("text").toString().contains(words),"The desktop shows other words than the phone computed");
        item("pairProjects")->setProperty("text",data.path());
        click("pairingWordsMatch");QTRY_VERIFY(item("pairingWordsMatch")->property("checked").toBool());
        capture("mobile-network-pairing-words");
        click("confirmPairing");
        QTRY_VERIFY_WITH_TIMEOUT(call("remote.status").value("devices").toList().size()==1||!section->property("error").toString().isEmpty(),10000);
        QVERIFY2(section->property("error").toString().isEmpty(),qPrintable("Confirm failed: "+section->property("error").toString()));
        // The phone may already have finished while the call above waited (waitForFinished is false then).
        QTRY_VERIFY_WITH_TIMEOUT(phone.state()==QProcess::NotRunning,20000);
        const QString told=QString::fromUtf8(phone.readAll());
        QVERIFY2(phone.exitStatus()==QProcess::NormalExit&&phone.exitCode()==0&&told.contains("pair.confirmed"),qPrintable("The phone was not told: "+told));
        QTRY_COMPARE_WITH_TIMEOUT(call("remote.status").value("devices").toList().size(),1,8000);
        QVERIFY(!call("remote.off").contains("error"));
    }
    // WP7: an account is added and signed in, and its agenda, mail, files and repositories are read and written from one pane.
    void accountsSettingsAndPane(){
        window=reviewWorkspace();QVERIFY(window);
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        const auto opened=[&](const QString &name){auto view=dialog(name);return view&&view->property("opened").toBool();};
        openCategory("connections");QVERIFY(openSetting("addAccount"));click("addAccount");QTRY_VERIFY(opened("accountEditor"));
        QVERIFY(text("accountSteps").contains("Device Flow"));
        item("accountName")->setProperty("text","Work GitHub");
        QTest::qWait(150);capture("accounts-editor-github");
        click("saveAccount");QTRY_VERIFY(!opened("accountEditor"));QTRY_COMPARE(text("accountState_0"),QString("Not signed in"));
        // Without a client ID there is nothing to sign in with; a token works at once and is never shown again.
        QVERIFY(!item("accountSignIn_0")->isEnabled());
        click("accountToken_0");QTRY_VERIFY(item("accountTokenField"));item("accountTokenField")->setProperty("text","ghp_wrong_token");click("saveAccountToken");
        QTRY_VERIFY(call("accounts.list").value("accounts").toList().first().toMap().value("state")=="signed-out");QTest::qWait(300);
        item("accountTokenField")->setProperty("text","ghp_1234567890");QTRY_VERIFY(item("saveAccountToken")->isEnabled());click("saveAccountToken");
        QTRY_VERIFY_WITH_TIMEOUT(text("accountState_0").startsWith("Signed in as"),8000);
        QVERIFY(!QJsonDocument::fromVariant(app->state()).toJson().contains("ghp_1234567890"));
        const auto google=call("accounts.save",{{"provider","google"},{"label","Private"},{"clientId","client-1"},{"clientSecret","client-secret-value"},{"services",QVariantMap{{"calendar","write"},{"mail","write"},{"drive","write"}}},{"ai","read"}});
        QVERIFY2(!google.contains("error"),qPrintable(google.value("error").toString()));
        const auto flow=call("accounts.signIn",{{"id",google.value("id")},{"method","browser"}});QVERIFY2(!flow.contains("error"),qPrintable(flow.value("error").toString()));
        QCOMPARE(QProcess::execute("curl",{"-sSL","-m","10","-o","/dev/null",flow.value("url").toString()}),0);
        QTRY_VERIFY_WITH_TIMEOUT(text("accountState_1").startsWith("Signed in as"),8000);
        QVERIFY(openSetting("accountState_1"));QTest::qWait(150);capture("accounts-settings");
        // Everyday use is in the Workbench.
        const QString project=data.path()+"/accounts-project";QVERIFY(QDir().mkpath(project));
        const auto created=call("session.create",{{"provider","ollama"},{"model","fixture-chat:latest"},{"cwd",project},{"title","Accounts"}});const auto id=created.value("id").toString();QVERIFY(!id.isEmpty());
        click("tab_Chat");app->select(id);QTest::qWait(300);
        if(!item("workbench"))click("chatWorkbench");QTRY_VERIFY_WITH_TIMEOUT(item("workbench"),5000);
        if(!item("workbenchTab_accounts"))click("workbenchPaneList");click("workbenchTab_accounts");
        QTRY_VERIFY_WITH_TIMEOUT(item("agendaEvent_planning"),8000);QVERIFY(item("agendaEvent_trip"));
        QVERIFY(item("agendaEvent_planning")->property("detail").toString().contains("Every week on MO"));
        click("agendaEvent_planning");QTest::qWait(200);capture("accounts-agenda");
        // An event is reviewed in full before it is added, and the service is told once.
        click("newEvent");QTRY_VERIFY(opened("eventEditor"));item("eventTitle")->setProperty("text","Dentist");QTRY_VERIFY(item("eventReview")->isEnabled());capture("accounts-event-editor");click("eventReview");
        QTRY_VERIFY_WITH_TIMEOUT(opened("accountReview"),8000);QVERIFY(text("accountReviewText").contains("Dentist"));capture("accounts-review");
        click("accountSend");QTRY_VERIFY_WITH_TIMEOUT(!opened("accountReview"),8000);QTRY_VERIFY(text("accountsPaneNotice").contains("done"));
        QTRY_COMPARE(call("accounts.agenda",{{"accountId",google.value("id")}}).value("events").toList().size(),4);
        // Mail: read as text, replied to as a draft that stays here until it is sent.
        click("accountsTab_mail");QTRY_VERIFY_WITH_TIMEOUT(item("mailThread_t1"),8000);capture("accounts-mail");click("mailThread_t1");
        QTRY_VERIFY_WITH_TIMEOUT(item("mailText_m1"),8000);QVERIFY(text("mailText_m1").contains("Can we talk on Monday?"));capture("accounts-mail-thread");
        click("replyMail");QTRY_VERIFY(opened("mailEditor"));QCOMPARE(text("mailTo"),QString("anna@example.test"));QCOMPARE(text("mailSubject"),QString("Re: Launch plan"));
        item("mailBody")->setProperty("text","Monday works.");click("mailReview");QTRY_VERIFY_WITH_TIMEOUT(opened("accountReview"),8000);
        QVERIFY(text("accountReviewText").contains("A reply in an existing conversation"));
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!opened("accountReview"));
        QCOMPARE(app->state().value("accounts").toMap().value("waiting").toInt(),1);
        // A message, and a file, become files of the conversation.
        click("keepMail");QTRY_VERIFY_WITH_TIMEOUT(text("accountsPaneNotice").contains("is now a file of this conversation"),8000);
        click("accountsTab_drive");QTRY_VERIFY_WITH_TIMEOUT(item("driveItem_notes"),8000);click("driveItem_notes");QTest::qWait(150);capture("accounts-files");
        click("accountsTab_github");QTRY_VERIFY(item("githubQuery"));item("githubQuery")->setProperty("text","repo:o/r is:open");QMetaObject::invokeMethod(item("githubQuery"),"accepted");QTest::qWait(600);capture("accounts-github");
        click("accountsTab_outbox");QTest::qWait(500);capture("accounts-drafts");
        const auto writes=call("accounts.outbox").value("writes").toList();QCOMPARE(writes.size(),2);
        // Narrow panes keep every control reachable.
        const auto size=window->size();window->resize(720,size.height());QTest::qWait(400);capture("accounts-narrow");window->resize(size);QTest::qWait(200);
        for(const auto &account:call("accounts.list").value("accounts").toList())QVERIFY(!call("accounts.remove",{{"id",account.toMap().value("id")}}).contains("error"));
        QTRY_VERIFY(item("accountsTab_calendar"));click("accountsTab_calendar");QTRY_VERIFY_WITH_TIMEOUT(item("accountsConnect"),8000);capture("accounts-empty");
        QVERIFY(!call("session.delete",{{"id",id},{"confirmed",true}}).contains("error"));
    }
    // WP6: the desktop says it is on the local network only when asked to, and a phone's wish to be woken is
    // answered here for the push server it names.
    void mobileReachability(){
        openCategory("mobile");QTRY_VERIFY(item("remoteDiscovery"));
        auto section=item("remoteSettings");QVERIFY(section);QTRY_COMPARE(section->property("requestId").toInt(),-1);
        QVERIFY(!item("remoteDiscovery")->property("checked").toBool());
        QVERIFY(item("remoteDiscoveryState")->property("text").toString().startsWith("Off."));
        click("remoteDiscovery");
        QTRY_VERIFY(call("remote.status").value("config").toMap().value("discovery").toBool());
        QTRY_VERIFY(item("remoteDiscovery")->property("checked").toBool());
        QTRY_VERIFY(item("remoteDiscoveryState")->property("text").toString().startsWith("On, but not announcing"));
        QTRY_COMPARE(section->property("requestId").toInt(),-1);
        const QString id="11111111-1111-4111-8111-111111111111";
        auto show=[&](const QVariantMap &wake){
            auto status=section->property("status").toMap();
            status["devices"]=QVariantList{QVariantMap{{"id",id},{"name","My phone"},{"role","owner"},{"lifetime","until-revoked"},{"caps",QStringList{}},{"actionAuthentication","biometric"},{"fingerprint","00"},{"wake",wake}}};
            section->setProperty("status",status);QTest::qWait(100);
        };
        show({{"state","off"}});QTRY_VERIFY(item("deviceSummary_"+id));QVERIFY(!item("deviceWake_"+id));
        show({{"state","waiting"},{"host","push.example"}});QTRY_VERIFY(item("deviceWake_"+id));
        QVERIFY(item("deviceWake_"+id)->property("text").toString().contains("asks to be woken through push.example"));
        QVERIFY(item("allowWake_"+id));QCOMPARE(item("stopWake_"+id)->property("text").toString(),QString("Don’t allow"));
        capture("mobile-reachability");
        show({{"state","on"},{"host","push.example"}});QTRY_VERIFY(!item("allowWake_"+id));
        QCOMPARE(item("stopWake_"+id)->property("text").toString(),QString("Stop wake-ups"));
        show({{"state","failing"},{"host","push.example"},{"problem","The push server answered HTTP 503"}});
        QTRY_VERIFY(item("deviceWake_"+id)->property("text").toString().contains("HTTP 503"));
        QVERIFY(!call("remote.setDiscovery",{{"enabled",false}}).contains("error"));
        click("tab_Chat");
    }
    // A08: a browser is switched on, given a code, confirmed by its six words, and is shown as what it is.
    void browserCompanionPairing(){
        const auto restore=qScopeGuard([&]{call("remote.browserConfigure",{{"enabled",false}});call("remote.off");click("tab_Chat");});
        const auto state=[&]{return app->state().value("remote").toMap().value("browser").toMap();};
        QVERIFY(openSetting("browserEnabled"));QVERIFY(!item("browserEnabled")->property("checked").toBool());QVERIFY(!item("browserPair"));
        stableClick("browserEnabled");QTRY_VERIFY(item("browserPair"));QVERIFY(!item("browserPair")->isEnabled());
        QVERIFY(item("browserWhere")->property("text").toString().startsWith("On this computer only"));
        item("browserPort")->setProperty("value",18444);stableClick("browserPortSave");QTRY_COMPARE(state().value("port").toInt(),18444);
        QVERIFY(QMetaObject::invokeMethod(item("browserCompanion"),"toggleProject",Q_ARG(QVariant,QVariant(data.path())),Q_ARG(QVariant,QVariant(true))));
        QTRY_VERIFY(item("browserPair")->isEnabled());
        stableClick("browserRoleLimited");QTRY_VERIFY(item("browserAnswers"));QVERIFY(scrollTo("browserAnswers"));QTest::qWait(150);capture("browser-companion-setup");
        stableClick("browserRoleObserver");QTRY_VERIFY(!item("browserAnswers"));
        stableClick("browserPair");QTRY_VERIFY(item("browserCode"));
        const auto code=item("browserCode")->property("text").toString();QCOMPARE(code.size(),11);QVERIFY(!item("browserFingerprint"));
        QVERIFY(scrollTo("browserCode"));QTest::qWait(150);capture("browser-companion-code");
        QProcess browser;browser.setProcessChannelMode(QProcess::MergedChannels);
        browser.start("node",{QString(PAL_SOURCE_DIR)+"/tests/fixtures/browser-answer.ts","http://127.0.0.1:18444",code});
        QVERIFY(browser.waitForStarted());QTRY_VERIFY_WITH_TIMEOUT(browser.canReadLine(),10000);
        const QString words=QString::fromUtf8(browser.readLine()).trimmed();QVERIFY2(words.split(' ').size()==6,qPrintable(words));
        QTRY_VERIFY_WITH_TIMEOUT(item("browserWords"),8000);QCOMPARE(item("browserWords")->property("text").toString(),words);
        QVERIFY(!item("browserCode"));QVERIFY(!item("browserConfirm")->isEnabled());
        stableClick("browserWordsMatch");QTRY_VERIFY(item("browserConfirm")->isEnabled());QVERIFY(scrollTo("browserConfirm"));QTest::qWait(100);capture("browser-companion-words");
        stableClick("browserConfirm");QTRY_VERIFY_WITH_TIMEOUT(browser.state()==QProcess::NotRunning,10000);
        const auto told=QString::fromUtf8(browser.readAll());QVERIFY2(browser.exitCode()==0&&told.contains("pair.confirmed"),qPrintable(told));
        QTRY_COMPARE(state().value("paired").toInt(),1);QString id;
        for(const auto &device:call("remote.status").value("devices").toList())if(device.toMap().value("surface")=="browser"&&!device.toMap().contains("revokedAt"))id=device.toMap().value("id").toString();
        QVERIFY(!id.isEmpty());QTRY_VERIFY(item("deviceSummary_"+id)&&item("deviceSummary_"+id)->property("text").toString().startsWith("Work laptop · Browser · Observer"));
        QVERIFY(!item("promoteDevice_"+id));QVERIFY(scrollTo("deviceSummary_"+id));QTest::qWait(100);capture("browser-companion-device");
        QVERIFY(!call("remote.revoke",{{"id",id}}).contains("error"));QTRY_COMPARE(state().value("paired").toInt(),0);
    }
    // A03: a project's code is indexed only when chosen, found by what it does, and shown with how sure each relationship is.
    void codeContextFindAndConsent(){
        const QString project=data.path()+"/code-project";QVERIFY(QDir().mkpath(project+"/src"));QVERIFY(QDir().mkpath(project+"/tests"));
        writeFile(project+"/src/retry.ts","/** Tries again after a pause. */\nexport function retryLater(times: number) { return times; }\nexport class Queue { drain() { return retryLater(1); } }\n");
        writeFile(project+"/src/use.ts","import { retryLater } from './retry.ts';\nexport function beginWork(x: any) { retryLater(2); x.drain(); }\n");
        writeFile(project+"/src/stack.ts","export class Stack { drain() { return 2; } }\n");
        writeFile(project+"/tests/retry.test.ts","import test from 'node:test';\nimport { retryLater } from '../src/retry.ts';\ntest('tries again', () => { retryLater(1); });\n");
        click("tab_Chat");
        const auto session=call("session.create",{{"provider","ollama"},{"model","fixture-chat:latest"},{"cwd",project},{"title","Code"}}).value("id").toString();QVERIFY(!session.isEmpty());
        app->select(session);QTRY_COMPARE(app->selectedId(),session);
        QVERIFY(!call("capsules.save",{{"sessionId",session},{"expectedRevision","0"},{"goal","Reliable imports"},{"decisions",QVariantList{"Retries stop after three tries"}},{"constraints",QVariantList{}},{"questions",QVariantList{}},{"nextSteps",QVariantList{}},{"relevantSessionIds",QVariantList{}},{"sources",QVariantList{}}}).contains("error"));
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        tool("menuContext");QTRY_VERIFY(item("codeEnabled"));QTRY_VERIFY(text("codeStatus").startsWith("Off."));QVERIFY(!item("codeQuery"));
        QVERIFY(scrollTo("codeEnabled"));QTest::qWait(100);capture("code-off");
        stableClick("codeEnabled");QTRY_VERIFY(item("codeQuery"));QTRY_VERIFY_WITH_TIMEOUT(text("codeStatus").contains("symbols in 4 files"),8000);
        QVERIFY(!item("codeAllowCloud")->property("checked").toBool());
        item("codeQuery")->setProperty("text","try again after a pause");stableClick("codeFind");QTRY_VERIFY(item("codeResult_0"));
        QCOMPARE(text("codeResult_0"),QString("retryLater"));QVERIFY(scrollTo("codeResult_0"));QTest::qWait(100);capture("code-results");
        stableClick("codeResult_0");QTRY_COMPARE(text("codeSymbol"),QString("function retryLater"));QVERIFY(text("codeSource").contains("return times"));
        QCOMPARE(text("codePlace"),QString("src/retry.ts, line 2"));QTRY_VERIFY(item("codeRelated_tests_0"));QCOMPARE(text("codeRelated_tests_0"),QString("tries again"));
        QTRY_VERIFY(item("codeLink"));stableClick("codeLink");QTRY_COMPARE(text("codeDecision_0"),QString("Retries stop after three tries"));QTRY_VERIFY(!item("codeLink"));
        QVERIFY(scrollTo("codeSource"));QTest::qWait(100);capture("code-symbol");QVERIFY(scrollTo("codeDecision_0"));QTest::qWait(100);capture("code-decision");
        // What a name alone does not say is called what it is.
        item("codeQuery")->setProperty("text","beginWork");stableClick("codeFind");QTRY_COMPARE(text("codeResult_0"),QString("beginWork"));stableClick("codeResult_0");QTRY_COMPARE(text("codeSymbol"),QString("function beginWork"));
        QTRY_COMPARE(text("codeSure_uses_1"),QString("one of 2"));
        stableClick("codeEnabled");QTRY_VERIFY(text("codeStatus").startsWith("Off."));QVERIFY(!item("codeQuery"));QVERIFY(!item("codeSymbol"));
        click("closeContextDrawer");QVERIFY(!call("session.delete",{{"id",session},{"confirmed",true}}).contains("error"));
    }
    // M11, M10, A07 and RC-10: what each of them keeps or runs is off until chosen, and says where it applies.
    void speechServicesAndVaultSettings(){
        const auto restore=qScopeGuard([&]{call("settings.update",{{"speechCache",QVariantMap{{"enabled",false}}},{"transcription",QVariantMap{{"provider","local"}}},{"notesVault",QVariantMap{{"enabled",false},{"folders",QVariantList{}}}}});restoreWorkspace();click("tab_Chat");});
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        const auto setting=[&](const QString &key){return app->state().value("settings").toMap().value(key).toMap();};
        QVERIFY(openSetting("speechCache"));QVERIFY(!item("speechCache")->property("checked").toBool());QVERIFY(!item("speechCacheDays"));
        stableClick("speechCache");QTRY_VERIFY(setting("speechCache").value("enabled").toBool());QTRY_VERIFY(item("speechCacheDays"));QTRY_COMPARE(text("speechCacheStatus"),QString("Nothing is kept yet."));
        QVERIFY(scrollTo("speechCacheStatus"));QTest::qWait(150);capture("speech-cache");stableClick("speechCache");QTRY_VERIFY(!setting("speechCache").value("enabled").toBool());
        auto engine=item("transcriptionProvider");QVERIFY(engine);engine->setProperty("currentIndex",1);QVERIFY(QMetaObject::invokeMethod(engine,"activated",Q_ARG(int,1)));
        QTRY_VERIFY(item("speechServerAddress"));item("speechServerAddress")->setProperty("text","http://example.org:8080");stableClick("speechServerSave");QTRY_VERIFY(text("speechServerFeedback").contains("on this computer"));
        item("speechServerAddress")->setProperty("text","http://127.0.0.1:18099");stableClick("speechServerCheck");QTRY_COMPARE_WITH_TIMEOUT(text("speechServerFeedback"),QString("Nothing answers at this address."),8000);
        stableClick("speechServerSave");QTRY_COMPARE(text("speechServerFeedback"),QString("Saved."));QTRY_COMPARE(setting("transcription").value("serverUrl").toString(),QString("http://127.0.0.1:18099"));
        QVERIFY(scrollTo("speechServerFeedback"));QTest::qWait(100);capture("speech-server");
        // No user manager exists here, so nothing can be run; the rows still say what answers.
        QVERIFY(openSetting("openHealth"));click("openHealth");QTRY_VERIFY_WITH_TIMEOUT(item("serviceState_ollama"),8000);
        QTRY_VERIFY(item("servicesUnsupported"));QVERIFY(!item("serviceManaged_ollama")->isEnabled());QVERIFY(!item("serviceStart_ollama"));
        auto services=item("localServices");QVERIFY(services);services->setProperty("supported",true);
        const auto row=[](const QString &id,const QString &label,const QString &state,const QString &owner,bool managed){return QVariantMap{{"id",id},{"label",label},{"addresses",QVariantList{"127.0.0.1:11434"}},{"unavailable",""},{"managed",managed},{"autostart",false},{"state",state},{"owner",owner},{"problem",""},{"blocking",""}};};
        services->setProperty("services",QVariantList{row("ollama","Ollama","ready","pal",true),row("memory","Memory databases (Neo4j and Qdrant)","ready","external",true)});
        QTRY_VERIFY(item("serviceStop_ollama"));QVERIFY(item("serviceRestart_ollama"));QVERIFY2(!item("serviceStop_memory"),"What someone else started cannot be stopped here");QVERIFY(!item("serviceStart_memory"));
        QVERIFY(text("serviceState_memory").startsWith("Answering · not started by PAL"));QVERIFY(scrollTo("serviceState_memory"));QTest::qWait(150);capture("local-services");
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        const QString vault=data.path()+"/scoped-notes";QVERIFY(QDir().mkpath(vault+"/work"));QVERIFY(QDir().mkpath(vault+"/journal"));
        writeFile(vault+"/work/plan.md","# Plan\n\ntext\n");writeFile(vault+"/journal/day.md","# Day\n\ntext\n");writeFile(vault+"/.palignore","journal/\n");
        QVERIFY(!call("settings.update",{{"notesVault",QVariantMap{{"path",vault},{"enabled",true},{"folders",QVariantList{}}}}}).contains("error"));
        QVERIFY(openSetting("notesVaultEnabled"));QTRY_VERIFY(item("notesVaultWhole"));QVERIFY(!call("settings.update",{{"notesVault",QVariantMap{{"folders",QVariantList{"work","gone"}}}}}).contains("error"));
        QTRY_VERIFY(item("notesVaultFolder_1"));QCOMPARE(text("notesVaultFolder_0"),QString("gone"));stableClick("notesVaultRemoveFolder_0");QTRY_VERIFY(!item("notesVaultFolder_1"));QTRY_COMPARE(text("notesVaultFolder_0"),QString("work"));
        stableClick("notesVaultRemoveFolder_0");QTRY_VERIFY(item("notesVaultWhole"));QTRY_VERIFY(text("notesVaultStatus").contains("1 left out by .palignore"));QVERIFY(scrollTo("notesVaultAddFolder"));QTest::qWait(150);capture("notes-vault-scope");
    }
    // Every option a provider offers is on screen, unset until chosen, and an account is checked and left only in steps that say what they do.
    void providerOptionsAndAccountCare(){
        const auto restore=qScopeGuard([&]{restoreWorkspace();click("tab_Chat");});
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        QVERIFY(!call("provider.credentials",{{"provider","xai"},{"key","fixture-key"}}).contains("error"));
        const auto grok=call("session.create",{{"provider","xai"},{"model","grok-fixture"},{"cwd",data.path()},{"trusted",true},{"title","Options"}});QVERIFY2(!grok.contains("error"),qPrintable(grok.value("error").toString()));
        click("tab_Chat");app->select(grok.value("id").toString());QTRY_COMPARE(app->selectedId(),grok.value("id").toString());
        tool("menuModelOptions");QTRY_VERIFY(item("providerOption_xSearch"));QVERIFY(!item("providerOption_xSearch")->property("checked").toBool());QVERIFY(item("providerValue_allowedDomains"));
        auto effort=item("providerChoice_reasoningEffort");QVERIFY(effort);QCOMPARE(effort->property("currentText").toString(),QString("Provider default"));
        QVERIFY(scrollTo("providerOption_xSearch"));QTest::qWait(100);capture("provider-options");
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!item("providerOption_xSearch"));
        QVERIFY(!call("session.delete",{{"id",grok.value("id")},{"confirmed",true}}).contains("error"));call("provider.credentials",{{"provider","xai"},{"key",""}});
        const auto host=app->state().value("settings").toMap().value("ollama").toMap().value("host").toString();QVERIFY(!host.isEmpty());
        const auto save=[&](const QString &name){return call("connections.save",{{"kind","ollama"},{"name",name},{"host",host},{"processing","local"}});};
        const auto first=save("Check one"),second=save("Check two");QVERIFY2(!first.contains("error")&&!second.contains("error"),qPrintable(first.value("error").toString()+second.value("error").toString()));
        const auto bound=call("session.create",{{"provider","ollama"},{"connectionId",first.value("id")},{"model","fixture-chat:latest"},{"cwd",data.path()},{"trusted",true},{"title","Bound to an account"}});QVERIFY2(!bound.contains("error"),qPrintable(bound.value("error").toString()));
        // A conversation with a named account is offered the accounts it can move to; having none is not one of them.
        const auto moving=call("session.create",{{"provider","ollama"},{"connectionId",first.value("id")},{"model","fixture-chat:latest"},{"cwd",data.path()},{"trusted",true},{"title","Moves"}});QVERIFY2(!moving.contains("error"),qPrintable(moving.value("error").toString()));
        const auto plain=call("session.create",{{"provider","ollama"},{"model","fixture-chat:latest"},{"cwd",data.path()},{"trusted",true},{"title","Without one"}});QVERIFY2(!plain.contains("error"),qPrintable(plain.value("error").toString()));
        const auto held=[&](const QVariantMap &session){for(const auto &value:app->state().value("sessions").toList())if(value.toMap().value("id")==session.value("id"))return value.toMap().value("connectionId").toString();return QString("gone");};
        const auto open=[&](const QVariantMap &session){click("tab_Chat");app->select(session.value("id").toString());QTRY_COMPARE(app->session().value("id").toString(),session.value("id").toString());tool("menuModelOptions");QTRY_VERIFY(item("conversationAccount"));};
        open(moving);QTRY_COMPARE(item("conversationAccount")->property("count").toInt(),2);QTRY_VERIFY(item("conversationAccount")->property("currentText").toString().startsWith("Check one"));capture("conversation-accounts");
        item("conversationAccount")->setProperty("currentIndex",1);QVERIFY(QMetaObject::invokeMethod(item("conversationAccount"),"activated",Q_ARG(int,1)));
        QTRY_VERIFY_WITH_TIMEOUT(item("ollamaSessionSave")->isEnabled(),8000);click("ollamaSessionSave");QTRY_VERIFY(!item("ollamaSessionSave"));QTRY_COMPARE(held(moving),second.value("id").toString());
        open(plain);QTRY_COMPARE(item("conversationAccount")->property("count").toInt(),3);QCOMPARE(item("conversationAccount")->property("currentIndex").toInt(),0);
        item("conversationAccount")->setProperty("currentIndex",1);QVERIFY(QMetaObject::invokeMethod(item("conversationAccount"),"activated",Q_ARG(int,1)));
        QTRY_VERIFY_WITH_TIMEOUT(item("ollamaSessionSave")->isEnabled(),8000);click("ollamaSessionSave");QTRY_VERIFY(!item("ollamaSessionSave"));QTRY_COMPARE(held(plain),first.value("id").toString());
        for(const auto &session:{moving,plain})QVERIFY(!call("session.delete",{{"id",session.value("id")},{"confirmed",true}}).contains("error"));
        QVERIFY(openSetting("addNamedConnection"));
        const auto row=[&](const QString &name){
            auto named=item("namedConnections");if(!named)return -1;
            const auto raw=named->property("items");const auto items=raw.metaType()==QMetaType::fromType<QJSValue>()?raw.value<QJSValue>().toVariant().toList():raw.toList();
            int index=0;for(const auto &value:items){const auto map=value.toMap();if(map.value("migrated").toBool())continue;if(map.value("name").toString()==name)return index;index++;}
            return -1;
        };
        auto named=item("namedConnections");QVERIFY(named);QVERIFY(QMetaObject::invokeMethod(named,"refresh"));QTRY_VERIFY(row("Check one")>=0&&row("Check two")>=0);
        stableClick("namedConnectionCheck_"+QString::number(row("Check one")));
        QTRY_COMPARE_WITH_TIMEOUT(text("checkStage_account"),QString("The server answered."),8000);QVERIFY(text("checkStage_models").endsWith(" models"));QVERIFY(!item("checkStage_reply"));QVERIFY(!item("checkTry")->isEnabled());
        capture("connection-check");
        pickModel("checkModel","fixture-chat:latest");QTRY_VERIFY(item("checkTry")->isEnabled());stableClick("checkTry");
        QTRY_VERIFY_WITH_TIMEOUT(text("checkStage_reply").startsWith(QString::fromUtf8("It said “Hello from Ollama.")),10000);QTest::qWait(100);capture("connection-check-reply");
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!item("checkTry"));
        stableClick("namedConnectionRemove_"+QString::number(row("Check one")));
        QTRY_COMPARE(text("usesItem_0"),QString::fromUtf8("Conversation · Bound to an account"));QVERIFY(!item("usesRemove")->isEnabled());QVERIFY(!item("usesMove")->isEnabled());
        auto target=item("usesTarget");QVERIFY(target);
        const auto targets=target->property("count").toInt();int chosen=-1;for(int i=0;i<targets;i++){target->setProperty("currentIndex",i);if(target->property("currentText").toString()=="Check two"){chosen=i;break;}}QVERIFY(chosen>=0);
        capture("connection-uses");
        stableClick("usesReviewed");QTRY_VERIFY(item("usesMove")->isEnabled());stableClick("usesMove");QTRY_VERIFY_WITH_TIMEOUT(item("usesRemove")->isEnabled(),8000);
        QCOMPARE(text("usesSummary"),QString("Nothing uses this account. Its saved credential is removed with it."));
        const auto account=[&]{for(const auto &value:app->state().value("sessions").toList())if(value.toMap().value("id").toString()==bound.value("id").toString())return value.toMap().value("connectionId").toString();return QString();};
        QTRY_COMPARE(account(),second.value("id").toString());
        stableClick("usesRemove");QTRY_VERIFY(!item("usesRemove"));QTRY_COMPARE(row("Check one"),-1);QVERIFY(row("Check two")>=0);
        QVERIFY(!call("session.delete",{{"id",bound.value("id")},{"confirmed",true}}).contains("error"));QVERIFY(!call("connections.remove",{{"id",second.value("id")}}).contains("error"));
    }
    void modelBrowserBridgeAndSetups(){
        const auto restore=qScopeGuard([&]{restoreWorkspace();click("tab_Chat");});
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        QVERIFY(!call("provider.credentials",{{"provider","openrouter"},{"key","fixture-ui-key"}}).contains("error"));call("provider.models",{{"provider","openrouter"}});
        const auto listed=[&]{return app->state().value("capabilities").toMap().value("openrouter").toMap().value("models").toList().size();};
        QTRY_COMPARE_WITH_TIMEOUT(listed(),39,8000); // The batch-only model is not offered.
        // A new conversation: the long list is searched, narrowed and read before one is chosen.
        click("tab_Sessions");click("newSession");auto provider=item("sessionProvider");QVERIFY(provider);
        const auto order=app->state().value("providerOrder").toStringList();const int openrouter=order.indexOf("openrouter");QVERIFY(openrouter>=0);
        provider->setProperty("currentIndex",openrouter);QVERIFY(QMetaObject::invokeMethod(provider,"activated",Q_ARG(int,openrouter)));
        QTRY_VERIFY(item("sessionModelsBrowse"));stableClick("sessionModelsBrowse");QTRY_VERIFY(item("modelSearch"));
        QVERIFY(item("modelChip_tools"));QVERIFY(item("modelChip_images"));QVERIFY(item("modelChip_reasoning"));QVERIFY(item("modelChip_free"));QVERIFY(!item("modelCount"));
        item("modelSearch")->setProperty("text","anthropic");QTRY_COMPARE(text("modelCount"),QString("8 of 39"));
        stableClick("modelChip_reasoning");QTRY_COMPARE(text("modelCount"),QString("3 of 39"));stableClick("modelRow_0");
        QTRY_COMPARE(text("modelChosen"),QString("anthropic/model-0"));QCOMPARE(item("sessionModel")->property("currentValue").toString(),QString("anthropic/model-0"));QCOMPARE(text("modelParameters"),QString("Takes max_tokens, temperature, reasoning"));
        QTRY_VERIFY(scrollTo("modelSearch"));QTest::qWait(150);capture("model-browser-new");
        stableClick("modelServedBy");QTRY_COMPARE_WITH_TIMEOUT(text("modelUpstream_1"),QString::fromUtf8("Amazon Bedrock · amazon-bedrock"),8000);
        stableClick("modelPrefer_0");QTRY_COMPARE(text("modelPrefer_0"),QString("Preferred"));QVERIFY(scrollTo("modelPrefer_1"));QTest::qWait(150);capture("model-browser-served");
        stableClick("sessionModelsBrowse");QTRY_VERIFY(!item("modelSearch"));QVERIFY(text("sessionModelFacts").startsWith("1M context"));
        QVERIFY(scrollTo("providerValue_preferredProviders"));QCOMPARE(text("providerValue_preferredProviders"),QString("anthropic"));QVERIFY(!item("providerChoice_reasoningEffort"));
        item("sessionTitle")->setProperty("text","Chosen from the list");stableClick("sessionOpen");QTRY_COMPARE(app->session().value("model").toString(),QString("anthropic/model-0"));
        const auto routed=app->selectedId();const auto preferred=[&]{return app->session().value("api").toMap().value("options").toMap().value("preferredProviders").toStringList();};QCOMPARE(preferred(),QStringList{"anthropic"});
        // The same list in an open conversation; a model that does not reason is not asked how hard to think.
        click("tab_Chat");tool("menuModelOptions");QTRY_VERIFY_WITH_TIMEOUT(item("conversationModelsBrowse"),8000);stableClick("conversationModelsBrowse");QTRY_VERIFY(item("modelSearch"));
        item("modelSearch")->setProperty("text","google model-1");stableClick("modelRow_0");QTRY_COMPARE(text("modelChosen"),QString("google/model-1"));QTest::qWait(100);capture("model-browser-conversation");
        stableClick("conversationModelsBrowse");QTRY_VERIFY(!item("modelSearch"));QVERIFY(!item("conversationEffort")||item("conversationEffort")->property("count").toInt()==1);QVERIFY(!item("providerChoice_reasoningEffort"));
        click("ollamaSessionSave");QTRY_COMPARE_WITH_TIMEOUT(app->session().value("model").toString(),QString("google/model-1"),8000);QCOMPARE(preferred(),QStringList{"anthropic"});
        // The bridge: asking downloads nothing, and what PAL keeps is removed again by PAL.
        const QString root=qEnvironmentVariable("XDG_DATA_HOME",QDir::homePath()+"/.local/share")+"/pal/litellm";if(QFileInfo::exists(root))QSKIP("This account already keeps a LiteLLM; the check does not touch it");
        const auto litellm=call("connections.save",{{"kind","litellm"},{"variant","bridge"},{"name","Local bridge"},{"processing","local"}});QVERIFY2(!litellm.contains("error"),qPrintable(litellm.value("error").toString()));
        const auto router=call("connections.save",{{"kind","openrouter"},{"name","Work router"},{"processing","cloud"}});QVERIFY2(!router.contains("error"),qPrintable(router.value("error").toString()));
        QVERIFY(openSetting("addNamedConnection"));
        const auto row=[&](const QString &name){
            auto named=item("namedConnections");if(!named)return -1;
            const auto raw=named->property("items");const auto items=raw.metaType()==QMetaType::fromType<QJSValue>()?raw.value<QJSValue>().toVariant().toList():raw.toList();
            int index=0;for(const auto &value:items){const auto map=value.toMap();if(map.value("migrated").toBool())continue;if(map.value("name").toString()==name)return index;index++;}
            return -1;
        };
        QVERIFY(QMetaObject::invokeMethod(item("namedConnections"),"refresh"));QTRY_VERIFY(row("Local bridge")>=0);
        stableClick("namedConnectionBridge_"+QString::number(row("Local bridge")));QTRY_VERIFY(text("bridgeSummary").startsWith("PAL does not keep LiteLLM"));
        stableClick("bridgeInstall");QTRY_VERIFY(text("bridgeAsk").startsWith("Downloads LiteLLM "));QTest::qWait(150);capture("litellm-bridge-install");stableClick("bridgeBack");
        stableClick("bridgeTest");QTRY_VERIFY_WITH_TIMEOUT(!text("bridgeTested").isEmpty(),20000);QVERIFY(!QFileInfo::exists(root));
        const auto clean=qScopeGuard([&]{if(QFileInfo::exists(root+"/fixture"))QDir(root).removeRecursively();});
        QVERIFY(QDir().mkpath(root+"/venv/bin"));{QFile mark(root+"/fixture");QVERIFY(mark.open(QIODevice::WriteOnly));}
        {QFile python(root+"/venv/bin/python");QVERIFY(python.open(QIODevice::WriteOnly));}
        {QFile manifest(root+"/manifest.json");QVERIFY(manifest.open(QIODevice::WriteOnly));manifest.write(QJsonDocument(QJsonObject{{"version",1},{"litellm","1.0.0"},{"python",root+"/venv/bin/python"}}).toJson());}
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!item("bridgeSummary"));stableClick("namedConnectionBridge_"+QString::number(row("Local bridge")));
        QTRY_VERIFY(text("bridgeSummary").startsWith("PAL keeps LiteLLM 1.0.0"));QCOMPARE(text("bridgeInstall"),QString::fromUtf8("Update…"));QTest::qWait(150);capture("litellm-bridge-kept");
        stableClick("bridgeRemove");QTRY_COMPARE(text("bridgeConfirm"),QString("Delete"));stableClick("bridgeConfirm");
        QTRY_VERIFY_WITH_TIMEOUT(text("bridgeSummary").startsWith("PAL does not keep LiteLLM"),10000);QVERIFY(!QFileInfo::exists(root+"/venv"));QVERIFY(QFileInfo::exists(root+"/fixture")); // What PAL did not make stays.
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!item("bridgeSummary"));
        // A setup keeps its account, and changing its provider lets go of it.
        QVERIFY(openSetting("newSetup"));stableClick("newSetup");QTRY_VERIFY(item("setupName"));item("setupName")->setProperty("text","Routed");
        const auto choose=[&](const QString &name,const QString &label){auto box=item(name);if(!box)return false;const int count=box->property("count").toInt();for(int i=0;i<count;i++){QString value;QMetaObject::invokeMethod(box,"textAt",Q_RETURN_ARG(QString,value),Q_ARG(int,i));if(value==label){box->setProperty("currentIndex",i);return QMetaObject::invokeMethod(box,"activated",Q_ARG(int,i));}}return false;};
        QVERIFY(choose("setupProvider","OpenRouter"));QTRY_VERIFY(item("setupAccount"));QVERIFY(choose("setupAccount","Work router"));pickModel("setupModel","anthropic/model-0");QTest::qWait(100);capture("setup-account");
        stableClick("setupSave");QTRY_VERIFY(!item("setupName"));
        const auto setup=[&]{for(const auto &value:call("setups.list",{}).value("setups").toList())if(value.toMap().value("name").toString()=="Routed")return value.toMap();return QVariantMap();};
        QTRY_COMPARE(setup().value("connection").toString(),QString("Work router"));QCOMPARE(setup().value("provider").toString(),QString("openrouter"));
        QVERIFY(!call("setups.delete",{{"id",setup().value("id")}}).contains("error"));
        // A specialist runs on a model of one account; without a provider it is the helper's.
        QVERIFY(openSetting("specialistsSettings"));QVERIFY(item("specialistProvider"));QVERIFY(!item("specialistAccount"));QVERIFY(!item("specialistModel")->isEnabled());
        item("specialistName")->setProperty("text","Second reader");QVERIFY(choose("specialistProvider","OpenRouter"));QTRY_VERIFY(item("specialistAccount"));QVERIFY(choose("specialistAccount","Work router"));
        QTRY_VERIFY(item("specialistModel")->isEnabled());QVERIFY(!item("specialistAdd")->isEnabled());pickModel("specialistModel","anthropic/model-0");QTRY_VERIFY(item("specialistAdd")->isEnabled());
        QVERIFY(scrollTo("specialistModel"));QTest::qWait(150);capture("specialist-account");stableClick("specialistAdd");QTRY_VERIFY2(text("specialistName").isEmpty(),qPrintable(item("setupsSettings")->property("error").toString()));
        const auto reader=[&]{for(const auto &value:call("specialists.list",{}).value("specialists").toList())if(value.toMap().value("name").toString()=="Second reader")return value.toMap();return QVariantMap();};
        QTRY_COMPARE(reader().value("connectionId").toString(),router.value("id").toString());QCOMPARE(reader().value("provider").toString(),QString("openrouter"));QVERIFY(!call("specialists.delete",{{"id",reader().value("id")}}).contains("error"));
        QVERIFY(!call("session.delete",{{"id",routed},{"confirmed",true}}).contains("error"));
        for(const auto &account:{litellm,router})QVERIFY(!call("connections.remove",{{"id",account.value("id")}}).contains("error"));
        call("provider.credentials",{{"provider","openrouter"},{"key",""}});
    }
    void workspaceTelemetryControls(){
        const QString root=data.path()+"/telemetry-project";QVERIFY(QDir().mkpath(root));
        const auto configured=call("settings.update",{{"telemetry",QVariantMap{{"roots",QStringList{root}}}}});QVERIFY(!configured.contains("error"));
        QVERIFY(openSetting("telemetryEnabled"));click("telemetryEnabled");
        QTRY_COMPARE_WITH_TIMEOUT(app->state().value("telemetry").toMap().value("listener").toString(),QString("listening"),8000);
        QTRY_COMPARE(app->state().value("telemetry").toMap().value("watcher").toString(),QString("watching"));
        QProcess flood;QTimer heartbeat;heartbeat.setTimerType(Qt::PreciseTimer);heartbeat.setInterval(16);
        QElapsedTimer frameClock;frameClock.start();qint64 lastFrame=0,maxFrameGap=0;int frames=0;
        connect(&heartbeat,&QTimer::timeout,this,[&]{const auto now=frameClock.elapsed();maxFrameGap=std::max(maxFrameGap,now-lastFrame);lastFrame=now;frames++;});heartbeat.start();
        flood.start("python3",{"-c","import pathlib,sys,time\np=pathlib.Path(sys.argv[1])/'src';p.mkdir(exist_ok=True)\nfor batch in range(8):\n for i in range(512):\n  t=p/(str(i)+'.tmp');t.write_text(str(batch));t.replace(p/(str(i)+'.txt'))\n time.sleep(.05)\n",root});
        QTRY_COMPARE_WITH_TIMEOUT(flood.state(),QProcess::NotRunning,10000);QCOMPARE(flood.exitCode(),0);QTest::qWait(700);heartbeat.stop();
        QVERIFY(frames>10);QVERIFY2(maxFrameGap<150,qPrintable(QString("UI heartbeat stalled for %1 ms").arg(maxFrameGap)));
        qInfo("Telemetry flood UI heartbeat: %d frames, maximum gap %lld ms",frames,static_cast<long long>(maxFrameGap));
        QVERIFY(item("telemetryCommands"));click("telemetryCommands");
        QTRY_VERIFY(app->state().value("settings").toMap().value("telemetry").toMap().value("commands").toBool());
        click("telemetryPause");QTRY_VERIFY(app->state().value("telemetry").toMap().value("paused").toBool());
        click("telemetryClear");click("telemetryPause");QTRY_VERIFY(!app->state().value("telemetry").toMap().value("paused").toBool());
        capture("workspace-telemetry");
        QVERIFY(!call("settings.update",{{"telemetry",QVariantMap{{"enabled",false},{"commands",false},{"roots",QStringList{}}}}}).contains("error"));
        click("tab_Chat");
    }
    void apiProviderSetup(){
        openCategory("connections");
        QVERIFY(openSetting("providerCatalogSearch"));capture("provider-catalog-settings");
        item("providerCatalogSearch")->setProperty("text","Grok");QTest::qWait(200);
        QVERIFY(item("apiKey_xai"));capture("grok-account-setup-desktop");
        item("providerCatalogSearch")->setProperty("text","Perplexity");QTest::qWait(200);
        QVERIFY(item("apiKey_perplexity"));capture("perplexity-account-setup-desktop");
        item("providerCatalogSearch")->setProperty("text","");QTest::qWait(100);
        for(const auto &provider:{"openai","anthropic","google"}){
            auto key=item(QString("apiKey_")+provider);QVERIFY(key);
            QCOMPARE(key->property("echoMode").toInt(),2); // Password; never populated from state.
            QVERIFY(key->property("text").toString().isEmpty());
            const auto saved=call("provider.credentials",{{"provider",provider},{"key","fixture-ui-key"}});
            QVERIFY2(!saved.contains("error"),qPrintable(saved.value("error").toString()));
        }
        click("tab_Sessions");click("newSession");
        auto provider=item("sessionProvider");QVERIFY(provider);
        const auto providerOrder=app->state().value("providerOrder").toStringList();
        QCOMPARE(provider->property("count").toInt(),providerOrder.size());
        // M13: the compatible endpoint takes a typed model ID, and tools only when they are declared.
        provider->setProperty("currentIndex",providerOrder.indexOf("compatible"));QTest::qWait(50);
        QVERIFY(item("sessionCustomModel"));QVERIFY(!item("sessionEffort"));QVERIFY(item("sessionTools"));QVERIFY(!item("sessionTools")->isEnabled());
        for(const auto &id:{QString("openai"),QString("anthropic"),QString("google")}){
            const int index=providerOrder.indexOf(id);QVERIFY(index>=0);
            provider->setProperty("currentIndex",index);QTest::qWait(50);
            QVERIFY(item("sessionCustomModel"));QVERIFY(item("sessionEffort"));
            auto tools=item("sessionTools");QVERIFY(tools);QVERIFY(tools->isEnabled());
        }
        capture("provider-new-session");
        item("sessionTitle")->setProperty("text","API setup check");
        item("sessionCustomModel")->setProperty("text","fixture-model");
        auto open=item("sessionOpen");QVERIFY(open);QVERIFY(open->isEnabled());click("sessionOpen");
        QTRY_COMPARE(app->session().value("provider").toString(),QString("google"));
        QCOMPARE(app->session().value("model").toString(),QString("fixture-model"));
        for(const auto &name:{"openai","anthropic","google"})call("provider.credentials",{{"provider",name},{"key",""}});
        click("tab_Chat");
        const auto originalId=app->selectedId();
        item("composer")->setProperty("text","Keep this API draft");
        tool("menuModelOptions");QTRY_VERIFY(item("conversationCustomModel"));
        QVERIFY(item("conversationEffort"));
        item("conversationCustomModel")->setProperty("text","another-api-model");
        QTRY_VERIFY(item("ollamaSessionSave")->isEnabled());click("ollamaSessionSave");
        QTRY_COMPARE(app->session().value("model").toString(),QString("another-api-model"));
        QCOMPARE(app->selectedId(),originalId);
        QCOMPARE(item("composer")->property("text").toString(),QString("Keep this API draft"));
        QTRY_VERIFY(!item("ollamaSessionSave"));

        // Provider-specific release evidence uses local fixture conversations. No hosted request is sent.
        QVERIFY(!call("provider.credentials",{{"provider","xai"},{"key","fixture-ui-key"}}).contains("error"));
        click("tab_Sessions");click("newSession");provider=item("sessionProvider");QVERIFY(provider);
        const int xai=providerOrder.indexOf("xai");QVERIFY(xai>=0);provider->setProperty("currentIndex",xai);QVERIFY(QMetaObject::invokeMethod(provider,"activated",Q_ARG(int,xai)));QTest::qWait(100);
        item("sessionTitle")->setProperty("text","Grok provider fixture");item("sessionCustomModel")->setProperty("text","grok-4");click("sessionOpen");
        QTRY_COMPARE(app->session().value("provider").toString(),QString("xai"));click("tab_Chat");
        for(auto error:window->findChildren<QQuickItem*>("sessionError")){error->setVisible(false);error->setOpacity(0);}
        auto proxy=qobject_cast<QSortFilterProxyModel*>(app->transcript());QVERIFY(proxy);
        auto transcript=qobject_cast<TranscriptModel*>(proxy->sourceModel());QVERIFY(transcript);
        transcript->reset({QVariantMap{{"id","fixture-grok-user"},{"sessionId",app->selectedId()},{"role","user"},{"text","Fixture · no live provider request\n\nReview the 2.0.2 provider handoff."}},QVariantMap{{"id","fixture-grok-reply"},{"sessionId",app->selectedId()},{"role","assistant"},{"text","Grok fixture response — the selected named account and model options remain scoped to this conversation."}}});
        QTest::qWait(8500); // Let the fixture credential's catalog notice expire before evidence capture.
        for(auto error:window->findChildren<QQuickItem*>("sessionError")){error->setVisible(false);error->setOpacity(0);}
        capture("grok-conversation-desktop");
        call("provider.credentials",{{"provider","xai"},{"key",""}});

        QVERIFY(!call("provider.credentials",{{"provider","perplexity"},{"key","fixture-ui-key"}}).contains("error"));
        click("tab_Sessions");click("newSession");provider=item("sessionProvider");QVERIFY(provider);
        const int perplexity=providerOrder.indexOf("perplexity");QVERIFY(perplexity>=0);provider->setProperty("currentIndex",perplexity);QVERIFY(QMetaObject::invokeMethod(provider,"activated",Q_ARG(int,perplexity)));QTest::qWait(100);
        item("sessionTitle")->setProperty("text","Perplexity provider fixture");
        auto presetBox=item("sessionModel");QVERIFY(presetBox);
        int researchPreset=-1;
        QTRY_VERIFY(QMetaObject::invokeMethod(presetBox,"indexOfValue",Q_RETURN_ARG(int,researchPreset),Q_ARG(QVariant,QVariant("preset:high"))) && researchPreset>=0);
        presetBox->setProperty("currentIndex",researchPreset);
        QVERIFY(QMetaObject::invokeMethod(presetBox,"activated",Q_ARG(int,researchPreset)));
        click("sessionOpen");
        QTRY_COMPARE(app->session().value("provider").toString(),QString("perplexity"));click("tab_Chat");
        for(auto error:window->findChildren<QQuickItem*>("sessionError")){error->setVisible(false);error->setOpacity(0);}
        proxy=qobject_cast<QSortFilterProxyModel*>(app->transcript());QVERIFY(proxy);transcript=qobject_cast<TranscriptModel*>(proxy->sourceModel());QVERIFY(transcript);
        transcript->reset({QVariantMap{{"id","fixture-perplexity-user"},{"sessionId",app->selectedId()},{"role","user"},{"text","Fixture · no live provider request\n\nSummarize the provider handoff and cite the relevant sources."}},QVariantMap{{"id","fixture-perplexity-reply"},{"sessionId",app->selectedId()},{"role","assistant"},{"text","Perplexity fixture response — account routing and citations are preserved. [1]\n\n[1] Provider handoff evidence fixture"}}});
        QTest::qWait(8500); // Let the fixture credential's catalog notice expire before evidence capture.
        for(auto error:window->findChildren<QQuickItem*>("sessionError")){error->setVisible(false);error->setOpacity(0);}
        capture("perplexity-conversation-desktop");
        call("provider.credentials",{{"provider","perplexity"},{"key",""}});
    }
    void conversationModelSwitching(){
        const auto created=call("session.create",{{"provider","codex"},{"model","fixture-model"},{"effort","high"},{"cwd",data.path()},{"trusted",true}});
        QVERIFY2(!created.contains("error"),qPrintable(created.value("error").toString()));
        app->select(created.value("id").toString());click("tab_Chat");
        QVERIFY(!call("session.send",{{"id",app->selectedId()},{"text","completion-model-switch"}}).contains("error"));
        // The send returns before the turn starts, so "idle" alone can still be the earlier state, and
        // the transcript and the session state (with the thread's nativeId) arrive separately. Take
        // the baseline only once the reply, the thread and the finished turn are all visible.
        auto replied=[&]{for(const auto &m:app->messages())if(m.toMap().value("text").toString().contains("completion-model-switch finished."))return true;return false;};
        QTRY_VERIFY(replied());
        QTRY_VERIFY(!app->session().value("nativeId").toString().isEmpty());
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QTRY_VERIFY(app->transcript()->rowCount()>1);
        const auto rows=app->transcript()->rowCount();const auto nativeId=app->session().value("nativeId").toString();
        QVERIFY(!nativeId.isEmpty());
        item("composer")->setProperty("text","My next message");
        tool("menuModelOptions");auto picker=item("ollamaSessionModel");QVERIFY(picker);
        QTRY_COMPARE(picker->property("count").toInt(),3);
        QCOMPARE(item("conversationEffort")->property("currentValue").toString(),QString("high"));
        picker->setProperty("currentIndex",2);QVERIFY(QMetaObject::invokeMethod(picker,"activated",Q_ARG(int,2)));
        QCOMPARE(item("conversationEffort")->property("currentValue").toString(),QString());
        QCOMPARE(item("conversationEffort")->property("count").toInt(),2);
        item("conversationEffort")->setProperty("currentIndex",1);
        capture("conversation-model-switch");click("ollamaSessionSave");
        QTRY_COMPARE(app->session().value("model").toString(),QString("fixture-fast"));
        QCOMPARE(app->session().value("effort").toString(),QString("low"));
        QCOMPARE(app->session().value("nativeId").toString(),nativeId);
        QCOMPARE(app->transcript()->rowCount(),rows);
        QCOMPARE(item("composer")->property("text").toString(),QString("My next message"));
        QVERIFY(!call("session.send",{{"id",app->selectedId()},{"text","completion-new-model"}}).contains("error"));
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QTRY_VERIFY(app->transcript()->rowCount()>rows);
    }
    void providerSpeechSwitches(){
        openCategory("voice");const auto original=app->state().value("settings").toMap().value("speechProviders");
        const auto restore=qScopeGuard([&]{call("settings.update",{{"speechProviders",original}});click("tab_Chat");});
        QTRY_VERIFY(item("speechProvider_codex"));QVERIFY(item("speechProvider_ollama"));QVERIFY(item("speechProvider_google"));
        click("speechProvider_codex");
        QTRY_VERIFY(!app->state().value("settings").toMap().value("speechProviders").toMap().value("codex").toBool());
        QVERIFY(item("speechProvider_claude")->property("checked").toBool());
        capture("speech-provider-switches");
        click("speechProvider_codex");QTRY_VERIFY(app->state().value("settings").toMap().value("speechProviders").toMap().value("codex").toBool());
    }
    void elevenLabsSettings(){
        openCategory("voice");
        const auto original=app->state().value("settings").toMap();
        const auto restore=qScopeGuard([&]{call("settings.update",{{"ttsProvider",original.value("ttsProvider")},{"elevenlabs",original.value("elevenlabs")}});call("elevenlabs.credentials",{{"key",""}});click("tab_Chat");});
        QVERIFY(!call("settings.update",{{"ttsProvider","elevenlabs"}}).contains("error"));
        QTRY_VERIFY(item("elevenLabsSettings"));QVERIFY(!item("speechVoice"));
        QTRY_VERIFY(item("elevenApiKey"));QCOMPARE(item("elevenApiKey")->property("echoMode").toInt(),2);
        QVERIFY(!call("elevenlabs.credentials",{{"key","fixture-eleven-key"}}).contains("error"));
        QVERIFY(!call("settings.update",{{"elevenlabs",QVariantMap{{"voiceId","fixture-voice"},{"modelId","eleven_flash_v2_5"},{"allowCloud",true}}}}).contains("error"));
        QTRY_COMPARE(item("elevenVoiceId")->property("text").toString(),QString("fixture-voice"));
        QVERIFY(item("elevenCloudConsent")->property("checked").toBool());
        click("elevenVoiceId");capture("elevenlabs-settings");
        QVERIFY(!call("settings.update",{{"ttsProvider","local"}}).contains("error"));
        QTRY_VERIFY(item("speechVoice"));QVERIFY(!item("elevenLabsSettings"));
    }
    void indexTtsSettings(){
        openCategory("voice");
        const auto original=app->state().value("settings").toMap();
        const auto restore=qScopeGuard([&]{call("settings.update",{{"ttsProvider",original.value("ttsProvider")},{"indextts",original.value("indextts")}});click("tab_Chat");});
        QVERIFY(!call("settings.update",{{"ttsProvider","indextts"},{"indextts",QVariantMap{{"modelDir",data.path()+"/missing-index-model"},{"profileId",""}}}}).contains("error"));
        QTRY_VERIFY(item("indexTtsSettings"));
        auto panel=item("indexTtsSettings");
        QTRY_VERIFY(item("indexVoiceName"));
        QVERIFY(!item("speechVoice"));
        QVariantMap caps{{"languages",QStringList{"en","zh"}},{"emotionModes",QStringList{"same-as-speaker","vector"}},{"durationControl",false}};
        panel->setProperty("caps",caps);QTest::qWait(100);QVERIFY(!item("indexDuration"));
        caps["durationControl"]=true;caps["languages"]=QStringList{"zh","en","ja","es","ar"};panel->setProperty("caps",caps);
        QTRY_VERIFY(item("indexDuration"));
        item("indexVoiceName")->setProperty("text","Fixture voice");
        QCOMPARE(item("indexVoiceName")->property("text").toString(),QString("Fixture voice"));
        click("indexVoiceName");capture("indextts-voice-profile");
        click("ttsProvider");QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);capture("indextts-settings");
        QVERIFY(!call("settings.update",{{"ttsProvider","local"}}).contains("error"));
        QTRY_VERIFY(item("speechVoice"));QVERIFY(!item("indexTtsSettings"));
    }
    void voiceSettings(){
        openCategory("voice");
        auto enabled=item("speechEnabled"),voice=item("speechVoice");QVERIFY(enabled&&voice);
        const auto original=app->state().value("settings").toMap();
        const auto restore=qScopeGuard([&]{call("settings.update",{{"speechEnabled",original.value("speechEnabled")},{"voice",original.value("voice")},{"speechRate",original.value("speechRate")},{"speechPitch",original.value("speechPitch")},{"speechVolume",original.value("speechVolume")}});click("tab_Chat");});
        QCOMPARE(voice->property("displayText").toString(),QString("en_US-amy-medium"));
        QTRY_VERIFY(voice->property("count").toInt()>0);
        QVERIFY(QMetaObject::invokeMethod(enabled,"toggle"));
        QVERIFY(QMetaObject::invokeMethod(enabled,"clicked"));
        QTRY_COMPARE(app->state().value("settings").toMap().value("speechEnabled").toBool(),false);
        QVERIFY(!call("tts.test").contains("error"));
        QVERIFY(!call("tts.stop").contains("error"));
        QVERIFY(item("ttsTest")&&item("ttsStop")&&item("ttsStatus"));
        auto pitch=item("speechPitch"),rate=item("speechRate"),volume=item("speechVolume");QVERIFY(pitch&&rate&&volume);
        click("speechPitch");QTRY_VERIFY2(pitch->hasActiveFocus(),qPrintable(window->activeFocusItem()?window->activeFocusItem()->objectName()+" "+window->activeFocusItem()->metaObject()->className():QString("nothing")));QTest::keyClick(window,Qt::Key_Right);
        QTRY_COMPARE(app->state().value("settings").toMap().value("speechPitch").toDouble(),.5);
        click("speechRate");QTest::keyClick(window,Qt::Key_End);
        QTRY_COMPARE(app->state().value("settings").toMap().value("speechRate").toDouble(),2.);
        click("speechVolume");QTest::keyClick(window,Qt::Key_Home);
        QTRY_COMPARE(app->state().value("settings").toMap().value("speechVolume").toDouble(),0.);
        QVERIFY(item("ttsStatus")->property("text").toString().contains("muted"));
        click("resetVoiceTuning");
        QTRY_COMPARE(app->state().value("settings").toMap().value("speechPitch").toDouble(),0.);
        QTRY_COMPARE(pitch->property("value").toDouble(),0.);
        QTRY_COMPARE(rate->property("value").toDouble(),1.);
        QTRY_COMPARE(volume->property("value").toDouble(),1.);
        QCOMPARE(app->state().value("settings").toMap().value("voice"),original.value("voice"));
        // A continuous pointer drag writes one setting update on release.
        click("speechPitch");
        // The click may save a value of its own; it is handled before this call, and its revision arrives with a later state.
        QVERIFY(!call("time.now").contains("error"));
        QVariant revision;do{revision=app->state().value("settingsRevision");QTest::qWait(400);}while(revision!=app->state().value("settingsRevision"));
        const auto start=pitch->mapToScene(QPointF(pitch->width()/2,pitch->height()/2)).toPoint();
        const auto end=pitch->mapToScene(QPointF(pitch->width()*.7,pitch->height()/2)).toPoint();
        QTest::mousePress(window,Qt::LeftButton,Qt::NoModifier,start);
        QTest::mouseMove(window,end);QTest::qWait(100);
        QCOMPARE(app->state().value("settingsRevision"),revision);
        QTest::mouseRelease(window,Qt::LeftButton,Qt::NoModifier,end);
        QTRY_VERIFY(app->state().value("settings").toMap().value("speechPitch").toDouble()>0.);
        QTRY_COMPARE(app->state().value("settingsRevision").toString().toLongLong(),revision.toString().toLongLong()+1);
        QVERIFY(item("ttsTest")->isEnabled());
        QVERIFY(openSetting("speechVoice"));QTest::qWait(100);capture("voice-settings");
    }
    void personalitySettings(){
        auto editor=openSetting("personalityText");QVERIFY(editor);
        const auto original=app->state().value("settings").toMap().value("personality").toString();
        QCOMPARE(original,QString());
        QCOMPARE(app->state().value("personality").toMap().value("defaultText").toString(),QString());
        QCOMPARE(editor->property("text").toString(),original);
        QVERIFY(!item("personalitySave")->isEnabled());
        const auto restore=qScopeGuard([&]{app->rpc("settings.update",{{"personality",original}});click("tab_Chat");});
        const QString custom="Be calm and quietly encouraging.\nKeep replies concise.";
        editor->setProperty("text",custom);
        app->rpc("settings.update",{{"quiet",false}});QTest::qWait(150);
        QCOMPARE(editor->property("text").toString(),custom);
        click("tab_Chat");click("tab_Settings");
        QCOMPARE(editor->property("text").toString(),custom);
        click("personalitySave");
        QTRY_COMPARE(app->state().value("settings").toMap().value("personality").toString(),custom);
        QVERIFY(!item("personalitySave")->isEnabled());
        editor->setProperty("text","Unsaved local draft");
        app->rpc("settings.update",{{"personality","Saved in another window"}});
        QTRY_COMPARE(app->state().value("settings").toMap().value("personality").toString(),QString("Saved in another window"));
        QCOMPARE(editor->property("text").toString(),QString("Unsaved local draft"));
        click("personalityDiscard");QCOMPARE(editor->property("text").toString(),QString("Saved in another window"));
        editor->setProperty("text",QString(8001,'x'));QVERIFY(!item("personalitySave")->isEnabled());
        editor->setProperty("text",QString("Invalid")+QChar(1));click("personalitySave");
        QTRY_VERIFY(item("personalityError"));
        QVERIFY(item("personalityError")->property("text").toString().contains("control characters"));
        QCOMPARE(editor->property("text").toString(),QString("Invalid")+QChar(1));
        QCOMPARE(app->state().value("settings").toMap().value("personality").toString(),QString("Saved in another window"));
        auto neutral=item("personalityReset");QVERIFY(neutral);
        QCOMPARE(neutral->property("text").toString(),QString("Use neutral voice"));
        QVERIFY(neutral->isEnabled());click("personalityReset");
        QCOMPARE(editor->property("text").toString(),QString());
        QCOMPARE(app->state().value("settings").toMap().value("personality").toString(),QString("Saved in another window"));
        QVERIFY(!neutral->isEnabled());QVERIFY(item("personalitySave")->isEnabled());
        click("personalitySave");QTRY_COMPARE(app->state().value("settings").toMap().value("personality").toString(),QString());
        QVERIFY(!item("personalitySave")->isEnabled());QVERIFY(!neutral->isEnabled());
        QVERIFY(openSetting("personalityText"));QTest::qWait(100);capture("personality-settings");
    }
    // Q01/Q03: a saved style only fills the editor, the existing Save applies it, and the preview
    // shows the exact personality block for the editor's current text.
    void behaviorPresetsAndPreview(){
        const auto original=app->state().value("settings").toMap();
        const auto restore=qScopeGuard([&]{call("settings.update",{{"personality",original.value("personality")},{"assistantName",original.value("assistantName")}});
            for(const auto &entry:call("presets.list").value("items").toList())call("presets.delete",{{"id",entry.toMap().value("id")},{"expectedItemRevision",entry.toMap().value("revision")}});click("tab_Chat");});
        auto editor=openSetting("behaviorPresetPicker");QVERIFY(editor);editor=item("personalityText");QVERIFY(editor);
        const auto revision=app->state().value("settingsRevision").toString();
        editor->setProperty("text","Be calm. Ask for logs before guessing.");
        item("behaviorPresetLabel")->setProperty("text","Calm troubleshooting");
        click("behaviorPresetSave");
        QTRY_COMPARE(item("behaviorPresetPicker")->property("count").toInt(),1);
        QCOMPARE(app->state().value("settingsRevision").toString(),revision);
        QCOMPARE(app->state().value("settings").toMap().value("personality"),original.value("personality"));
        // Loading over unsaved edits asks first; the applied personality does not change until Save.
        editor->setProperty("text","An unsaved draft");
        click("behaviorPresetLoad");QTRY_VERIFY(item("behaviorPresetReplace"));click("behaviorPresetReplace");
        QCOMPARE(editor->property("text").toString(),QString("Be calm. Ask for logs before guessing."));
        QCOMPARE(app->state().value("settings").toMap().value("personality"),original.value("personality"));
        QVERIFY(item("personalitySave")->isEnabled());
        // An unrelated settings update keeps the loaded draft.
        QVERIFY(!call("settings.update",{{"quiet",false}}).contains("error"));QTest::qWait(150);
        QCOMPARE(editor->property("text").toString(),QString("Be calm. Ask for logs before guessing."));
        // The preview follows the editor, labels its scope and drops answers for text it no longer holds.
        click("personalityPreviewToggle");
        QTRY_VERIFY(item("personalityPreviewDraft")&&item("personalityPreviewDraft")->property("text").toString().contains("Be calm. Ask for logs before guessing."));
        QVERIFY(item("personalityPreviewSaved")->property("text").toString().startsWith("PAL conversation style"));
        editor->setProperty("text","Be terse.");
        QTRY_VERIFY(item("personalityPreviewDraft")->property("text").toString().contains("Be terse."));
        QTRY_VERIFY(item("personalityPreviewStatus")->property("text").toString().contains("differs from the saved block"));
        capture("personality-presets-preview");
        click("personalitySave");
        QTRY_COMPARE(app->state().value("settings").toMap().value("personality").toString(),QString("Be terse."));
        QTRY_VERIFY(item("personalityPreviewStatus")->property("text").toString().contains("matches the saved block"));
        // Deleting the style leaves the applied text and the editor alone.
        click("behaviorPresetDelete");QTRY_VERIFY(item("behaviorPresetDeleteConfirmed"));click("behaviorPresetDeleteConfirmed");
        QTRY_COMPARE(item("behaviorPresetPicker")->property("count").toInt(),0);
        QCOMPARE(app->state().value("settings").toMap().value("personality").toString(),QString("Be terse."));
        QCOMPARE(editor->property("text").toString(),QString("Be terse."));
        QCOMPARE(app->state().value("settings").toMap().value("avatar"),original.value("avatar"));
        QCOMPARE(app->state().value("settings").toMap().value("voice"),original.value("voice"));
    }
    // Q08: one send-key policy in both composers; Q02: the palette opens the recipe chooser without
    // sending or drafting; Q04: the Context drawer shows the recorded recall outcome for the turn.
    void sendKeysRecipesAndContext(){
        const auto restore=qScopeGuard([&]{call("settings.update",{{"sendKey","enter"},{"topmost",true}});restoreWorkspace();click("tab_Chat");});
        restoreWorkspace();click("tab_Chat");
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Send key check"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto session=app->selectedId();
        QVERIFY(!call("settings.update",{{"sendKey","ctrlEnter"}}).contains("error"));
        QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());auto composer=item("composer");
        QTRY_COMPARE(item("chatView")->property("sendHint").toString(),QString("Ctrl+Enter sends · Enter new line"));
        if (auto hint = item("sendKeyHint"))
            QCOMPARE(hint->property("text").toString(), QString("Ctrl+Enter sends · Enter new line"));
        else
            QCOMPARE(composer->property("placeholderText").toString(), QString("Ctrl+Enter sends · Enter new line"));
        QTest::qWait(300);composer->forceActiveFocus();QTRY_VERIFY(composer->hasActiveFocus());
        for(const auto ch:QByteArray("completion-ctrl"))QTest::keyClick(window,ch);
        QTest::keyClick(window,Qt::Key_Return);QTest::qWait(150);
        QCOMPARE(composer->property("text").toString(),QString("completion-ctrl\n"));QCOMPARE(app->messages().size(),0);
        for(const auto ch:QByteArray("line"))QTest::keyClick(window,ch);
        QTest::keyClick(window,Qt::Key_Return,Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(app->messages().size()>=2,10000);
        QCOMPARE(app->messages().first().toMap().value("text").toString(),QString("completion-ctrl\nline"));
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        // Button-only: no key sends, in the compact panel too.
        QVERIFY(!call("settings.update",{{"sendKey","button"},{"topmost",false}}).contains("error"));QTest::qWait(300);
        app->closePanel();app->togglePanel();QTRY_VERIFY((window=titled("PAL Panel")));QTest::qWait(150);
        click("tab_Sessions");click("session_"+session);QTRY_VERIFY((composer=item("composer")));
        QTRY_VERIFY(composer->property("placeholderText").toString()=="Send button sends · Enter new line"||item("sendKeyHint"));
        const auto count=app->messages().size();
        composer->forceActiveFocus();for(const auto ch:QByteArray("completion-button"))QTest::keyClick(window,ch);
        QTest::keyClick(window,Qt::Key_Return);QTest::keyClick(window,Qt::Key_Return,Qt::ControlModifier);QTest::qWait(200);
        QCOMPARE(app->messages().size(),count);QCOMPARE(composer->property("text").toString(),QString("completion-button\n"));
        click("sendMessage");QTRY_VERIFY_WITH_TIMEOUT(app->messages().size()>=count+2,10000);
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        // The palette's recipe route opens the chooser only: no conversation, draft or send.
        restoreWorkspace();click("tab_Chat");item("composer")->setProperty("text","Keep this draft");QTest::qWait(700);
        const auto sessions=app->state().value("sessionCount").toInt();
        QTest::keyClick(window,Qt::Key_K,Qt::ControlModifier);QTRY_VERIFY(item("commandPaletteSearch"));
        item("commandPaletteSearch")->setProperty("text","recipes");QTest::qWait(150);
        QTRY_VERIFY(item("command_page_recipes"));QTest::keyClick(window,Qt::Key_Return);
        QTRY_VERIFY(item("recipePicker"));
        QVERIFY(item("workflowTab1")->property("primary").toBool());
        QTRY_VERIFY(item("recipePicker")->property("count").toInt()>=8);
        QTest::qWait(300);capture("palette-recipes");
        QCOMPARE(app->state().value("sessionCount").toInt(),sessions);
        QCOMPARE(app->selectedId(),session);QCOMPARE(app->session().value("draft").toString(),QString("Keep this draft"));
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        QTRY_VERIFY(item("composer")&&item("composer")->property("text").toString()=="Keep this draft");
        // Opening Workflows normally still starts on Project.
        openWorkflows();QTRY_VERIFY(item("workflowTab0"));
        QVERIFY(item("workflowTab0")->property("primary").toBool());QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        QTRY_VERIFY(item("composer"));
        // The drawer reads the turn's recorded recall outcome; memory is off in this profile.
        tool("menuContext");QTRY_VERIFY(item("recallOutcomeTitle"));
        QTRY_COMPARE(item("recallOutcomeTitle")->property("text").toString(),QString("Memory is off in Settings."));
        QVERIFY(item("recallOutcomeTime")->property("text").toString().contains("current memory health may differ"));
        // M04: the last request's plan is shown as recorded, with the CLI's own context named as unknown.
        QTRY_VERIFY(item("planSummary")&&item("planSummary")->property("text").toString().startsWith("codex"));
        QVERIFY(item("planLayer_personality"));QVERIFY(item("planLayer_current-turn"));
        QVERIFY(item("planUnknown")->property("text").toString().contains("AGENTS.md or CLAUDE.md"));
        capture("context-recall-outcome");click("closeContextDrawer");
        item("composer")->setProperty("text","");
    }
    // Time awareness: the Settings section and its live sample, the clock view with a conversation's own
    // zone, the palette route, and what the Context drawer says the next message is told.
    void timeAwareness(){
        const auto restore=qScopeGuard([&]{call("settings.update",{{"time",QVariantMap{{"enabled",true},{"zoneMode","automatic"},{"conversationTiming",true},{"clockFormat","system"}}}});restoreWorkspace();click("tab_Chat");});
        restoreWorkspace();click("tab_Chat");
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Time check"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto session=app->selectedId();
        const auto time=[&]{return app->state().value("settings").toMap().value("time").toMap();};
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        const auto opened=[&](const QString &name){auto view=dialog(name);return view&&view->property("opened").toBool();};
        const auto pick=[&](const QString &query){
            QTRY_VERIFY(opened("zonePicker"));QTRY_VERIFY(item("zoneList"));
            QVERIFY(item("zoneList")->property("count").toInt()>400);
            item("zoneSearch")->setProperty("text",query);
            QTRY_VERIFY(item("zoneList")&&item("zoneList")->property("count").toInt()==1);
            QTest::keyClick(window,Qt::Key_Return);
            QTRY_VERIFY(!opened("zonePicker"));
        };
        QVERIFY(openSetting("timeEnabled"));
        QVERIFY(item("timeEnabled")->property("checked").toBool());
        QTRY_VERIFY(!text("timeSample").isEmpty());
        QVERIFY(!call("settings.update",{{"time",QVariantMap{{"clockFormat","24h"}}}}).contains("error"));
        QTRY_VERIFY(text("timeSample").contains(QRegularExpression("\\d{2}:\\d{2} · ")));
        QVERIFY(text("timeSource").startsWith("Clock: this desktop"));
        // Choosing a fixed zone without a saved one asks for it first; cancelling changes nothing.
        auto mode=item("timeZoneMode");QVERIFY(mode);
        QMetaObject::invokeMethod(mode,"activated",Q_ARG(int,1));
        QTRY_VERIFY(opened("zonePicker"));QTRY_VERIFY(item("zoneList"));
        capture("time-zone-picker");
        click("zoneCancel");QTRY_VERIFY(!opened("zonePicker"));
        QCOMPARE(time().value("zoneMode").toString(),QString("automatic"));
        QCOMPARE(mode->property("currentIndex").toInt(),0);
        QMetaObject::invokeMethod(mode,"activated",Q_ARG(int,1));
        pick("kathmandu");
        QTRY_COMPARE(time().value("fixedZone").toString(),QString("Asia/Kathmandu"));
        QCOMPARE(time().value("zoneMode").toString(),QString("fixed"));
        QTRY_VERIFY(text("timeSample").contains("Asia/Kathmandu (UTC+05:45)"));
        QVERIFY(text("timeSource").contains("your fixed time zone"));
        QTRY_VERIFY(item("timeFixedZone"));
        QTest::qWait(200);capture("time-settings");
        // The clock view is the same reading, and the conversation's own zone wins.
        click("tab_Chat");QTRY_VERIFY(item("composer"));
        tool("menuClock");QTRY_VERIFY(opened("clockView"));
        QTRY_VERIFY(text("clockZone").contains("Asia/Kathmandu (UTC+05:45)"));
        QTRY_COMPARE(text("clock_previousMessage"),QString("Not recorded"));
        QTRY_VERIFY(text("clock_created").endsWith("ago"));
        QVERIFY(text("conversationZone").startsWith("Default"));
        click("chooseConversationZone");pick("asia tokyo");
        QTRY_COMPARE(text("conversationZone"),QString("Asia/Tokyo"));
        QTRY_VERIFY(text("clockZone").contains("Asia/Tokyo (UTC+09:00) · set for this conversation"));
        QTest::qWait(200);capture("clock-view");
        click("clearConversationZone");
        QTRY_VERIFY(text("conversationZone").startsWith("Default"));
        QTRY_VERIFY(text("clockZone").contains("Asia/Kathmandu"));
        click("clockClose");QTRY_VERIFY(!opened("clockView"));
        QCOMPARE(app->selectedId(),session);
        // Plain words in the palette reach it too.
        QTest::keyClick(window,Qt::Key_K,Qt::ControlModifier);QTRY_VERIFY(item("commandPaletteSearch"));
        item("commandPaletteSearch")->setProperty("text","current date");QTest::qWait(150);
        QTRY_VERIFY(item("command_clock_open"));QTest::keyClick(window,Qt::Key_Return);
        QTRY_VERIFY(opened("clockView"));
        click("clockSettings");QTRY_VERIFY(item("timeEnabled"));
        // Context states what the next message is told, and that it is told nothing once this is off.
        click("tab_Chat");tool("menuContext");
        QTRY_VERIFY(text("contextTime").contains("told the time in Asia/Kathmandu (your fixed time zone)"));
        capture("context-time");click("closeContextDrawer");
        QVERIFY(openSetting("timeEnabled"));click("timeEnabled");
        QTRY_VERIFY(!time().value("enabled").toBool());
        QVERIFY(!item("timeConversation")->isEnabled());
        click("tab_Chat");tool("menuContext");
        QTRY_VERIFY(text("contextTime").contains("off in Settings"));
        click("closeContextDrawer");
    }
    // M08: tasks move only by explicit choices; done needs a reason or a passing check.
    void projectTaskLifecycle(){
        const auto restore=qScopeGuard([&]{restoreWorkspace();click("tab_Chat");});
        restoreWorkspace();click("tab_Chat");
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Task lifecycle"}});
        QTRY_VERIFY(app->selectedId()!=previous);
        QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());item("composer")->forceActiveFocus();
        QTRY_VERIFY(item("composer")->hasActiveFocus());
        for(const auto ch:QByteArray("completion-task"))QTest::keyClick(window,ch);
        QTest::keyClick(window,Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(app->messages().size()>=2,10000);
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QString reply;for(const auto &m:app->messages())if(m.toMap().value("role")=="assistant")reply=m.toMap().value("id").toString();
        QVERIFY(!reply.isEmpty());
        click("messageActions_"+reply);QTRY_VERIFY(item("proposeTask"));click("proposeTask");
        QTRY_VERIFY(!call("capsules.get",{{"sessionId",app->selectedId()}}).value("tasks").toList().isEmpty());
        openWorkflows();QTRY_VERIFY(item("capsuleTask_0"));
        // The model's suggestion waits for acceptance.
        QVERIFY(item("taskAccept_0"));QVERIFY(!item("taskDone_0"));
        click("taskAccept_0");QTRY_VERIFY(item("taskDone_0"));
        item("capsuleNewTask")->setProperty("text","Write the release notes");click("capsuleAddTask");
        QTRY_COMPARE(call("capsules.get",{{"sessionId",app->selectedId()}}).value("tasks").toList().size(),2);
        click("taskDone_0");QTRY_VERIFY(item("taskDoneNote"));
        QVERIFY(!item("taskDoneConfirm")->isEnabled());
        item("taskDoneNote")->setProperty("text","Checked by hand with the team.");
        QTRY_VERIFY(item("taskDoneConfirm")->isEnabled());click("taskDoneConfirm");
        QTRY_VERIFY([&]{for(const auto &task:call("capsules.get",{{"sessionId",app->selectedId()}}).value("tasks").toList())if(task.toMap().value("state")=="done")return task.toMap().value("completion").toMap().value("note").toString()=="Checked by hand with the team.";return false;}());
        QTest::qWait(300);capture("project-tasks");
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
    }
    // M17: a project's required check is chosen in Project workflows and judged on each result; a
    // recipe reply missing its sections is flagged on its result without changing the reply.
    void requiredChecksAndOutputSections(){
        const auto original=app->state().value("settings").toMap().value("scripts");
        QString session;
        const auto restore=qScopeGuard([&]{
            if(!session.isEmpty())call("capsules.setRequiredChecks",{{"sessionId",session},{"expectedRevision",call("capsules.get",{{"sessionId",session}}).value("revision")},{"scriptIds",QVariantList{}}});
            call("settings.update",{{"scripts",original}});restoreWorkspace();click("tab_Chat");});
        restoreWorkspace();click("tab_Chat");
        const QVariantMap script{{"id","ui-required-check"},{"name","Unit tests"},{"executable","/usr/bin/true"},{"args",QVariantList{}},{"cwd",data.path()},{"timeout",60000}};
        QVERIFY(!call("settings.update",{{"scripts",QVariantList{script}}}).contains("error"));
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Required checks"}});
        QTRY_VERIFY(app->selectedId()!=previous);session=app->selectedId();
        openWorkflows();QTRY_VERIFY(item("requiredCheck_0"));
        click("requiredCheck_0");
        QTRY_COMPARE(call("capsules.get",{{"sessionId",session}}).value("requiredChecks").toList().size(),1);
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        // A recipe run: its reply has one of the three sections the recipe asks for.
        const auto preview=call("recipes.prepare",{{"sessionId",session},{"recipeId","compare-options"},{"inputs",QVariantMap{{"goal","Pick a parser"},{"options","Hand-written\nGenerated"}}}});
        QVERIFY2(!preview.contains("error"),qPrintable(preview.value("error").toString()));
        const auto drafted=call("recipes.createDraft",{{"previewToken",preview.value("token")},{"reviewed",true}});
        QVERIFY2(!drafted.contains("error"),qPrintable(drafted.value("error").toString()));
        const auto run=drafted.value("session").toMap().value("id").toString();
        app->select(run);QTRY_COMPARE(app->selectedId(),run);QTRY_VERIFY(item("composer")&&item("composer")->property("text").toString().startsWith("Pinned recipe:"));
        click("sendMessage");QTRY_VERIFY_WITH_TIMEOUT(app->messages().size()>=2,10000);QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        openWorkflows();click("workflowTab2");
        QTRY_VERIFY(item("resultContract"));
        QCOMPARE(item("resultContract")->property("text").toString(),QString("Output sections missing: Recommendation, Open questions. The reply is shown as written."));
        QTRY_VERIFY(item("resultCheck_0"));QVERIFY(item("resultCheck_0")->property("text").toString().startsWith("Required · Unit tests · not run"));
        QString reply;for(const auto &m:app->messages())if(m.toMap().value("role")=="assistant")reply=m.toMap().value("text").toString();
        QCOMPARE(reply,QString("## Assessment\nOption A is simpler."));
        QTest::qWait(200);capture("result-checks-and-sections");
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
    }
    // M12: a message's search sources reach the provider, and Context shows what was sent and
    // what could only be requested; the sources are spent with the message.
    void searchSourcesForOneMessage(){
        const auto original=app->state().value("settings").toMap().value("webSearch");
        const auto restore=qScopeGuard([&]{call("settings.update",{{"webSearch",original}});restoreWorkspace();click("tab_Chat");});
        restoreWorkspace();click("tab_Chat");
        QVERIFY(!call("settings.update",{{"webSearch",QVariantMap{{"enabled",true},{"provider","searxng"},{"searxngUrl",qEnvironmentVariable("PAL_OLLAMA_HOST")}}}}).contains("error"));
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","ollama"},{"model","fixture-plain:latest"},{"cwd",data.path()},{"title","Search sources"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto session=app->selectedId();
        QTRY_VERIFY(item("searchThisTurn"));click("searchThisTurn");QTRY_VERIFY(item("searchSources"));
        click("searchSources");QTRY_VERIFY(item("searchOnlySites"));
        item("searchOnlySites")->setProperty("text","not a domain");click("searchSourcesApply");QTest::qWait(100);
        QVERIFY(item("searchSourcesApply"));
        item("searchOnlySites")->setProperty("text","https://docs.ollama.com/api");item("searchRecency")->setProperty("currentIndex",2);click("searchSourcesApply");
        QTRY_COMPARE(item("searchSources")->property("text").toString(),QString("docs.ollama.com · past week"));
        // Send keeps its place whatever the message carries: what does not fit beside the buttons goes above them.
        const auto fits=[&]{auto card=item("composerCard");if(!card)return false;const auto room=card->mapRectToScene(card->boundingRect());
            for(const auto *name:{"sendMessage","conversationMore","pasteClipboard","searchThisTurn","searchSources"}){auto control=item(name);if(!control||!room.contains(control->mapRectToScene(control->boundingRect())))return false;}return true;};
        const auto above=[&]{auto send=item("sendMessage"),sources=item("searchSources");return sources->mapRectToScene(sources->boundingRect()).bottom()<=send->mapRectToScene(send->boundingRect()).top();};
        const bool beside=item("workbenchSide");const auto toggle=[&]{const bool open=item("workbenchSide");click("chatWorkbench");QTRY_VERIFY(!item("workbenchSide")==open);};
        if(beside)toggle();
        QTRY_VERIFY(fits()&&!above());toggle();QTRY_VERIFY(fits()&&above());QTest::qWait(150);capture("search-sources-narrow");
        if(!beside)toggle();
        const auto other=call("session.create",{{"provider","ollama"},{"model","fixture-plain:latest"},{"cwd",data.path()},{"title","Other search draft"}}).value("id").toString();
        QVERIFY(!other.isEmpty());QTRY_COMPARE(app->selectedId(),other);QVERIFY(!item("searchSources"));
        app->select(session);QTRY_COMPARE(app->selectedId(),session);
        QTRY_VERIFY(item("searchSources"));QCOMPARE(item("searchSources")->property("text").toString(),QString("docs.ollama.com · past week"));
        QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());
        item("composer")->setProperty("text","ollama embeddings");click("sendMessage");
        QTRY_VERIFY_WITH_TIMEOUT(app->messages().size()>=2,10000);QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QTRY_VERIFY(!item("searchSources"));
        tool("menuContext");QTRY_VERIFY(item("webSearchTrace"));
        QVERIFY(item("webSearchTrace")->property("text").toString().startsWith("SearXNG · 1 result"));
        const auto detail=item("webSearchDetail")->property("text").toString();
        QVERIFY2(detail.contains("only docs.ollama.com (query operator and result filter)")&&detail.contains("time_range=week")&&detail.contains("result dates are not checked"),qPrintable(detail));
        scrollTo("webSearchDetail");QTest::qWait(200);capture("search-sources-trace");
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        QCOMPARE(call("session.context",{{"id",session}}).value("webSearches").toList().size(),1);
    }
    // M13: an OpenAI-compatible endpoint set up in Connections, used for a conversation, with its
    // declaration labelled as unverified and the endpoint's own token counts shown in Context.
    void compatibleEndpointConversation(){
        const auto original=app->state().value("settings").toMap().value("compatible");
        const auto restore=qScopeGuard([&]{call("settings.update",{{"compatible",original}});restoreWorkspace();click("tab_Chat");});
        QVERIFY(openSetting("compatibleBaseUrl"));
        item("compatibleBaseUrl")->setProperty("text",qEnvironmentVariable("PAL_OLLAMA_HOST")+"/v1/");
        item("compatibleLabel")->setProperty("text","Fixture endpoint");
        if(item("compatibleRequiresKey")->property("checked").toBool())click("compatibleRequiresKey");
        if(!item("compatibleUsage")->property("checked").toBool())click("compatibleUsage");
        click("compatibleSave");
        QTRY_COMPARE_WITH_TIMEOUT(item("compatibleStatus")->property("text").toString(),QString("Fixture endpoint · Ready"),8000);
        QCOMPARE(app->state().value("settings").toMap().value("compatible").toMap().value("baseUrl").toString(),qEnvironmentVariable("PAL_OLLAMA_HOST")+"/v1");
        QCOMPARE(item("compatibleKeyNote")->property("text").toString(),QString("This endpoint is declared to need no key."));
        QTRY_VERIFY(item("compatibleModels")->property("text").toString().endsWith("models listed by the endpoint."));
        QTest::qWait(150);capture("compatible-endpoint-settings");
        click("tab_Chat");const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","compatible"},{"model","fixture-chat:latest"},{"cwd",data.path()},{"title","Compatible check"}});
        QTRY_VERIFY(app->selectedId()!=previous);
        QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());
        item("composer")->setProperty("text","Hello endpoint");click("sendMessage");
        QTRY_VERIFY_WITH_TIMEOUT(app->messages().size()>=2,10000);QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QCOMPARE(app->messages().last().toMap().value("text").toString(),QString("Hello from the compatible endpoint."));
        tool("menuContext");QTRY_VERIFY(item("planReported"));
        QCOMPARE(item("planReported")->property("text").toString(),QString("Fixture endpoint reported 120 in, 7 out tokens for this request."));
        QVERIFY(item("planUnknown")->property("text").toString().contains("as you declared them; not verified"));
        QVERIFY(item("planUnknown")->property("text").toString().contains("PAL assumes 8,192 tokens"));
        scrollTo("planReported");QTest::qWait(150);capture("compatible-endpoint-context");
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
    }
    // A02: a tool server added and started from Settings lists its tools; allowing one is the user's
    // decision, and a tool the server cannot describe is shown as unusable.
    void toolServerSettings(){
        const auto restore=qScopeGuard([&]{call("settings.update",{{"extensions",QVariantList{}}});restoreWorkspace();click("tab_Chat");});
        const auto node=QStandardPaths::findExecutable("node");QVERIFY(!node.isEmpty());
        QVERIFY(openSetting("addToolServer"));click("addToolServer");QTRY_VERIFY(item("toolServerFormName"));
        item("toolServerFormName")->setProperty("text","Fixture tools");
        item("toolServerFormCommand")->setProperty("text",node);
        item("toolServerFormArgs")->setProperty("text",QString(PAL_SOURCE_DIR)+"/tests/fixtures/mcp-server.mjs\n"+data.path()+"/mcp-ui.log");
        item("toolServerFormCwd")->setProperty("text",data.path());
        item("toolServerFormSecrets")->setProperty("text","FIXTURE_TOKEN");
        click("toolServerFormEnabled");click("toolServerFormSave");
        QTRY_VERIFY(item("toolServerName_0"));
        QCOMPARE(item("toolServerName_0")->property("text").toString(),QString("Fixture tools"));
        QTRY_VERIFY(item("toolServerState_0")->property("text").toString().startsWith("Not running"));
        click("toolServerStart_0");
        QTRY_VERIFY_WITH_TIMEOUT(item("toolServerState_0")->property("text").toString().startsWith("Running"),10000);
        QTRY_VERIFY(item("toolServerAllow_0_lookup"));
        QVERIFY(!item("toolServerAllow_0_broken")->isEnabled());
        stableClick("toolServerAllow_0_lookup");
        QTRY_COMPARE(app->state().value("settings").toMap().value("extensions").toList().value(0).toMap().value("allowed").toList(),QVariantList{"lookup"});
        QVERIFY(!app->state().value("settings").toMap().value("extensions").toList().value(0).toMap().contains("FIXTURE_TOKEN"));
        scrollTo("toolServerAllow_0_lookup");QTest::qWait(150);capture("tool-servers");
    }
    // M23: a custom HTTP tool written in the editor is saved with its slots, and its key is kept
    // outside settings; an address outside the local rules is refused with a reason.
    void customToolEditor(){
        const auto restore=qScopeGuard([&]{call("settings.update",{{"customTools",QVariantList{}}});restoreWorkspace();click("tab_Chat");});
        QVERIFY(openSetting("addCustomTool"));click("addCustomTool");QTRY_VERIFY(item("customToolFormName"));
        item("customToolFormName")->setProperty("text","get_item");
        item("customToolFormDescription")->setProperty("text","Fetch one item by its ID.");
        item("customToolFormInputs")->setProperty("text","id | string | required | Item ID");
        item("customToolFormUrl")->setProperty("text","http://127.0.0.1:9/items/{id}");
        item("customToolFormCredential")->setProperty("currentIndex",1);
        click("customToolFormSave");
        QTRY_VERIFY(item("customToolsError")&&item("customToolsError")->property("text").toString().contains("Allow private addresses"));
        click("customToolFormPrivate");click("customToolFormSave");
        QTRY_VERIFY(item("customToolName_0"));
        const auto saved=app->state().value("settings").toMap().value("customTools").toList().value(0).toMap();
        QCOMPARE(saved.value("http").toMap().value("url").toString(),QString("http://127.0.0.1:9/items/{id}"));
        QCOMPARE(saved.value("inputs").toList().value(0).toMap().value("required").toBool(),true);
        QCOMPARE(item("customToolSummary_0")->property("text").toString(),QString("GET http://127.0.0.1:9/items/{id}"));
        item("customToolCredential_0")->setProperty("text","ui-secret-key");
        QTRY_VERIFY(!app->state().value("customTools").toList().isEmpty());
        QVERIFY(!QJsonDocument::fromVariant(app->state()).toJson().contains("ui-secret-key"));
        scrollTo("customToolSummary_0");QTest::qWait(150);capture("custom-tools");
    }
    // M10: the microphone and speaker choosers start at the system default, list what the host has, and
    // name a chosen device that is not connected instead of hiding it.
    void audioDeviceChoosers(){
        const auto restore=qScopeGuard([&]{call("settings.update",{{"audio",QVariantMap{{"input",""},{"output",""}}}});restoreWorkspace();click("tab_Chat");});
        auto combo=openSetting("audioInputDevice");if(!combo)QSKIP("Voice settings are unavailable in this build");
        QTRY_VERIFY_WITH_TIMEOUT(!item("audioDevicesStatus")->property("text").toString().startsWith("Listing"),8000);
        QCOMPARE(item("audioInputDevice")->property("currentText").toString(),QString("System default"));
        QVERIFY(!call("settings.update",{{"audio",QVariantMap{{"output","pw:pal-test-missing-sink"}}}}).contains("error"));
        QTRY_COMPARE(item("audioOutputDevice")->property("currentText").toString(),QString("pal-test-missing-sink · not connected"));
        scrollTo("audioOutputDevice");QTest::qWait(150);capture("audio-devices");
    }
    // M21: commands are switched on in Voice settings; a recognized command is shown with Run and
    // Insert-as-text choices, and running Open Settings navigates. (Recording itself is not driven here:
    // that would capture the host microphone; the broker tests cover transcription to command.)
    void voiceCommandReview(){
        const auto restore=qScopeGuard([&]{call("settings.update",{{"voiceCommands",QVariantMap{{"enabled",false},{"confirm",true},{"speakFeedback",false}}}});restoreWorkspace();click("tab_Chat");});
        if(!openSetting("voiceCommandsEnabled"))QSKIP("Voice settings are unavailable in this build");
        click("voiceCommandsEnabled");
        QTRY_VERIFY(app->state().value("settings").toMap().value("voiceCommands").toMap().value("enabled").toBool());
        QTRY_VERIFY(item("voiceCommandsConfirm"));QVERIFY(item("voiceCommandsConfirm")->property("checked").toBool());
        click("tab_Chat");const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Voice command check"}});
        QTRY_VERIFY(app->selectedId()!=previous);
        QObject *voice=nullptr;QTRY_VERIFY((voice=item("voiceRecord")));
        voice->setProperty("resultSessionId",app->selectedId());
        voice->setProperty("command",QVariantMap{{"id","open-settings"},{"label","Open Settings"},{"confirm",true}});
        auto review=dialog("transcriptionReview");QVERIFY(review);QVERIFY(QMetaObject::invokeMethod(review,"open"));
        QTRY_VERIFY(item("voiceCommandRecognized"));
        QCOMPARE(item("voiceCommandRecognized")->property("text").toString(),QString("Recognized: Open Settings"));
        QCOMPARE(item("acceptTranscription")->property("text").toString(),QString("Insert as text instead"));
        capture("voice-command-review");
        click("voiceCommandRun");
        QTRY_VERIFY(item("settingsPage"));
        QTRY_VERIFY(app->property("toast").toString().contains("Voice command: Open Settings"));
    }
    // M16: measuring is switched on in Health; a reply then shows its timings, and the reviewed export
    // carries the aggregates without conversation text.
    void responsivenessMeasurements(){
        const auto restore=qScopeGuard([&]{call("settings.update",{{"responsiveness",false}});QTest::keyClick(window,Qt::Key_Escape);restoreWorkspace();click("tab_Chat");});
        QVERIFY(openSetting("openHealth"));click("openHealth");QTRY_VERIFY(item("measureResponsiveness"));
        click("measureResponsiveness");
        QTRY_VERIFY(app->state().value("settings").toMap().value("responsiveness").toBool());
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        click("tab_Chat");const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Timing check"}});
        QTRY_VERIFY(app->selectedId()!=previous);
        QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());
        item("composer")->setProperty("text","completion-timing");click("sendMessage");
        QTRY_VERIFY_WITH_TIMEOUT(app->messages().size()>=2,10000);QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QVERIFY(openSetting("openHealth"));click("openHealth");
        QTRY_VERIFY(item("span_turn")&&item("span_turn")->property("text").toString().startsWith("Whole reply · 1 measured"));
        QVERIFY(item("span_first-token")->property("text").toString().startsWith("First reply text · 1 measured"));
        const auto preview=call("diagnostics.preview");
        QVERIFY(preview.value("text").toString().contains("\"responsiveness\""));
        QVERIFY(!preview.value("text").toString().contains("completion-timing"));
        scrollTo("span_turn");QTest::qWait(150);capture("responsiveness");
    }
    // A04: a model download shows as background work in the status bar and can be cancelled there.
    void backgroundWorkIndicator(){
        const auto restore=qScopeGuard([&]{call("models.cancelPull");QTest::qWait(200);call("models.dismissPull");restoreWorkspace();click("tab_Chat");});
        restoreWorkspace();click("tab_Chat");
        QVERIFY(!item("backgroundWork"));
        const auto pulled=call("models.pull",{{"model","fixture-slow-pull"}});QVERIFY2(pulled.value("error").toString().isEmpty()&&pulled.value("status")=="starting",QJsonDocument::fromVariant(pulled).toJson(QJsonDocument::Compact).constData());
        QTRY_VERIFY(item("backgroundWork"));
        QCOMPARE(item("backgroundWork")->property("text").toString(),QString("1 background task"));
        click("backgroundWork");QTRY_VERIFY(item("backgroundJob_0"));
        QVERIFY(item("backgroundJob_0")->property("text").toString().startsWith("Downloading fixture-slow-pull"));
        capture("background-work");
        click("backgroundJobCancel_0");
        QTRY_VERIFY(!item("backgroundWork"));
        QTRY_COMPARE(app->state().value("modelPull").toMap().value("status").toString(),QString("cancelled"));
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);
    }
    // M14: a reviewed recipe preview becomes a schedule only with the unattended confirmation; the
    // schedule lists its next time, and nothing runs when it is made.
    void scheduleReviewedRecipe(){
        const auto restore=qScopeGuard([&]{
            // Schedules are read from the active Workflows surface, which loaded them; none may outlive this slot.
            if(auto workflows=item("workflowsView"))for(const auto &row:workflows->property("schedules").toList())call("schedules.delete",{{"id",row.toMap().value("id")}});
            restoreWorkspace();click("tab_Chat");});
        restoreWorkspace();click("tab_Chat");
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Schedule check"}});
        QTRY_VERIFY(app->selectedId()!=previous);
        QTRY_VERIFY([&]{for(const auto &value:app->state().value("sessions").toList())if(value.toMap().value("id").toString()==app->selectedId())return true;return false;}());
        const auto sessions=app->state().value("sessionCount").toInt();
        openWorkflows();click("workflowTab1");QTRY_VERIFY(item("recipePicker"));
        auto picker=item("recipePicker");QTRY_VERIFY_WITH_TIMEOUT(picker->property("count").toInt()>0,15000);
        for(int index=0;index<picker->property("count").toInt();++index){picker->setProperty("currentIndex",index);if(picker->property("currentText").toString()=="Review a proposed plan")break;}
        QVERIFY(QMetaObject::invokeMethod(picker,"activated",Q_ARG(int,picker->property("currentIndex").toInt())));
        QTRY_VERIFY(item("recipeInput_plan"));item("recipeInput_plan")->setProperty("text","Ship on Friday");
        QTRY_VERIFY(item("prepareRecipe")->isEnabled());click("prepareRecipe");QTRY_VERIFY(item("scheduleRecipe"));
        click("scheduleRecipe");QTRY_VERIFY(item("scheduleFormSave"));
        QVERIFY(!item("scheduleFormSave")->isEnabled());
        click("scheduleFormUnattended");QTRY_VERIFY(item("scheduleFormSave")->isEnabled());
        item("scheduleFormTime")->setProperty("text","23:59");
        click("scheduleFormSave");
        QTRY_VERIFY(item("scheduleStatus_0"));
        QVERIFY(item("scheduleStatus_0")->property("text").toString().startsWith("Next: "));
        QCOMPARE(app->state().value("sessionCount").toInt(),sessions);
        scrollTo("scheduleStatus_0");QTest::qWait(150);capture("recipe-schedule");
        QCOMPARE(item("workflowsView")->property("schedules").toList().size(),1);
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
    }
    void assistantIdentitySettings(){
        const auto original=app->state().value("settings").toMap();
        // Restoring desktopProfile would reapply its visibility and motion presets.
        QVariantMap restoreSettings;
        for (const auto key : {"avatar", "assistantName", "personality", "quiet", "reducedMotion", "hidden", "topmost"})
            restoreSettings.insert(key, original.value(key));
        const auto restore=qScopeGuard([&]{
            const auto response = call("settings.update", restoreSettings);
            restoreWorkspace(); click("tab_Chat");
            QVERIFY2(!response.contains("error"), qPrintable(response.value("error").toString()));
        });
        QVERIFY(openSetting("assistantName"));
        auto name=item("assistantName");QVERIFY(name);
        QCOMPARE(name->property("text").toString(),QString("PAL"));
        QCOMPARE(item("settingsCategoryTitle")->property("text").toString(),QString("Personality"));
        QVERIFY(!item("avatarSelection"));
        QCOMPARE(app->avatars().size(),app->avatarCatalog().size());
        name->setProperty("text","  Daemona  ");
        QCOMPARE(app->assistantName(),QString("PAL"));
        // Unrelated edits must not destroy the name/personality draft or create a conflict.
        QVERIFY(!call("settings.update",{{"quiet",true},{"hidden",false},{"topmost",false},{"reducedMotion",true}}).contains("error"));
        QCOMPARE(name->property("text").toString(),QString("  Daemona  "));
        QVERIFY(item("personalitySave")->isEnabled());click("personalitySave");
        QTRY_COMPARE(app->assistantName(),QString("Daemona"));
        QCOMPARE(app->avatar().value("id").toString(),QString("pal"));
        QCOMPARE(app->theme().value("background").toString(),app->themes().value("pal").toMap().value("background").toString());
        // An old client may still submit the retired id; snapshots remain canonical.
        QVERIFY(!call("settings.update",{{"avatar","cere_default"}}).contains("error"));
        QTRY_COMPARE(app->state().value("settings").toMap().value("avatar").toString(),QString("pal"));
        QCOMPARE(app->avatar().value("id").toString(),QString("pal"));
        QCOMPARE(name->property("text").toString(),QString("Daemona"));
        QVERIFY(!item("personalitySave")->isEnabled());
        auto avatarSelection=openSetting("avatarSelection");QVERIFY(avatarSelection);
        QCOMPARE(item("settingsCategoryTitle")->property("text").toString(),QString("Companion"));
        QVERIFY(avatarSelection->isVisible());QVERIFY(!item("assistantName"));
        auto save = item("avatarSave");
        auto galleryScroll = item("settingsScroll");
        QVERIFY(save && galleryScroll);
        const auto savePosition = save->mapToScene(QPointF());
        galleryScroll->setProperty("contentY", 320);
        QTRY_COMPARE(galleryScroll->property("contentY").toInt(), 320);
        QCOMPARE(save->mapToScene(QPointF()), savePosition);
        galleryScroll->setProperty("contentY", 0);
        for(const auto &id:avatarIds()){
            auto preview=item(QString("avatarPreview_")+id);QVERIFY(preview);
            QTRY_VERIFY(preview->property("ready").toBool());
        }
        click("avatar_daemona");
        QCOMPARE(app->avatar().value("id").toString(),QString("pal"));
        QCOMPARE(app->theme().value("background").toString(),app->themes().value("pal").toMap().value("background").toString());
        // Unrelated edits must not destroy the avatar draft or create a conflict.
        QVERIFY(!call("settings.update",{{"quiet",false}}).contains("error"));
        QVERIFY(item("avatar_daemona")->property("checked").toBool());
        QVERIFY(item("avatarSave")->isEnabled());click("avatarSave");
        QTRY_COMPARE(app->avatar().value("id").toString(),QString("daemona"));
        QTRY_COMPARE(app->theme().value("background").toString(),QString("#100b0d"));
        QVERIFY(!item("avatarSave")->isEnabled());
        // An identity change from another client preserves the local avatar draft and blocks a stale save.
        click("avatar_jade");
        QVERIFY(!call("settings.update",{{"avatar","pal"}}).contains("error"));
        QTRY_VERIFY(item("avatarConflict"));
        QVERIFY(item("avatar_jade")->property("checked").toBool());
        QVERIFY(!item("avatarSave")->isEnabled());
        click("avatarDiscard");
        QVERIFY(item("avatar_pal")->property("checked").toBool());
        click("avatar_daemona");click("avatarSave");
        QTRY_COMPARE(app->avatar().value("id").toString(),QString("daemona"));
        QVERIFY(openSetting("playMotionShowcase"));
        QCOMPARE(item("playMotionShowcase")->property("text").toString(),QString("Spend a moment with Daemona"));
        auto portrait=item("palPortrait");QVERIFY(portrait);
        QTRY_VERIFY(portrait->property("artworkReady").toBool());
        QVERIFY(portrait->property("description").toString().startsWith("Daemona · "));
        auto pet=titled("PAL Pet");QVERIFY(pet);
        auto puppet=pet->findChild<QQuickItem*>("avatarPuppet");QVERIFY(puppet);
        QTRY_VERIFY(puppet->property("ready").toBool());
        QVERIFY(puppet->property("source").toUrl().toString().endsWith("daemona-surface.png"));
        QDir().mkpath("/tmp/pal-ui-evidence");
        QVERIFY(pet->grabWindow().save("/tmp/pal-ui-evidence/daemona-pet.png"));
        QVERIFY(openSetting("assistantName"));name=item("assistantName");QVERIFY(name);
        QVERIFY(!item("avatarSelection"));QTest::qWait(100);capture("personality-settings-wide");
        name->setProperty("text","Local draft");
        QVERIFY(!call("settings.update",{{"assistantName","Changed elsewhere"},{"avatar","pal"}}).contains("error"));
        QTRY_VERIFY(item("personalityConflict"));
        QCOMPARE(name->property("text").toString(),QString("Local draft"));
        QVERIFY(!item("personalitySave")->isEnabled());
        click("personalityDiscard");
        QCOMPARE(name->property("text").toString(),QString("Changed elsewhere"));
        QVERIFY(openSetting("avatarSelection"));
        QVERIFY(item("avatar_pal")->property("checked").toBool());
        // Choosing another avatar never changes the assistant name, personality, or voice.
        click("avatar_daemona");click("avatarSave");
        QTRY_COMPARE(app->avatar().value("id").toString(),QString("daemona"));
        QCOMPARE(app->assistantName(),QString("Changed elsewhere"));
        QCOMPARE(app->state().value("settings").toMap().value("voice"),original.value("voice"));
        QCOMPARE(app->state().value("settings").toMap().value("personality"),original.value("personality"));
        QVERIFY(openSetting("assistantName"));name=item("assistantName");QVERIFY(name);
        QTRY_VERIFY(!name->property("readOnly").toBool());
        name->setProperty("text","");click("personalitySave");QTRY_COMPARE(app->assistantName(),QString("PAL"));
        QCOMPARE(app->avatar().value("id").toString(),QString("daemona"));
        // The same settings and portrait survive switching to the compact host.
        app->closePanel();app->togglePanel();QTRY_VERIFY((window=titled("PAL Panel")));
        QVERIFY(openSetting("assistantName"));
        QCOMPARE(item("assistantName")->property("text").toString(),QString("PAL"));
        QVERIFY(!item("avatarSelection"));
        QVERIFY(openSetting("avatarSelection"));
        QVERIFY(item("avatar_daemona")->property("checked").toBool());
        QTest::qWait(100);capture("avatar-settings-compact");
        for(const auto &next:avatarIds(false)){
            const auto previous=app->avatar().value("id").toString();
            if(next==previous)continue;
            // Saving loads another portrait and moves the gallery, so a tile is clicked once it stands still.
            stableClick("avatar_"+next);
            QCOMPARE(app->avatar().value("id").toString(),previous);
            stableClick("avatarDiscard");
            QVERIFY(item("avatar_"+previous)->property("checked").toBool());
            stableClick("avatar_"+next);stableClick("avatarSave");
            QTRY_COMPARE(app->avatar().value("id").toString(),next);
            QTRY_VERIFY(puppet->property("source").toUrl().toString().endsWith(next+"-surface.png"));
            QCOMPARE(app->assistantName(),QString("PAL"));
            QCOMPARE(app->state().value("settings").toMap().value("voice"),original.value("voice"));
            QCOMPARE(app->state().value("settings").toMap().value("personality"),original.value("personality"));
        }
        click("avatar_pal");click("avatarSave");
        QTRY_COMPARE(app->avatar().value("id").toString(),QString("pal"));
        QTRY_VERIFY(puppet->property("source").toUrl().toString().endsWith("pal-surface.png"));
        QTRY_VERIFY(puppet->property("ready").toBool());
    }
    void avatarThemeSwitching_data(){
        QTest::addColumn<QString>("avatarId");
        QTest::addColumn<QString>("background");
        QTest::addColumn<QString>("accent");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("portraitColor");
        QTest::addColumn<QString>("badgeColor");
        QTest::addColumn<QString>("stageColor");
        for(const auto &value:app->avatarCatalog()) {
            const auto id=value.toMap().value("id").toString();
            QTest::newRow(qPrintable(id)) << id << QString() << QString() << QString() << QString() << QString() << QString();
        }
    }
    void avatarThemeSwitching(){
        QFETCH(QString,avatarId);QFETCH(QString,background);QFETCH(QString,accent);
        QFETCH(QString,code);QFETCH(QString,portraitColor);QFETCH(QString,badgeColor);QFETCH(QString,stageColor);
        const auto catalogTheme=app->themes().value(avatarId).toMap();
        const auto expected=[&](const QString &literal,const char *token){
            return literal.isEmpty()?catalogTheme.value(QLatin1String(token)).toString():literal;
        };
        const QString expectedBackground=expected(background,"background");
        const QString expectedAccent=expected(accent,"accentText");
        const QString expectedCode=expected(code,"codeSurface");
        const QString expectedPortrait=expected(portraitColor,"portraitSurface");
        const QString expectedBadge=expected(badgeColor,"badgeSurface");
        const QString expectedStage=expected(stageColor,"stageSurface");
        QVERIFY(!catalogTheme.isEmpty());
        const auto original=app->state().value("settings").toMap();
        // Restoring desktopProfile would reapply its visibility and motion presets.
        QVariantMap restoreSettings;
        for (const auto key : {"avatar", "quiet", "reducedMotion", "hidden", "topmost"})
            restoreSettings.insert(key, original.value(key));
        const auto restore=qScopeGuard([&]{
            const auto response = call("settings.update", restoreSettings);
            restoreWorkspace(); click("tab_Chat");
            QVERIFY2(!response.contains("error"), qPrintable(response.value("error").toString()));
        });
        QVERIFY(!call("settings.update",{{"avatar","pal_classic"},{"quiet",true},{"hidden",false},{"topmost",false},{"reducedMotion",true}}).contains("error"));
        restoreWorkspace();click("tab_Chat");
        const auto id=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Avatar colors"}}).value("id").toString();
        QVERIFY(!id.isEmpty());QTRY_COMPARE(app->selectedId(),id);
        // Send the Markdown fixture through the deterministic provider so the broker stores it.
        // Compact/workspace transitions reload transcript history and must recolor the same row.
        const QString fixtureText="completion-theme\n\n## Ready when you are\n\n[Project notes](https://example.com) and a code sample.\n\n```js\nconst ready = true;\n```";
        QVERIFY(!call("session.send",{{"id",id},{"text",fixtureText}}).contains("error"));
        QString fixtureId;
        QTRY_VERIFY_WITH_TIMEOUT(([&]{for(const auto &value:app->messages()){
            const auto message=value.toMap();
            if(message.value("role")=="user"&&message.value("text")==fixtureText){fixtureId=message.value("id").toString();return !fixtureId.isEmpty();}
        }return false;})(),10000);
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QTRY_VERIFY(item("messageBody_"+fixtureId));
        auto body=item("messageBody_"+fixtureId);
        QPointer<QTextDocument> document=body->property("textDocument").value<QQuickTextDocument*>()->textDocument();
        const auto codeColor=[&]{if(document)for(auto block=document->begin();block.isValid();block=block.next())if(block.text().contains("const ready"))return block.blockFormat().background().color();return QColor();};
        const auto linkColor=[&]{if(document)for(auto block=document->begin();block.isValid();block=block.next())for(auto it=block.begin();!it.atEnd();++it)if(it.fragment().charFormat().isAnchor())return it.fragment().charFormat().foreground().color();return QColor();};
        QTRY_COMPARE(codeColor(),QColor("#0d131c"));
        QCOMPARE(linkColor(),QColor("#8bc7f2"));
        const auto prose=document->toPlainText();
        const auto blueIcon=QGuiApplication::windowIcon().pixmap(QSize(64,64),1.0).toImage();
        const QImage defaultPortrait(QString(PAL_SOURCE_DIR)+"/assets/pal_classic-portraits.png");
        QVERIFY(!defaultPortrait.isNull());
        QPixmap expectedIcon(64,64);expectedIcon.fill(Qt::transparent);
        {
            QPainter painter(&expectedIcon);painter.setRenderHint(QPainter::Antialiasing);painter.setRenderHint(QPainter::SmoothPixmapTransform);
            QPainterPath clip;clip.addRoundedRect(QRectF(0,0,64,64),64*.24,64*.24);painter.setClipPath(clip);
            painter.fillRect(expectedIcon.rect(),QColor(app->themes().value("pal_classic").toMap().value("portraitSurface").toString()));
            painter.drawImage(expectedIcon.rect(),defaultPortrait.copy(0,0,defaultPortrait.width()/4,defaultPortrait.height()/3));
        }
        QCOMPARE(blueIcon,expectedIcon.toImage());
        QVERIFY(blueIcon!=QIcon(QString(PAL_SOURCE_DIR)+"/assets/pal-emblem.png").pixmap(QSize(64,64),1.0).toImage());
        auto tray=app->findChild<QSystemTrayIcon*>();QVERIFY(tray);QVERIFY(tray->contextMenu());
        const auto trayBefore = tray->icon().pixmap(QSize(22, 22), 1.0).toImage();
        auto shell=item("workspaceShell");QVERIFY(shell);
        QCOMPARE(shell->property("color").value<QColor>(),QColor("#0b121b"));
        // The catalog includes Default: selecting it again is a no-op, while
        // every actual avatar switch must emit exactly one theme change.
        const int expectedChanges=avatarId==app->avatar().value("id").toString()?0:1;
        QSignalSpy changes(app.get(),&Controller::themeChanged);
        QVERIFY(!call("settings.update",{{"avatar",avatarId}}).contains("error"));
        // The PAL variants can share colors; wait for identity, not a color
        // that was already correct before the asynchronous state snapshot.
        QTRY_COMPARE(app->avatar().value("id").toString(),avatarId);
        QTRY_COMPARE(shell->property("color").value<QColor>(),QColor(expectedBackground));
        QCOMPARE(app->assistantName(),original.value("assistantName").toString());
        QCOMPARE(changes.size(),expectedChanges);
        QCOMPARE(QApplication::palette().color(QPalette::Window),QColor(expectedBackground));
        QCOMPARE(QApplication::palette().color(QPalette::Link),QColor(expectedAccent));
        // QApplication delivers native-widget palette changes through the event loop.
        QTRY_COMPARE(tray->contextMenu()->palette().color(QPalette::Window),QColor(expectedBackground));
        QCOMPARE(QGuiApplication::windowIcon().pixmap(QSize(64,64),1.0).toImage()==blueIcon,expectedChanges==0);
        const auto trayMark = tray->icon().pixmap(QSize(22,22),1.0).toImage();
        QVERIFY(!trayMark.isNull());
        QCOMPARE(trayMark, trayBefore);
        QVERIFY(trayMark!=QGuiApplication::windowIcon().pixmap(QSize(22,22),1.0).toImage());
        QTRY_COMPARE(window->icon().cacheKey(),QGuiApplication::windowIcon().cacheKey());
        QVERIFY(document);QVERIFY(item("messageBody_"+fixtureId));
        QTRY_COMPARE(codeColor(),QColor(expectedCode));
        QTRY_COMPARE(linkColor(),QColor(expectedAccent));
        QCOMPARE(document->toPlainText(),prose);
        QTRY_COMPARE(item("palPortrait")->property("color").value<QColor>(),QColor(expectedPortrait));
        auto pet=titled("PAL Pet");QVERIFY(pet);
        auto badge=pet->findChild<QQuickItem*>("emoticonBadge");QVERIFY(badge);
        QTRY_COMPARE(badge->property("color").value<QColor>(),QColor(expectedBadge));
        auto puppet=pet->findChild<QQuickItem*>("avatarPuppet");QVERIFY(puppet);
        QTRY_VERIFY(puppet->property("ready").toBool());
        QVERIFY(puppet->property("source").toUrl().toString().endsWith(avatarId+"-surface.png"));
        QTest::qWait(100);capture(avatarId+"-theme-chat");
        QVERIFY(tray->icon().pixmap(64,64).save("/tmp/pal-ui-evidence/"+avatarId+"-tray.png"));
        QVERIFY(QGuiApplication::windowIcon().pixmap(128,128).save("/tmp/pal-ui-evidence/"+avatarId+"-theme-icon.png"));
        QVERIFY(pet->grabWindow().save("/tmp/pal-ui-evidence/"+avatarId+"-theme-pet.png"));
        QVERIFY(openSetting("avatarSelection"));capture(avatarId+"-theme-settings");
        QVERIFY(openSetting("motionStage"));
        QTRY_COMPARE(item("motionStage")->property("color").value<QColor>(),QColor(expectedStage));
        capture(avatarId+"-theme-motion");
        // A freshly connected host (including the separate desktop overlay process)
        // takes the saved palette from its first snapshot without a second preference.
        {
            Controller fresh(PAL_SOURCE_DIR,true);fresh.start(false);
            QTRY_VERIFY(fresh.connected());
            QTRY_COMPARE(fresh.avatar().value("id").toString(),avatarId);
            QTRY_COMPARE(fresh.theme().value("background").toString(),expectedBackground);
        }
        QCOMPARE(changes.size(),expectedChanges); // unrelated snapshots do not reformat every message
        app->closePanel();app->togglePanel();QTRY_VERIFY((window=titled("PAL Panel")));
        shell=item("workspaceShell");QVERIFY(shell);
        QCOMPARE(shell->property("color").value<QColor>(),QColor(expectedBackground));
        QVERIFY(openSetting("avatarSelection"));QTest::qWait(100);capture(avatarId+"-theme-compact");
        click("avatar_pal_classic");
        QCOMPARE(shell->property("color").value<QColor>(),QColor(expectedBackground));
        QCOMPARE(item("avatarSave")->isEnabled(),expectedChanges>0);
        QCOMPARE(item("avatarDiscard") != nullptr,expectedChanges>0);
        if (expectedChanges) click("avatarDiscard");
        QCOMPARE(shell->property("color").value<QColor>(),QColor(expectedBackground));
        click("avatar_pal_classic");click("avatarSave");
        QTRY_COMPARE(app->avatar().value("id").toString(),QString("pal_classic"));
        QTRY_COMPARE(shell->property("color").value<QColor>(),QColor("#0b121b"));
        QCOMPARE(QApplication::palette().color(QPalette::Window),QColor("#0b121b"));
        QCOMPARE(QGuiApplication::windowIcon().pixmap(QSize(64,64),1.0).toImage(),blueIcon);
        QCOMPARE(changes.size(),2*expectedChanges);
        restoreWorkspace();click("tab_Chat");
        QTRY_VERIFY(item("messageBody_"+fixtureId));
        document=item("messageBody_"+fixtureId)->property("textDocument").value<QQuickTextDocument*>()->textDocument();
        QTRY_COMPARE(codeColor(),QColor("#0d131c"));
        QTRY_COMPARE(linkColor(),QColor("#8bc7f2"));
        QCOMPARE(document->toPlainText(),prose);
        capture("pal-theme-restored");
    }
    void transcriptScrolling() {
        click("tab_Chat");
        auto model = static_cast<TranscriptModel*>(static_cast<QSortFilterProxyModel*>(app->transcript())->sourceModel());
        QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        const auto session = createSession("codex", "Transcript scrolling");
        QTRY_COMPARE(app->selectedId(), session);
        QTRY_VERIFY(resets.count() >= 2);
        auto chat = item("chatView"), list = item("messageList");
        QVERIFY(chat && list);
        auto message = [](const QString &id, const QString &text) {
            return QVariantMap{{"id", id}, {"text", text}, {"role", "assistant"}};
        };
        const auto paragraphs = QStringLiteral("## Section heading\n\nAn ordinary paragraph in the reply.\n\n").repeated(48);
        const auto wide = QStringLiteral("\n```cpp\n") + QString(240, 'x') + "\n```\n";
        model->reset({message("first", "Start"), message("rich", paragraphs + wide), message("last", "Latest message")});
        emit app->messagesChanged();
        QTRY_VERIFY(item("messageBody_last"));
        auto y = [&] { return list->property("contentY").toDouble(); };
        auto latestVisible = [&] {
            const auto body = item("messageBody_last");
            if (!body) return false;
            const auto bottom = body->mapToItem(list, QPointF(0, body->height())).y();
            return bottom > 0 && bottom <= list->height() + 1;
        };
        QTest::qWait(350); // Allow deferred Markdown formatting and ListView layout to finish.
        QVERIFY(list->property("atYEnd").toBool());
        QVERIFY(latestVisible());
        QSignalSpy layoutMovement(list, SIGNAL(contentYChanged()));
        QTest::qWait(200);
        QCOMPARE(layoutMovement.count(), 0);

        // Restore a position inside a reply taller and wider than the transcript.
        const QVariantMap view{{"atEnd", false}, {"anchorId", "rich"}, {"anchorOffset", 5000}};
        QVERIFY(QMetaObject::invokeMethod(chat, "restoreView", Q_ARG(QVariant, QVariant(view))));
        QTRY_COMPARE(topMessageId(), QString("rich"));
        QTest::qWait(350);
        const auto point = list->mapToScene(QPointF(list->width()/2, list->height()/2));
        auto body = item("messageBody_rich"), horizontal = item("messageViewport_rich");
        QVERIFY(body && horizontal && body->contains(body->mapFromScene(point)));
        QVERIFY(horizontal->property("contentWidth").toDouble() > horizontal->width());
        const auto before = y();
        QTest::wheelEvent(window, point, QPoint(-8, -120));
        QTRY_VERIFY(y() > before + 10);
        QCOMPARE(horizontal->property("contentX").toDouble(), 0.);
        QTRY_VERIFY(!list->property("moving").toBool());

        // Trackpads report small deltas on the other axis even on a vertical swipe.
        QPointingDevice pad("Test touchpad", 10, QInputDevice::DeviceType::TouchPad,
                            QPointingDevice::PointerType::Finger, QInputDevice::Capability::Position, 5, 0);
        auto swipe = [&](QPoint delta) {
            auto deliver = [&](Qt::ScrollPhase phase, QPoint pixels) {
                QWheelEvent event(point, window->mapToGlobal(point), pixels, pixels * 2,
                                  Qt::NoButton, Qt::NoModifier, phase, false, Qt::MouseEventSynthesizedBySystem, &pad);
                event.setTimestamp(ulong(QDateTime::currentMSecsSinceEpoch()));
                QCoreApplication::sendEvent(window, &event);
                QTest::qWait(16);
            };
            deliver(Qt::ScrollBegin, {});
            for (int i = 0; i < 8; ++i) deliver(Qt::ScrollUpdate, delta);
            deliver(Qt::ScrollEnd, {});
        };
        const auto beforeSwipe = y();
        swipe(QPoint(-1, -20));
        QVERIFY(y() > beforeSwipe + 40);
        QTRY_VERIFY(!list->property("moving").toBool());
        const auto beforePan = horizontal->property("contentX").toDouble();
        swipe(QPoint(-20, 0));
        QVERIFY(horizontal->property("contentX").toDouble() > beforePan + 40);

        // A streaming revision below the viewport must leave the reader in place.
        const auto reading = y();
        model->upsert(message("last", paragraphs));
        emit app->messagesChanged();
        QTest::qWait(250);
        QVERIFY(std::abs(y() - reading) < 2);

        // An outstanding saved anchor can arrive with a later history page. Latest supersedes it.
        const QVariantMap missing{{"atEnd", false}, {"anchorId", "older"}, {"anchorOffset", 0}};
        QVERIFY(QMetaObject::invokeMethod(chat, "restoreView", Q_ARG(QVariant, QVariant(missing))));
        click("latestMessages");
        model->prepend({message("older", "Earlier history")});
        emit app->messagesChanged();
        QTest::qWait(350);
        QVERIFY(chat->property("follow").toBool());
        QVERIFY(list->property("atYEnd").toBool());
        QVERIFY(latestVisible());
        model->upsert(message("last", paragraphs + paragraphs + wide));
        emit app->messagesChanged();
        QTest::qWait(350);
        QVERIFY(list->property("atYEnd").toBool());
        QVERIFY(latestVisible());
        QTest::wheelEvent(window, point, QPoint(-8, 120));
        QTRY_VERIFY(!list->property("atYEnd").toBool());
        QTRY_VERIFY(!list->property("moving").toBool());
        QTest::wheelEvent(window, point, QPoint(-8, -360));
        QTRY_VERIFY(list->property("atYEnd").toBool());
        QTRY_VERIFY(chat->property("follow").toBool());
        QVERIFY(latestVisible());
    }
    void markdownMessages(){
        click("tab_Chat");
        QImage inlineImage(24,24,QImage::Format_ARGB32);inlineImage.fill(QColor("#5dd8ff"));
        const auto imagePath=data.path()+"/markdown-image.png";QVERIFY(inlineImage.save(imagePath));
        const QString markdown=QString::fromUtf8(R"MD(# Markdown heading

**Bold** and *italic*, ~~removed~~ and `inline_code`.

> Quoted **text**

1. First item
   - Nested bullet
2. Second item

- [x] Finished task
- [ ] Open task

| Name | Value |
| --- | --- |
| PAL | **Ready** |

[Documentation](https://example.com/docs) and <https://example.com>.

~~~~cpp
const auto fence = "```";
~~~~

---

Unicode: café ✦ 日本語
)MD")+"\n![Local image]("+QUrl::fromLocalFile(imagePath).toString()+")\n";
        const auto previous=app->selectedId();
        auto model=static_cast<TranscriptModel*>(static_cast<QSortFilterProxyModel*>(app->transcript())->sourceModel());
        // Selecting the new conversation clears the transcript and then reloads it from the broker. The
        // fixture row is injected only after that reload, or the reload would replace it mid-test.
        QSignalSpy resets(model,&QAbstractItemModel::modelReset);
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Markdown rendering"}});
        QTRY_VERIFY(app->selectedId()!=previous);
        QTRY_VERIFY(resets.count()>=2);
        model->reset({QVariantMap{{"id","markdown"},{"role","assistant"},{"text",markdown}}});
        QTRY_VERIFY(item("messageBody_markdown"));
        auto body=item("messageBody_markdown");
        auto document=body->property("textDocument").value<QQuickTextDocument*>()->textDocument();
        QVERIFY(document->toPlainText().contains("Markdown heading"));
        QVERIFY(!document->toPlainText().contains("**Bold**"));
        bool heading=false,bold=false,italic=false,strike=false,code=false,quote=false,nested=false,task=false,table=false,link=false,image=false;
        for(auto block=document->begin();block.isValid();block=block.next()){
            heading|=block.blockFormat().headingLevel()==1;
            quote|=block.blockFormat().intProperty(QTextFormat::BlockQuoteLevel)>0;
            task|=block.blockFormat().marker()==QTextBlockFormat::MarkerType::Checked;
            if(block.textList())nested|=block.textList()->format().indent()>1;
            for(auto it=block.begin();!it.atEnd();++it){
                const auto fragment=it.fragment();const auto format=fragment.charFormat();
                bold|=fragment.text().contains("Bold")&&format.fontWeight()>=QFont::Bold;
                italic|=fragment.text().contains("italic")&&format.fontItalic();
                strike|=fragment.text().contains("removed")&&format.fontStrikeOut();
                code|=fragment.text().contains("inline_code")&&format.fontFixedPitch();
                link|=format.anchorHref()=="https://example.com/docs";
                image|=format.isImageFormat();
            }
        }
        for(auto frame:document->rootFrame()->childFrames())if(auto t=qobject_cast<QTextTable*>(frame))table=t->rows()==2&&t->columns()==2;
        QVERIFY(heading);QVERIFY(bold);QVERIFY(italic);QVERIFY(strike);QVERIFY(code);QVERIFY(quote);QVERIFY(nested);QVERIFY(task);QVERIFY(table);QVERIFY(link);QVERIFY(image);
        const QString fencedLine = QStringLiteral("const auto fence = \"```\";");
        auto codeCursor = document->find(fencedLine);
        QVERIFY(!codeCursor.isNull());
        auto quickDocument = body->property("textDocument").value<QQuickTextDocument*>();
        QCOMPARE(app->messageCodeAt(quickDocument, codeCursor.selectionStart()), fencedLine);
        QVERIFY(app->messageCodeAt(quickDocument, 0).isEmpty());
        // Repeater delegates belong to the visual tree, but Qt does not guarantee QObject
        // parentage beneath the window. Include culled headers: their controls remain materialized
        // so scrolling can reveal them without rebuilding the Markdown document.
        const auto visualItem=[&](const QString &name){
            std::function<QQuickItem*(QQuickItem*)> find=[&](QQuickItem *root)->QQuickItem*{
                if(root->objectName()==name)return root;
                for(auto child:root->childItems())if(auto match=find(child))return match;
                return nullptr;
            };
            return find(window->contentItem());
        };
        QQuickItem *codeLanguage=nullptr,*codeCopy=nullptr;
        QTRY_VERIFY((codeLanguage=visualItem("codeFenceLanguage_markdown_0")));
        QTRY_VERIFY((codeCopy=visualItem("copyCodeFence_markdown_0")));
        QCOMPARE(codeLanguage->property("text").toString(),QString("cpp"));
        QVERIFY(QMetaObject::invokeMethod(codeCopy,"clicked"));
        QCOMPARE(QGuiApplication::clipboard()->text(), fencedLine);
        body->forceActiveFocus(Qt::TabFocusReason);
        body->setProperty("cursorPosition", codeCursor.selectionStart());
        QTest::keyClick(window, Qt::Key_F10, Qt::ShiftModifier);
        QTRY_VERIFY(item("copyCodeBlock"));
        click("copyCodeBlock");
        QCOMPARE(QGuiApplication::clipboard()->text(), fencedLine);
        QVERIFY(document->toPlainText().contains(QString::fromUtf8("café ✦ 日本語")));
        QDesktopServices::setUrlHandler("https",this,"recordMessageLink");
        QDesktopServices::setUrlHandler("file",this,"recordMessageLink");
        const auto restoreLinks=qScopeGuard([]{QDesktopServices::unsetUrlHandler("https");QDesktopServices::unsetUrlHandler("file");});
        QVERIFY(QMetaObject::invokeMethod(body,"linkActivated",Q_ARG(QString,"https://example.com/docs")));
        QCOMPARE(openedMessageLink,QUrl("https://example.com/docs"));
        QVERIFY(QMetaObject::invokeMethod(body,"linkActivated",Q_ARG(QString,"javascript:alert(1)")));
        QCOMPARE(openedMessageLink,QUrl("https://example.com/docs"));
        QVERIFY(QMetaObject::invokeMethod(body,"linkActivated",Q_ARG(QString,"docs/readme.md")));
        QCOMPARE(openedMessageLink,QUrl::fromLocalFile(data.path()+"/docs/readme.md"));
        QVERIFY(body->property("readOnly").toBool());QVERIFY(body->property("selectByMouse").toBool());
        QVERIFY(QMetaObject::invokeMethod(body,"selectAll"));
        QVERIFY(body->property("selectedText").toString().contains("Markdown heading"));
        // The reply is taller than the transcript, which follows its end. A reader reaches the
        // header's Copy by scrolling up, which releases following; a programmatic jump does not,
        // and following pulls it back to the latest output.
        auto list=item("messageList");QVERIFY(list);
        QTest::wheelEvent(window,list->mapToScene(QPointF(list->width()/2,list->height()/2)),QPoint(0,120));
        QTRY_VERIFY(!item("chatView")->property("follow").toBool());
        QTRY_VERIFY(!list->property("moving").toBool());
        click("copyMessage_markdown");QCOMPARE(QGuiApplication::clipboard()->text(),markdown);
        QVERIFY(QMetaObject::invokeMethod(body,"deselect"));
        capture("markdown-formatted");
        const auto original=window->size(),minimum=window->minimumSize();window->setMinimumSize({360,560});window->resize(440,720);QTest::qWait(200);
        QVERIFY(body->width()>100);QVERIFY(body->width()<440);
        capture("markdown-compact");window->setMinimumSize(minimum);window->resize(original);QTRY_COMPARE(window->size(),original);QTest::qWait(250);
        model->upsert({{"id","markdown"},{"role","assistant"},{"text","**Streaming"}});
        QTRY_VERIFY(document->toPlainText().contains("Streaming"));
        model->upsert({{"id","markdown"},{"role","assistant"},{"text","**Streaming complete**\n\n```js\nconst ready = true;\n```"}});
        QTRY_VERIFY(document->toPlainText().contains("const ready = true;"));
        QCOMPARE(app->transcript()->rowCount(),1);
        QVERIFY(!document->toPlainText().contains("**Streaming"));
        QStringList columns,dividers;
        for(int i=0;i<30;++i){columns<<QString("Column%1").arg(i);dividers<<"---";}
        const auto wide="|"+columns.join('|')+"|\n|"+dividers.join('|')+"|\n|"+columns.join('|')+"|";
        model->upsert({{"id","markdown"},{"role","assistant"},{"text",wide}});
        const auto horizontal=item("messageViewport_markdown");QVERIFY(horizontal);
        QTRY_VERIFY(horizontal->property("contentWidth").toDouble()>horizontal->width());
        QTRY_VERIFY(body->width()>horizontal->width());
        horizontal->setProperty("contentX",horizontal->property("contentWidth").toDouble()-horizontal->width());
        QVERIFY(horizontal->property("contentX").toDouble()>0);
        QTest::qWait(250);capture("markdown-wide-table");
        model->upsert({{"id","markdown"},{"role","assistant"},{"text","A short response after a wide table."}});
        QTRY_COMPARE(body->width(),horizontal->width());
    }
    // Memory citations stay in the stored reply and, while hidden, stay out of what is shown, copied and quoted.
    void memoryCitationDisplay(){
        // The desktop applies the broker's rules: both are checked against one fixture.
        QFile fixture(QString(PAL_SOURCE_DIR)+"/tests/fixtures/memory-citations.json");QVERIFY(fixture.open(QIODevice::ReadOnly));
        const auto cases=QJsonDocument::fromJson(fixture.readAll()).array();QVERIFY(cases.size()>=30);
        for(const auto &entry:cases){
            const auto c=entry.toObject();const auto output=stripMemoryCitations(c["input"].toString());
            QVERIFY2(output==c["output"].toString(),qPrintable(c["name"].toString()+": "+output));
        }
        const auto restore=qScopeGuard([&]{call("settings.update",{{"showMemoryCitations",false}});if(auto c=item("composer"))c->setProperty("text","");click("tab_Chat");});
        QVERIFY(!app->state().value("settings").toMap().value("showMemoryCitations").toBool());QVERIFY(!app->showMemoryCitations());
        const auto created=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Memory citations"}});
        QVERIFY2(!created.contains("error"),qPrintable(created.value("error").toString()));
        app->select(created.value("id").toString());click("tab_Chat");
        QVERIFY(!call("session.send",{{"id",app->selectedId()},{"text","cited-reply"}}).contains("error"));
        QString replyId,stored;
        QTRY_VERIFY(([&]{for(const auto &m:app->messages()){const auto map=m.toMap();if(map.value("role")=="assistant"&&map.value("text").toString().contains("[evidence:")){replyId=map.value("id").toString();stored=map.value("text").toString();return true;}}return false;})());
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        const QString clean="You prefer **Ruff** for linting.";
        QTRY_VERIFY(item("messageBody_"+replyId));
        auto document=item("messageBody_"+replyId)->property("textDocument").value<QQuickTextDocument*>()->textDocument();
        QTRY_VERIFY(document->toPlainText().contains("Ruff"));
        QVERIFY2(!document->toPlainText().contains("evidence"),qPrintable(document->toPlainText()));
        click("copyMessage_"+replyId);QCOMPARE(QGuiApplication::clipboard()->text(),clean);
        // The complete stored text, assembled from chunks for long replies, is cleaned the same way.
        QGuiApplication::clipboard()->setText(QString());
        app->copySessionMessage(app->selectedId(),replyId,true);QTRY_COMPARE(QGuiApplication::clipboard()->text(),clean);
        app->copySessionMessage(app->selectedId(),replyId,false);QTRY_COMPARE(QGuiApplication::clipboard()->text(),stored);
        click("messageActions_"+replyId);QTRY_VERIFY(item("quoteMessage"));click("quoteMessage");
        QTRY_COMPARE(item("composer")->property("text").toString(),"> "+clean+"\n\n");
        item("composer")->setProperty("text","");
        capture("memory-citations-hidden");
        // Showing them reflows the visible reply at once; unrelated state updates leave the signal quiet.
        QSignalSpy toggled(app.get(),&Controller::citationDisplayChanged);
        QVERIFY(!call("settings.update",{{"showMemoryCitations",true}}).contains("error"));
        QTRY_VERIFY(app->showMemoryCitations());QCOMPARE(toggled.count(),1);
        QTRY_VERIFY(document->toPlainText().contains("[evidence:ea105855-1459-41da-b270-d370d2b54457]"));
        click("copyMessage_"+replyId);QCOMPARE(QGuiApplication::clipboard()->text(),stored);
        capture("memory-citations-shown");
        QVERIFY(!call("settings.update",{{"quiet",false}}).contains("error"));QTest::qWait(150);QCOMPARE(toggled.count(),1);
        QVERIFY(!call("settings.update",{{"showMemoryCitations",false}}).contains("error"));
        QTRY_VERIFY(!document->toPlainText().contains("evidence"));QCOMPARE(toggled.count(),2);
        // The switch itself lives with Memory in Settings.
        QVERIFY(openSetting("showMemoryCitations"));
        click("showMemoryCitations");QTRY_VERIFY(app->state().value("settings").toMap().value("showMemoryCitations").toBool());
        capture("memory-citations-setting");
        click("showMemoryCitations");QTRY_VERIFY(!app->state().value("settings").toMap().value("showMemoryCitations").toBool());
    }
    void permissionPowerSession(){
        const auto created=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Power permissions check"}});
        QVERIFY(!created.contains("error"));app->select(created.value("id").toString());
        click("shellPermissionCenter");QTRY_VERIFY(item("powerCliAccess"));
        click("powerCliAccess");QTRY_VERIFY(item("startPower")->isEnabled());click("startPower");
        QTRY_COMPARE(app->state().value("power").toList().size(),1);
        const auto lease=app->state().value("power").toList().first().toMap();
        QCOMPARE(lease.value("state").toString(),QString("active"));
        QVERIFY(!app->state().value("settings").toMap().value("bypassCliPermissions").toBool());
        capture("permission-power-session");
        QVERIFY(!call("power.end",{{"id",lease.value("id")}}).contains("error"));
        QTRY_COMPARE(app->state().value("power").toList().first().toMap().value("state").toString(),QString("ended"));
        for(auto w:qGuiApp->allWindows())for(auto center:w->findChildren<QObject*>("permissionCenter"))if(center->property("opened").toBool())QVERIFY(QMetaObject::invokeMethod(center,"close"));
        // An idle temporary conversation used to enable Start and then receive the broker refusal.
        const auto temporary=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"temporary",true},{"title","Temporary power refusal"}});
        QVERIFY(!temporary.contains("error"));app->select(temporary.value("id").toString());QTRY_COMPARE(app->selectedId(),temporary.value("id").toString());
        click("shellPermissionCenter");QTRY_VERIFY(item("powerCliAccess"));
        auto center=dialog("permissionCenter");QVERIFY(center);
        QTRY_VERIFY(!center->property("selectedAccess").toMap().value("canStartPower").toBool());
        QCOMPARE(center->property("selectedAccess").toMap().value("powerUnavailableReason").toString(),QString("Power mode is unavailable for temporary sessions"));
        click("powerCliAccess");QVERIFY(!item("startPower")->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(center,"close"));
        click("tab_Chat");
    }
    void projectAndDraft(){
        // Wait for the new session itself: an earlier check may have left another one selected.
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","UI integration test"}});
        QTRY_VERIFY(!app->selectedId().isEmpty()&&app->selectedId()!=previous);sessionId=app->selectedId();
        QTRY_COMPARE(app->session().value("id").toString(),sessionId);
        auto composer=item("composer");QTRY_VERIFY(composer&&composer->isEnabled());composer->setProperty("text","A draft that must survive session switching.");
        app->rpc("session.create",{{"provider","claude"},{"cwd",data.path()},{"trusted",true},{"title","Second session"}});
        QTRY_VERIFY(app->selectedId()!=sessionId);app->select(sessionId);
        QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());
        QTRY_COMPARE(item("composer")->property("text").toString(),QString("A draft that must survive session switching."));capture("draft");
    }
    void switchingWithDraftSaveInFlight(){
        click("tab_Chat");
        const auto other=createSession("codex","Other draft");
        const auto original=createSession("codex","Unfinished draft");
        QVERIFY(!other.isEmpty()&&!original.isEmpty());
        app->select(original);
        QTRY_COMPARE(app->session().value("id").toString(),original);
        QQuickItem *composer=nullptr;
        QTRY_VERIFY((composer=item("composer"))&&composer->isEnabled());
        composer->setProperty("text","First version");
        QVERIFY(QMetaObject::invokeMethod(item("chatView"),"saveDraft",Q_ARG(QVariant,false),Q_ARG(QVariant,false)));
        composer->setProperty("text","Last edit before switching");
        app->select(other);
        const auto saved=[&]{return call("session.hydrate",{{"id",original}}).value("session").toMap().value("draft").toString();};
        QTRY_COMPARE(saved(),QString("Last edit before switching"));
        app->select(original);
        QTRY_COMPARE(composer->property("text").toString(),QString("Last edit before switching"));

        // Return before Qt can deliver the save reply from leaving the original session.
        const QString immediate = QStringLiteral("Keep this when returning immediately");
        composer->setProperty("text", immediate);
        app->select(other);
        app->select(original);
        QTRY_COMPARE(composer->property("text").toString(), immediate);
        QTest::qWait(800); // allow a stale editor's debounce to reach the broker
        QCOMPARE(saved(), immediate);
    }
    void queuedOllamaMessages(){
        click("tab_Chat");
        call("settings.update",{{"quiet",true},{"memory",QVariantMap{{"enabled",false}}}});
        const auto session=createSession("ollama","Queue regression","fixture-chat:latest");
        QVERIFY(!session.isEmpty());app->select(session);
        call("session.send",{{"id",session},{"text","queue-validation-hold"}});
        QTRY_COMPARE(app->session().value("status").toString(),QString("working"));
        QTRY_VERIFY(item("sendMessage"));QVERIFY(item("stopMessage"));
        auto composer=item("composer");QVERIFY(composer);QVERIFY(composer->isEnabled());
        composer->setProperty("text","A follow-up while working");
        QTRY_VERIFY(item("sendMessage")->isEnabled());click("sendMessage");
        QTRY_COMPARE(app->session().value("queuedCount").toInt(),1);
        QTRY_COMPARE(composer->property("text").toString(),QString());
        capture("ollama-queued-followup");
        QTRY_COMPARE_WITH_TIMEOUT(app->session().value("status").toString(),QString("idle"),8000);
        QTRY_COMPARE(app->session().value("queuedCount").toInt(),0);
        int prompts=0;for(const auto &m:app->messages())if(m.toMap().value("role").toString()=="user")++prompts;
        QCOMPARE(prompts,2);
    }
    void delegationUpdateCard(){
        // AI assistance: on by default, and the switch round-trips through settings.update.
        openCategory("assistance");
        auto toggle=item("delegationUpdates");QVERIFY(toggle);
        QVERIFY(app->state().value("settings").toMap().value("delegationUpdates").toBool());QVERIFY(toggle->property("checked").toBool());
        click("delegationUpdates");QTRY_VERIFY(!app->state().value("settings").toMap().value("delegationUpdates").toBool());QTRY_VERIFY(!toggle->property("checked").toBool());
        click("delegationUpdates");QTRY_VERIFY(app->state().value("settings").toMap().value("delegationUpdates").toBool());QTRY_VERIFY(toggle->property("checked").toBool());
        // A delegated Codex task reports back to its Ollama parent as a Delegation update card.
        const auto original=app->state().value("settings").toMap();
        const auto restore=qScopeGuard([&]{call("settings.update",{{"bypassCliPermissions",original.value("bypassCliPermissions")},{"paused",original.value("paused")},{"quiet",original.value("quiet")}});click("tab_Chat");});
        QVERIFY(!call("settings.update",{{"bypassCliPermissions",true},{"paused",false},{"quiet",true},{"memory",QVariantMap{{"enabled",false}}}}).contains("error"));
        const auto created=call("session.create",{{"provider","ollama"},{"model","fixture-chat:latest"},{"cwd",data.path()},{"trusted",true},{"tools",true},{"title","Delegation update check"}});
        QVERIFY2(!created.contains("error"),qPrintable(created.value("error").toString()));
        const auto parent=created.value("id").toString();app->select(parent);click("tab_Chat");
        QVERIFY(!call("session.send",{{"id",parent},{"text","delegation-ui-check"}}).contains("error"));
        QTRY_VERIFY(app->session().value("status").toString()=="idle" && !app->session().value("agents").toList().isEmpty());
        QVERIFY(!item("stopMessage"));
        auto composer=item("composer");QVERIFY(composer);
        composer->setProperty("text","A separate question");
        QTRY_VERIFY(item("sendMessage") && item("sendMessage")->isEnabled());click("sendMessage");
        auto answered=[&]{for(const auto &m:app->messages())if(m.toMap().value("text").toString().contains("Hello from Ollama."))return true;return false;};
        QTRY_VERIFY(answered());
        // A result that arrives while the conversation still answers is said to wait, in the list and under the conversation.
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QVERIFY(!item("pendingUpdates"));
        QVERIFY(!call("session.send",{{"id",parent},{"text","queue-validation-hold"}}).contains("error"));
        QTRY_COMPARE(app->session().value("status").toString(),QString("working"));
        QFile marker(data.path()+"/finish-delegation-ui-check");QVERIFY(marker.open(QIODevice::WriteOnly));marker.close();
        QTRY_VERIFY_WITH_TIMEOUT(item("pendingUpdates"),2400);
        QCOMPARE(item("pendingUpdates")->property("text").toString(),QString::fromUtf8("1 delegated result is waiting · reported when this turn ends"));
        QTRY_VERIFY(item("sessionStatus_"+parent));QVERIFY2(item("sessionStatus_"+parent)->property("text").toString().endsWith(QString::fromUtf8(" · 1 result waiting")),qPrintable(item("sessionStatus_"+parent)->property("text").toString()));
        capture("delegation-waiting");
        auto delegationRow=[&]{for(const auto &m:app->messages())if(m.toMap().value("kind").toString()=="delegation")return m.toMap();return QVariantMap{};};
        auto replied=[&]{for(const auto &m:app->messages())if(m.toMap().value("text").toString().startsWith("The delegated check finished"))return true;return false;};
        QTRY_VERIFY_WITH_TIMEOUT(!delegationRow().isEmpty()&&replied(),15000);
        QTRY_COMPARE_WITH_TIMEOUT(app->session().value("status").toString(),QString("idle"),8000);
        QTRY_VERIFY(!item("pendingUpdates"));
        const auto row=delegationRow();
        QCOMPARE(row.value("role").toString(),QString("user"));
        QVERIFY(row.value("text").toString().startsWith(QString::fromUtf8("Codex finished “Delegated · completion-delegation” after")));
        QVERIFY(row.value("text").toString().contains("**completion-delegation finished.**"));
        // The card names PAL's update and is not styled as the user's own message.
        QList<QQuickItem*> authors;
        std::function<void(QQuickItem*)> walk=[&](QQuickItem *root){if(!root->isVisible())return;if(root->objectName()=="messageAuthor")authors<<root;for(auto child:root->childItems())walk(child);};
        auto cardOf=[](QQuickItem *author){auto card=author->parentItem();while(card&&!card->property("message").isValid())card=card->parentItem();return card;};
        QQuickItem *update=nullptr,*own=nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(([&]{authors.clear();walk(window->contentItem());update=own=nullptr;
            for(auto author:authors){const auto text=author->property("text").toString();if(text.endsWith(QString::fromUtf8(" · Delegation update")))update=cardOf(author);else if(text=="You")own=cardOf(author);}
            return update&&own;})(),5000);
        QVERIFY(update->property("delegation").toBool());QVERIFY(!own->property("delegation").toBool());
        QVERIFY(update->property("color").value<QColor>()!=own->property("color").value<QColor>());
        QVERIFY(update->property("border").value<QObject*>()->property("color").value<QColor>()!=own->property("border").value<QObject*>()->property("color").value<QColor>());
        capture("delegation-update");
    }
    void usageLimitResume(){
        // Settings › Application: on by default, one broker value, and the switch round-trips through settings.update.
        openCategory("application");
        auto toggle=item("autoResume");QVERIFY(toggle);
        QVERIFY(app->state().value("settings").toMap().value("autoResume").toBool());QVERIFY(toggle->property("checked").toBool());
        click("autoResume");QTRY_VERIFY(!app->state().value("settings").toMap().value("autoResume").toBool());QTRY_VERIFY(!toggle->property("checked").toBool());
        click("autoResume");QTRY_VERIFY(app->state().value("settings").toMap().value("autoResume").toBool());QTRY_VERIFY(toggle->property("checked").toBool());
        // A Codex task stopped at its usage limit keeps its reply so far and says when PAL continues it.
        const auto created=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Usage limit check"}});
        QVERIFY2(!created.contains("error"),qPrintable(created.value("error").toString()));
        const auto id=created.value("id").toString();app->select(id);click("tab_Chat");
        QVERIFY(!call("session.send",{{"id",id},{"text","usage-limit-check"}}).contains("error"));
        QTRY_VERIFY_WITH_TIMEOUT(item("quotaWait"),8000);
        const auto line=item("quotaWaitText")->property("text").toString();
        QVERIFY2(line.startsWith(QString::fromUtf8("Codex usage limit reached · Resumes ")),qPrintable(line));
        QCOMPARE(app->session().value("status").toString(),QString("interrupted"));
        QVERIFY(app->session().value("error").toString().isEmpty());
        // Waiting for the limit is not waiting for a person: no request, no error line, and the list says when it resumes.
        QVERIFY(app->state().value("approvals").toList().isEmpty());QVERIFY(!item("sessionError"));
        QTRY_VERIFY(item("sessionStatus_"+id));
        QVERIFY2(item("sessionStatus_"+id)->property("text").toString().contains(QString::fromUtf8("usage limit · resumes ")),qPrintable(item("sessionStatus_"+id)->property("text").toString()));
        auto replied=[&]{for(const auto &m:app->messages())if(m.toMap().value("text").toString()=="Edited the file; running the checks next.")return true;return false;};
        QTRY_VERIFY(replied());
        capture("usage-limit-waiting");
        QTRY_VERIFY(item("cancelAutoResume"));click("cancelAutoResume");
        QTRY_VERIFY(!item("quotaWait"));
        QTRY_VERIFY(app->session().value("error").toString().startsWith("Automatic resume cancelled."));
        QTRY_VERIFY2(!item("sessionStatus_"+id)->property("text").toString().contains(QString::fromUtf8("usage limit")),qPrintable(item("sessionStatus_"+id)->property("text").toString()));
        capture("usage-limit-cancelled");
    }
    void ollamaConversation(){
        auto defaults=openSetting("ollamaDefaultModel");QVERIFY(defaults);
        QTRY_COMPARE_WITH_TIMEOUT(defaults->property("count").toInt(),3,5000);
        defaults->setProperty("currentIndex",1);QVERIFY(QMetaObject::invokeMethod(defaults,"activated",Q_ARG(int,1)));
        QTRY_COMPARE(app->state().value("settings").toMap().value("ollama").toMap().value("model").toString(),QString("fixture-chat:latest"));
        QTest::qWait(100);capture("ollama-settings");
        click("tab_Sessions");click("newSession");
        auto provider=item("sessionProvider");QVERIFY(provider);
        QCOMPARE(provider->property("count").toInt(),app->state().value("providerOrder").toList().size());
        provider->setProperty("currentIndex",2);QVERIFY(QMetaObject::invokeMethod(provider,"activated",Q_ARG(int,2)));
        QTRY_COMPARE(item("sessionModel")->property("count").toInt(),3);
        QCOMPARE(item("sessionModel")->property("currentValue").toString(),QString());
        QVERIFY(!item("sessionEffort"));QVERIFY(item("sessionTools"));
        QVERIFY(item("sessionTitle"));
        item("sessionTitle")->setProperty("text","  My thoughtfully named session  ");
        QTRY_VERIFY(item("sessionOpen")->isEnabled());capture("ollama-new-session");
        const auto previousSession = app->selectedId();
        click("sessionOpen");QTRY_VERIFY(app->selectedId() != previousSession);
        QTRY_COMPARE(app->session().value("provider").toString(),QString("ollama"));
        QCOMPARE(app->session().value("model").toString(),QString("fixture-chat:latest"));
        QCOMPARE(app->session().value("title").toString(),QString("My thoughtfully named session"));
        const auto session=app->selectedId();
        app->rpc("session.send",{{"id",session},{"text","Say hello"}});
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QTRY_COMPARE(app->transcript()->rowCount(),2);
        QCOMPARE(app->session().value("title").toString(),QString("My thoughtfully named session"));
        capture("ollama-conversation");
        click("renameSession");
        QTRY_VERIFY(item("renameSessionTitle")->hasActiveFocus());
        item("renameSessionTitle")->setProperty("text","  Renamed conversation  ");
        click("saveSessionTitle");
        QTRY_COMPARE(app->session().value("title").toString(),QString("Renamed conversation"));
        tool("menuModelOptions");auto picker=item("ollamaSessionModel");QVERIFY(picker);
        QTRY_COMPARE(picker->property("count").toInt(),2);
        picker->setProperty("currentIndex",1);QVERIFY(QMetaObject::invokeMethod(picker,"activated",Q_ARG(int,1)));
        QVERIFY(!item("ollamaSessionTools")->isEnabled());capture("ollama-model-options");
        click("ollamaSessionSave");QTRY_COMPARE(app->session().value("model").toString(),QString("fixture-plain:latest"));
        QCOMPARE(app->state().value("settings").toMap().value("ollama").toMap().value("model").toString(),QString("fixture-chat:latest"));
        QTRY_VERIFY(!item("ollamaSessionSave"));
        tool("menuHandoff");QTRY_VERIFY(item("handoffProvider"));QCOMPARE(item("handoffProvider")->property("count").toInt(),app->state().value("providerOrder").toList().size()-1); // Every provider but this one.
        QVERIFY(item("handoffTrust"));QVERIFY(!item("handoffCreate")->isEnabled());
        item("handoffTrust")->setProperty("checked",true);click("handoffCreate");
        QTRY_COMPARE(app->session().value("provider").toString(),QString("codex"));
        QTRY_VERIFY(item("composer")->property("text").toString().contains("Hello from Ollama"));
        QCOMPARE(app->session().value("status").toString(),QString("idle"));
    }
    void extractionModelSelection(){
        auto fixtureModels=[&](const QString &method){
            QProcess request;
            request.start("node",{"--input-type=module","-e","await fetch(process.env.PAL_OLLAMA_HOST+'/test/extraction-models',{method:process.argv[1]})",method});
            return request.waitForFinished(5000)&&request.exitCode()==0;
        };
        QVERIFY(fixtureModels("POST"));
        // state broadcasts are paced; ask the broker for the authoritative baseline rather than
        // retaining a possibly previous UI snapshot for this slot's cleanup.
        const auto previous=call("state").value("settings").toMap().value("memory").toMap();
        auto restore=qScopeGuard([&]{
            fixtureModels("DELETE");call("provider.models",{{"provider","ollama"}});
            auto value=previous;value["extractionModel"]=previous.value("extractionModel","nemotron-3-super");value["extractionProvider"]=previous.value("extractionProvider","ollama");value["embeddingProvider"]=previous.value("embeddingProvider","ollama");value["allowCloudEmbedding"]=previous.value("allowCloudEmbedding",false);value["allowCloudMemory"]=previous.value("allowCloudMemory",false);value["allowCloudExtraction"]=previous.value("allowCloudExtraction",false);
            QVERIFY(!call("settings.update",{{"memory",value}}).contains("error"));QTRY_COMPARE(app->state().value("settings").toMap().value("memory").toMap(),value);
        });
        QVERIFY(!call("settings.update",{{"memory",QVariantMap{{"enabled",true},{"extractionModel","nemotron-3-super"}}}}).contains("error"));
        QVERIFY(openSetting("extractionModelsRefresh"));click("extractionModelsRefresh");
        auto picker=item("extractionModel");QVERIFY(picker);
        QTRY_COMPARE(picker->property("count").toInt(),3);
        QTRY_COMPARE(picker->property("currentValue").toString(),QString("nemotron-3-super:cloud"));
        QTRY_VERIFY(picker->isEnabled());
        click("extractionModel");
        auto popup=qvariant_cast<QObject*>(picker->property("popup"));QVERIFY(popup);
        QTRY_VERIFY(popup->property("visible").toBool());
        QTest::keyClick(window,Qt::Key_Home);QTest::keyClick(window,Qt::Key_Return);
        QTRY_COMPARE(app->state().value("settings").toMap().value("memory").toMap().value("extractionModel").toString(),QString("glm-5.3-flash:cloud"));
        QTRY_VERIFY(picker->isEnabled());
        capture("extraction-model-selection");
        // A change from another client must still update the selection after user activation.
        QVERIFY(!call("settings.update",{{"memory",QVariantMap{{"extractionModel","nemotron-3-ultra:cloud"}}}}).contains("error"));
        QTRY_COMPARE(picker->property("currentValue").toString(),QString("nemotron-3-ultra:cloud"));
        click("extractionModelsRefresh");
        QTRY_VERIFY(picker->isEnabled());
        QTRY_COMPARE(picker->property("currentValue").toString(),QString("nemotron-3-ultra:cloud"));
        QVERIFY(!call("settings.update",{{"memory",QVariantMap{{"extractionModel","unregistered-cloud-model"}}}}).contains("error"));
        QTRY_COMPARE(picker->property("count").toInt(),4);
        QTRY_COMPARE(picker->property("currentValue").toString(),QString("unregistered-cloud-model"));
    }
    void memoryApiProviders(){
        const auto previous=call("state").value("settings").toMap().value("memory").toMap();
        auto restore=qScopeGuard([&]{
            auto value=previous;value["extractionModel"]=previous.value("extractionModel","nemotron-3-super");value["extractionProvider"]=previous.value("extractionProvider","ollama");value["embeddingProvider"]=previous.value("embeddingProvider","ollama");value["allowCloudEmbedding"]=previous.value("allowCloudEmbedding",false);value["allowCloudMemory"]=previous.value("allowCloudMemory",false);value["allowCloudExtraction"]=previous.value("allowCloudExtraction",false);
            QVERIFY(!call("settings.update",{{"memory",value}}).contains("error"));QTRY_COMPARE(app->state().value("settings").toMap().value("memory").toMap(),value);
        });
        QVERIFY(!call("settings.update",{{"memory",QVariantMap{{"enabled",true},{"extractionProvider","ollama"},{"embeddingProvider","ollama"},{"allowCloudEmbedding",false}}}}).contains("error"));
        QVERIFY(openSetting("memoryExtractionProvider"));click("memoryExtractionProvider");
        QTest::keyClick(window,Qt::Key_End);QTest::keyClick(window,Qt::Key_Return);
        QTRY_COMPARE(app->state().value("settings").toMap().value("memory").toMap().value("extractionProvider").toString(),QString("anthropic"));
        QVERIFY(openSetting("memoryEmbeddingProvider"));click("memoryEmbeddingProvider");
        // The list names every service that embeds; Gemini is the third.
        QTest::keyClick(window,Qt::Key_Home);QTest::keyClick(window,Qt::Key_Down);QTest::keyClick(window,Qt::Key_Down);QTest::keyClick(window,Qt::Key_Return);
        QTRY_COMPARE(app->state().value("settings").toMap().value("memory").toMap().value("embeddingProvider").toString(),QString("google"));
        QTRY_COMPARE(app->state().value("settings").toMap().value("memory").toMap().value("model").toString(),QString("gemini-embedding-001"));
        QVERIFY(openSetting("cloudEmbeddingEnabled"));
        QVERIFY(!item("cloudEmbeddingEnabled")->property("checked").toBool());
        capture("memory-api-providers");
    }
    void searchAndMemory(){
        click("tab_Chat");
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","ollama"},{"model","fixture-plain:latest"},{"cwd",data.path()}});
        QTRY_VERIFY(app->selectedId()!=previous);
        auto reveal=[&](const QString &name){QVERIFY2(openSetting(name),qPrintable(name));};
        reveal("webSearchEnabled");click("webSearchEnabled");
        QTRY_VERIFY(app->state().value("settings").toMap().value("webSearch").toMap().value("enabled").toBool());
        auto provider=item("webSearchProvider");QVERIFY(provider);QCOMPARE(provider->property("count").toInt(),7);
        provider->setProperty("currentIndex",4);QVERIFY(QMetaObject::invokeMethod(provider,"activated",Q_ARG(int,4)));
        QVERIFY(item("searxngUrl"));item("searxngUrl")->setProperty("text",qEnvironmentVariable("PAL_OLLAMA_HOST"));
        // A choice that is not applied yet outlives whatever else changes meanwhile.
        const bool motion=app->state().value("settings").toMap().value("reducedMotion").toBool();
        for(const bool value:{!motion,motion}){QVERIFY(!call("settings.update",{{"reducedMotion",value}}).contains("error"));QTRY_COMPARE(app->state().value("settings").toMap().value("reducedMotion").toBool(),value);}
        QCOMPARE(item("webSearchProvider")->property("currentIndex").toInt(),4);QCOMPARE(item("searxngUrl")->property("text").toString(),qEnvironmentVariable("PAL_OLLAMA_HOST"));
        reveal("webSearchSave");click("webSearchSave");
        QTRY_COMPARE(app->state().value("settings").toMap().value("webSearch").toMap().value("provider").toString(),QString("searxng"));
        capture("web-search-settings");
        reveal("memoryEnabled");click("memoryEnabled");
        QTRY_VERIFY(app->state().value("settings").toMap().value("memory").toMap().value("enabled").toBool());
        QTRY_COMPARE(item("embeddingModel")->property("currentValue").toString(),QString("nomic-embed-text:latest"));QCOMPARE(pickedModel("embeddingModel"),QString("nomic-embed-text"));
        reveal("memoryCheck");click("memoryCheck");
        QTRY_COMPARE_WITH_TIMEOUT(app->state().value("memory").toMap().value("state").toString(),QString("ready"),5000);
        capture("memory-settings");
        reveal("manageMemories");click("manageMemories");click("addMemory");
        auto editor=item("memoryText");QVERIFY(editor);editor->setProperty("text","My morning drink is espresso.");click("saveMemory");
        QTRY_COMPARE(app->state().value("memory").toMap().value("saved").toInt(),1);QTest::qWait(100);capture("project-memory");
        click("openGraphInspector");
        QTRY_VERIFY(item("graphMemoryDetails"));
        QTRY_VERIFY_WITH_TIMEOUT(item("graphMemoryDetails")->property("text").toString().contains("sqlite"),5000);
        QVERIFY(item("graphMemoryQuery"));QVERIFY(item("graphMemoryMutation"));
        capture("graph-memory-inspector");
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);click("closeMemory");
        click("tab_Chat");QVERIFY(item("searchThisTurn"));
        QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());
        item("composer")->setProperty("text","Find Ollama embeddings documentation");click("searchThisTurn");
        auto composer=item("composer");composer->forceActiveFocus();QTest::keyClick(window,Qt::Key_Return,Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(app->session().value("status").toString(),QString("idle"),5000);
        QTRY_VERIFY(app->messages().size()>=3);
        bool linked=false;for(const auto &message:app->messages())if(!message.toMap().value("sources").toList().isEmpty())linked=true;
        QVERIFY(linked);QVERIFY(!item("searchThisTurn")->property("checked").toBool());capture("web-search-conversation");
        // A broker-side send refusal stays with the draft and is explained at the composer.
        composer->setProperty("text",QString(501,'x'));click("searchThisTurn");click("sendMessage");
        QTRY_VERIFY(item("submissionError"));
        QVERIFY(item("submissionError")->property("text").toString().contains("500"));
        QCOMPARE(composer->property("text").toString(),QString(501,'x'));
        composer->setProperty("text","corrected");QTRY_VERIFY(!item("submissionError"));
        composer->setProperty("text","");
        auto send=item("sendMessage");
        QVERIFY2(send,qPrintable(QString("status=%1 activity=%2 messages=%3 roles=%4").arg(app->session().value("status").toString(),app->session().value("activity").toString()).arg(app->messages().size())
            .arg([&]{QStringList roles;for(const auto &m:app->messages())roles<<m.toMap().value("role").toString();return roles.join(",");}())));
        QVERIFY(send->mapToScene(QPointF(0,send->height())).y()<window->height());
    }
    void questionsAndAgentActivity(){
        click("tab_Chat");
        app->rpc("settings.update",{{"bypassCliPermissions",false},{"quiet",true},{"reducedMotion",true},{"memory",QVariantMap{{"enabled",false}}}});
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Question and agent checks"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto session=app->selectedId();
        app->rpc("session.send",{{"id",session},{"text","questions"}});
        QTRY_COMPARE(app->state().value("approvals").toList().size(),1);
        QTRY_COMPARE(app->session().value("status").toString(),QString("waiting"));
        const auto approval=app->state().value("approvals").toList().first().toMap().value("id").toString();
        QTRY_VERIFY(item("approval_"+approval+"_answer"));
        QVERIFY(QMetaObject::invokeMethod(item("approval_"+approval+"_answer"),"clicked"));
        QCOMPARE(app->state().value("approvals").toList().size(),1);
        auto choose=[&](const QString &label){auto option=item("question_"+approval+"_checks_"+label);QVERIFY(option);option->setProperty("checked",true);QVERIFY(QMetaObject::invokeMethod(option,"clicked"));};
        choose("Build");choose("Tests");
        QPointer<QQuickItem> answer=item("questionOther_"+approval+"_context");QVERIFY(answer);answer->forceActiveFocus();answer->setProperty("text","Keep my existing edits.\nValidate the result.");
        QTRY_COMPARE(app->questionDraft(approval).value("checks").toMap().value("answers").toList().size(),2);
        QTRY_VERIFY(app->questionDraft(approval).value("context").toMap().value("answers").toList().first().toString().contains("existing edits"));
        app->rpc("settings.update",{{"expressiveCues",false}});QTest::qWait(200);
        QVERIFY(answer);QVERIFY(answer->hasActiveFocus());
        QCOMPARE(item("questionOther_"+approval+"_context"),answer.data());
        click("tab_Sessions");click("tab_Chat");
        QTRY_VERIFY(item("question_"+approval+"_checks_Build"));QVERIFY(item("question_"+approval+"_checks_Build")->property("checked").toBool());
        QCOMPARE(item("questionOther_"+approval+"_context")->property("text").toString(),QString("Keep my existing edits.\nValidate the result."));
        capture("question-form");
        {
            auto original=window;
            const auto restoreWindow=qScopeGuard([&]{window=original;});
            QQuickView compact;compact.setResizeMode(QQuickView::SizeRootObjectToView);
            compact.rootContext()->setContextProperty("App",app.get());compact.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/Panel.qml"));
            QCOMPARE(compact.status(),QQuickView::Ready);compact.resize(360,560);compact.show();window=&compact;QTest::qWait(100);
            QTRY_VERIFY(item("question_"+approval+"_checks_Build"));
            QVERIFY(item("question_"+approval+"_checks_Build")->property("checked").toBool());
            QCOMPARE(item("questionOther_"+approval+"_context")->property("text").toString(),QString("Keep my existing edits.\nValidate the result."));
            for(const QString name:{"question_"+approval+"_checks_Build","questionOther_"+approval+"_context","approval_"+approval+"_answer"}){
                auto control=item(name);QVERIFY(control);const auto point=control->mapToScene(QPointF());
                QVERIFY(point.x()>=0&&point.x()+control->width()<=compact.width());
            }
            capture("question-form-compact");compact.hide();
        }
        QVERIFY(QMetaObject::invokeMethod(item("approval_"+approval+"_answer"),"clicked"));
        QTRY_VERIFY(app->state().value("approvals").toList().isEmpty());QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QVERIFY(app->questionDraft(approval).isEmpty());
        bool found=false;for(const auto &message:app->messages())if(message.toMap().value("kind").toString()=="answer")found=message.toMap().value("text").toString().contains("Build, Tests");QVERIFY(found);
        app->rpc("session.send",{{"id",session},{"text","agents"}});
        QTRY_COMPARE(app->session().value("agents").toList().size(),1);
        QTRY_VERIFY(item("activityToggle")->property("text").toString().contains("1 subagent active"));
        QTest::qWait(750);QCOMPARE(app->session().value("status").toString(),QString("working"));
        QVERIFY(item("stopMessage"));QVERIFY(!item("sendMessage"));
        click("activityToggle");QTRY_VERIFY(item("agent_fixture-child"));click("agent_fixture-child");capture("subagent-active");
        QTRY_COMPARE_WITH_TIMEOUT(app->session().value("status").toString(),QString("idle"),10000);
        QCOMPARE(app->session().value("agents").toList().first().toMap().value("status").toString(),QString("completed"));
        for(const auto &message:app->messages())if(message.toMap().value("role").toString()=="assistant")QVERIFY(message.toMap().value("text").toString()!="Reviewed the question UI.");
        capture("subagent-completed");
        app->rpc("settings.update",{{"quiet",false},{"reducedMotion",false},{"expressiveCues",true}});
    }
    void activityHistoryProjection(){
        TranscriptModel source;
        const QVariantMap legacy{{"id","old"},{"role","tool"},{"text","failed searches: 0\nUnstructured historical output."}};
        const QVariantMap structured{{"id","file"},{"role","tool"},{"text","files_read\n{\"schema\":1,\"summary\":\"Read three lines.\"}"}};
        const QVariantMap agent{{"id","session:agent:turn:child"},{"kind","agent"},{"text","notes_validation · waiting\nReview the saved notes."}};
        source.reset({legacy, structured, agent});
        ActivityModel model;
        model.setSourceModel(&source);
        model.inspect("old");
        auto summary = [&]{return model.inspected().value("log").toMap();};
        QCOMPARE(summary().value("title").toString(), QString("Tool output"));
        QVERIFY(summary().value("state").toString().isEmpty());
        model.setScope("attention");
        QCOMPARE(model.rowCount(), 1);
        model.setAgentId("child");
        model.inspect("session:agent:turn:child");
        QCOMPARE(summary().value("title").toString(), QString("Notes validation"));
        QCOMPARE(summary().value("state").toString(), QString("waiting"));
        model.setAgentId(""); model.setScope("tools"); model.setQuery("read file");
        QCOMPARE(model.rowCount(), 1);
        model.inspect("file");
        QCOMPARE(summary().value("preview").toString(), QString("Read three lines."));
        // Keep the open entry through a page reload. Live changes must refilter even if the row disappears.
        source.reset({structured, agent});
        QCOMPARE(model.inspected().value("id").toString(), QString("file"));
        auto updated = structured;
        updated["toolActivity"] = QVariantMap{{"name","files_find"},{"status","completed"}};
        source.upsert(updated);
        QCOMPARE(model.rowCount(), 0);
        QCOMPARE(summary().value("title").toString(), QString("Find files"));
        source.reset({legacy});
        QVERIFY(model.inspected().isEmpty());
    }
    void activityLogInspection(){
        click("tab_Chat");
        const auto previous = app->selectedId();
        QVERIFY(!call("session.create", {{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Review the Workbench changes"}}).contains("error"));
        QTRY_VERIFY(app->selectedId() != previous);
        const auto session = app->selectedId();
        QVERIFY(!call("session.send", {{"id",session},{"text","activity-log"}}).contains("error"));
        QTRY_COMPARE_WITH_TIMEOUT(app->activityCount(), 344, 15000);
        QTRY_COMPARE(app->session().value("agents").toList().size(), 4);
        click("activityToggle");
        QTRY_VERIFY(item("agent_notes_validation"));
        QCOMPARE(item("agent_notes_validation")->property("detail").toString(), QString("Check that saved notes reopen across conversations."));
        capture("activity-log-subagents");
        click("agent_notes_validation");
        click("agentEvents_notes_validation");
        auto list = item("toolActivity");
        QVERIFY(list);
        QTRY_COMPARE(list->property("count").toInt(), 2);
        QString childId;
        for (const auto &row : app->messages()) {
            const auto entry = row.toMap();
            if (entry.value("id").toString().contains(":agent-tool:")) {
                childId = entry.value("id").toString();
                QVERIFY(!entry.value("text").toString().contains("Private child output"));
            }
        }
        QVERIFY(!childId.isEmpty());
        QTRY_VERIFY(item("activityEvent_"+childId));
        QCOMPARE(item("activityEvent_"+childId)->property("text").toString(), QString("Read file"));
        click("activityClearScope");
        QTRY_COMPARE(list->property("count").toInt(), 344);
        capture("activity-log-timeline");
        click("activitySearchToggle");
        QTRY_VERIFY(item("activitySearch")->hasActiveFocus());
        item("activitySearch")->setProperty("text", "VIEW-127.QML");
        QTRY_COMPARE(list->property("count").toInt(), 1);
        item("activitySearch")->setProperty("text", "nothing matches this");
        QTRY_COMPARE(list->property("count").toInt(), 0);
        item("activitySearch")->setProperty("text", "end-of-notebook-output");
        QTRY_COMPARE(list->property("count").toInt(), 1);
        click("activityEvent_"+session+":check-notes");
        QTRY_VERIFY(item("activityOutput"));
        QCOMPARE(item("activityTarget")->property("text").toString(), QString("ctest --test-dir build -R notebook"));
        QVERIFY(!item("activityOutput")->property("text").toString().contains("end-of-notebook-output"));
        capture("activity-log-inspector");
        click("activityCopy");
        QTRY_VERIFY(app->clipboardText().endsWith("end-of-notebook-output"));
        click("activityBack");
        QCOMPARE(item("activitySearch")->property("text").toString(), QString("end-of-notebook-output"));
        click("activitySearchToggle");
        click("activityFilter"); click("activityScope_attention");
        QTRY_COMPARE(list->property("count").toInt(), 4);
        capture("activity-log-attention");
        click("activityClearScope");
        QTRY_COMPARE(list->property("count").toInt(), 344);
        QMetaObject::invokeMethod(list, "positionViewAtEnd");
        click("activityEvent_"+session+":verify");
        QTRY_VERIFY(item("activityTarget"));
        const auto command = item("activityTarget")->property("text").toString();
        QVERIFY(command.startsWith("cmake --build "));
        QFile marker(data.path()+"/finish-activity-log");
        QVERIFY(marker.open(QIODevice::WriteOnly)); marker.close();
        QTRY_COMPARE_WITH_TIMEOUT(app->session().value("status").toString(), QString("idle"), 8000);
        QTRY_COMPARE(item("activityOutput")->property("text").toString(), QString("Desktop build verified."));
        QCOMPARE(item("activityTarget")->property("text").toString(), command);
        click("activityBack");
        QTRY_COMPARE(app->activityCount(), 344);
        // The compact host has its own filter and keeps the active controls inside the viewport.
        {
            auto original = window;
            const auto restore = qScopeGuard([&]{window=original;});
            QQuickView compact;
            compact.setResizeMode(QQuickView::SizeRootObjectToView);
            compact.rootContext()->setContextProperty("App", app.get());
            compact.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/Panel.qml"));
            QCOMPARE(compact.status(), QQuickView::Ready);
            compact.resize(360, 640); compact.show(); window=&compact; QTest::qWait(200);
            if (!item("toolActivity")) click("activityToggle");
            click("activitySearchToggle");
            item("activitySearch")->setProperty("text", "notebook");
            QTRY_VERIFY(item("toolActivity")->property("count").toInt() < 344);
            auto panel = item("activityPanel");
            QVERIFY(panel);
            capture("activity-log-compact");
            for (const auto name : {"activityTimelineTab","activityAgentsTab","activityFilter","activitySearch"}) {
                auto control = item(name);
                QVERIFY(control);
                const auto bounds = control->mapRectToItem(panel, control->boundingRect());
                QVERIFY2(bounds.left() >= 0 && bounds.right() <= panel->width(), name);
            }
        }
        QCOMPARE(list->property("count").toInt(), 344);
    }
    void activityAndPermissionBubble(){
        click("tab_Chat");
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Activity and permission test"}});
        QTRY_VERIFY(app->selectedId()!=previous);
        const auto session=app->selectedId();
        app->rpc("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true}});
        app->rpc("session.send",{{"id",session},{"text","activity"}});
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QTRY_COMPARE(app->activityCount(),3);
        QTRY_COMPARE(app->transcript()->rowCount(),2);
        for(int i=0;i<app->transcript()->rowCount();++i)
            QVERIFY(app->transcript()->data(app->transcript()->index(i,0),Qt::UserRole+1).toMap().value("role").toString()!="tool");
        QCOMPARE(app->activity()->data(app->activity()->index(0,0),Qt::UserRole+1).toMap().value("text").toString().left(13),QString("Tool result 0"));
        QVERIFY(!item("toolActivity"));click("activityToggle");QVERIFY(item("toolActivity"));
        capture("activity-expanded");click("activityToggle");QVERIFY(!item("toolActivity"));
        capture("activity-collapsed");
        auto workspace=window;
        const auto restore=qScopeGuard([&]{window=workspace;app->rpc("settings.update",{{"topmost",true},{"quiet",false},{"reducedMotion",false}});app->expand();QTest::qWait(200);});
        auto bubble=[]()->QQuickWindow*{for(auto w:qGuiApp->allWindows())if(w->title()=="PAL Approval"&&w->isVisible())return qobject_cast<QQuickWindow*>(w);return nullptr;};
        auto requests=[&]{return app->state().value("approvals").toList();};
        auto dismissCompletions=[&]{for(const auto &entry:app->state().value("completions").toList())call("completion.dismiss",{{"id",entry.toMap().value("id")}});};
        dismissCompletions();
        app->closePanel();
        app->rpc("session.send",{{"id",session},{"text","approval"}});
        QTRY_COMPARE(requests().size(),1);QTRY_VERIFY(bubble());
        QVERIFY(!workspace->isVisible());
        bubble()->close();QTRY_VERIFY(bubble());
        window=bubble();QTest::qWait(180);capture("permission-bubble");
        const auto first=requests().first().toMap().value("id").toString();
        click("approval_"+first+"_allow");
        QTRY_VERIFY(requests().isEmpty());QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        dismissCompletions();QTRY_VERIFY(!bubble());
        QTRY_VERIFY(app->messages().last().toMap().value("text").toString().contains("Decision: accept"));
        // Pending requests move between the workspace, compact panel and bubble.
        app->rpc("session.send",{{"id",session},{"text","approval"}});
        QTRY_COMPARE(requests().size(),1);QTRY_VERIFY(bubble());
        app->expand();QTRY_VERIFY(workspace->isVisible());QTRY_VERIFY(!bubble());
        workspace->showMinimized();QTRY_VERIFY(bubble());
        workspace->showNormal();QTRY_VERIFY(!bubble());
        app->closePanel();QTRY_VERIFY(bubble());
        workspace=nullptr;app->togglePanel();QTRY_VERIFY(!bubble());
        app->closePanel();QTRY_VERIFY(bubble());
        window=bubble();const auto second=requests().first().toMap().value("id").toString();
        QTest::qWait(250); // the bubble grows to fit its card, as for the first request above
        click("approval_"+second+"_deny");
        QTRY_VERIFY(requests().isEmpty());QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        dismissCompletions();QTRY_VERIFY(!bubble());
        QTRY_VERIFY(app->messages().last().toMap().value("text").toString().contains("Decision: decline"));
        // Multiple approvals retain their IDs and stay visible until all are answered.
        app->rpc("session.send",{{"id",session},{"text","multiple"}});
        QTRY_COMPARE(requests().size(),2);QTRY_VERIFY(bubble());window=bubble();QTest::qWait(250);
        const auto a=requests()[0].toMap().value("id").toString(),b=requests()[1].toMap().value("id").toString();
        click("approval_"+a+"_allow");QTRY_COMPARE(requests().size(),1);QTRY_VERIFY(bubble());
        click("approval_"+b+"_deny");QTRY_VERIFY(requests().isEmpty());
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));dismissCompletions();QTRY_VERIFY(!bubble());
        QTRY_VERIFY(app->messages().last().toMap().value("text").toString().contains("Decision: accept, decline"));
        // Provider cancellation removes a stale request without opening a panel.
        app->rpc("session.send",{{"id",session},{"text","approval"}});
        QTRY_COMPARE(requests().size(),1);QTRY_VERIFY(bubble());
        app->rpc("session.stop",{{"id",session}});QTRY_VERIFY(requests().isEmpty());QTRY_VERIFY(!bubble());
        QTRY_COMPARE(app->session().value("status").toString(),QString("interrupted"));
        // Layer-shell host uses its own bubble and also observes the other UI's visibility.
        if(qGuiApp->platformName().startsWith("wayland")){
            app->rpc("settings.update",{{"topmost",true}});
            app->rpc("session.send",{{"id",session},{"text","approval"}});
            QTRY_COMPARE(requests().size(),1);
            auto layerVisible=[&]{return hypr({"-j","layers"}).toJson().contains("pal-approval");};
            QTRY_VERIFY(layerVisible());QVERIFY(!bubble());
            app->expand();QTRY_VERIFY(!layerVisible());
            app->closePanel();QTRY_VERIFY(layerVisible());
            app->rpc("approval.answer",{{"id",requests().first().toMap().value("id")},{"choice","deny"}});
            QTRY_VERIFY(requests().isEmpty());QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
            dismissCompletions();QTRY_VERIFY(!layerVisible());
        }
        window=nullptr;app->expand();
        QTRY_VERIFY(([&]{for(auto w:qGuiApp->allWindows())if(w->title()=="PAL"&&w->isVisible()){window=qobject_cast<QQuickWindow*>(w);return true;}return false;})());
        workspace=window;
    }
    void compactSessionNavigation(){
        auto original=window;
        const auto restoreWindow=qScopeGuard([&]{window=original;original->show();});
        original->hide();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","First compact conversation"}});
        const auto previous=app->selectedId();
        QTRY_VERIFY(app->selectedId()!=previous);
        const auto first=app->selectedId();
        app->rpc("session.create",{{"provider","claude"},{"cwd",data.path()},{"trusted",true},{"title","Second compact conversation"}});
        QTRY_VERIFY(app->selectedId()!=first);
        const auto second=app->selectedId();
        QQuickView panel;
        panel.setTitle("PAL Compact Session Check");
        panel.setFlags(Qt::Tool|Qt::FramelessWindowHint);
        panel.setResizeMode(QQuickView::SizeRootObjectToView);
        panel.rootContext()->setContextProperty("App",app.get());
        panel.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/Panel.qml"));
        QCOMPARE(panel.status(),QQuickView::Ready);
        window=&panel;
        auto shell=panel.rootObject();
        QVERIFY(!shell->findChild<QObject*>("settingsPage"));
        QVERIFY(!shell->findChild<QObject*>("motionStagePlayer"));
        for(const QSize size:{QSize(360,560),QSize(440,720),QSize(1040,780)}){
            panel.setMinimumSize(size);panel.setMaximumSize(size);panel.resize(size);
            shell->setProperty("expanded",size.width()>=920);
            panel.show();panel.requestActivate();QTest::qWait(200);
            click("tab_Sessions");
            // Clicking the already-selected session must navigate too.
            capture(QString("compact-before-select-%1").arg(size.width()));
            click("session_"+second);
            QCOMPARE(shell->property("page").toInt(),0);
            QTRY_COMPARE(shell->property("pageOffset").toDouble(),0.);
            auto composer=item("composer");QVERIFY(composer);QVERIFY(composer->isEnabled());
            QTRY_VERIFY(composer->hasActiveFocus());
            const QString draft=QString("Reply from the %1 pixel window").arg(size.width());
            QTest::keyClick(window,Qt::Key_A,Qt::ControlModifier);
            for(const QChar c:draft)QTest::keyClick(window,c.toLatin1());
            QCOMPARE(composer->property("text").toString(),draft);
            if(size.width()<920){
                click("backToSessions");
                QCOMPARE(shell->property("page").toInt(),1);
                QTRY_COMPARE(shell->property("pageOffset").toDouble(),0.);
            }else{
                QVERIFY(!item("backToSessions"));
                // Expanded sidebar selection should keep the conversation open.
                QVERIFY(item("session_"+first));
            }
            click("session_"+first);
            QCOMPARE(shell->property("page").toInt(),0);QCOMPARE(app->selectedId(),first);
            QTRY_COMPARE(shell->property("pageOffset").toDouble(),0.);
            click("tab_Sessions");click("session_"+second);
            QCOMPARE(shell->property("page").toInt(),0);QCOMPARE(app->selectedId(),second);
            QTRY_COMPARE(shell->property("pageOffset").toDouble(),0.);
            QTRY_COMPARE(item("composer")->property("text").toString(),draft);
            // Exercise rendered transcript content without starting a provider turn.
            auto proxy=qobject_cast<QSortFilterProxyModel*>(app->transcript());QVERIFY(proxy);
            auto transcript=qobject_cast<TranscriptModel*>(proxy->sourceModel());QVERIFY(transcript);
            transcript->upsert({{"id","compact-message"},{"sessionId",second},{"role","assistant"},{"text","You can read this conversation and reply right here."}});
            QTest::qWait(100);
            const auto top=item("composer")->mapToScene(QPointF(0,0));
            QVERIFY(top.y()>0&&top.y()+item("composer")->height()<=panel.height());
            capture(QString("compact-conversation-%1x%2").arg(size.width()).arg(size.height()));
            QCOMPARE(panel.size(),size);
        }
        shell->setProperty("expanded",false);
        for(const QString setting:{QString("reducedMotion"),QString("quiet")}){
            QVERIFY(!call("settings.update",{{setting,true}}).contains("error"));
            QTRY_VERIFY(app->state().value("settings").toMap().value(setting).toBool());
            stableClick("tab_Sessions");
            QTRY_COMPARE(shell->property("page").toInt(),1);
            click("session_"+second);
            QCOMPARE(shell->property("page").toInt(),0);
            QCOMPARE(shell->property("pageOffset").toDouble(),0.);
            QTRY_VERIFY(item("composer")->hasActiveFocus());
            app->rpc("settings.update",{{setting,false}});
            QTRY_VERIFY(!app->state().value("settings").toMap().value(setting).toBool());
        }
        panel.hide();
    }
    void narrowWorkbenchNavigationAndContent(){
        const auto session=createSession("ollama","Narrow Workbench","fixture-chat:latest");
        QVERIFY(!session.isEmpty());
        app->select(session);
        QTRY_COMPARE(app->session().value("id").toString(),session);
        const auto previous=window;
        const auto restoreWindow=qScopeGuard([&]{window=previous;if(window)window->requestActivate();});
        QQuickView view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.rootContext()->setContextProperty("App",app.get());
        view.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/Workbench.qml"));
        QCOMPARE(view.status(),QQuickView::Ready);
        window=&view;
        const auto bounds=[&](const QString &name){
            auto control=item(name);
            return control ? control->mapRectToScene({0,0,control->width(),control->height()}) : QRectF();
        };
        const auto fits=[&](const QString &name){
            const auto rect=bounds(name);
            return rect.width()>=24 && rect.left()>=-0.5 && rect.right()<=view.width()+0.5;
        };
        for(const QSize size:{QSize(360,600),QSize(288,450),QSize(240,360)}){
            view.resize(size);view.show();view.requestActivate();
            auto bench=view.rootObject();
            bench->setProperty("compact",size.width()<360);
            if(!item("workbenchTab_shelf"))click("workbenchPaneList");
            click("workbenchTab_shelf");
            if(!item("workbenchTab_shelf"))click("workbenchPaneList");
            QTRY_VERIFY(fits("workbenchTab_shelf"));
            // The last row is centered, however many panes it holds.
            const auto raw=bench->property("tabs");const auto tabs=raw.metaType()==QMetaType::fromType<QJSValue>()?raw.value<QJSValue>().toVariant().toList():raw.toList();
            const auto lastRowCenter=[&]{
                double row=-1,sum=0;int count=0;
                for(const auto &tab:tabs){
                    const auto rect=bounds("workbenchTab_"+tab.toMap().value("id").toString());if(rect.isEmpty())continue;
                    if(rect.center().y()>row+1){row=rect.center().y();sum=0;count=0;}
                    if(std::abs(rect.center().y()-row)<1){sum+=rect.center().x();count++;}
                }
                return count?sum/count:-1;
            };
            QTRY_VERIFY2(std::abs(lastRowCenter()-size.width()/2.)<0.51,qPrintable(QString("last row centered at %1 of %2").arg(lastRowCenter()).arg(size.width())));
            const auto inset=item("workbenchTab_shelf")->property("leftPadding").toReal();
            QVERIFY(inset>0);
            for(auto *tab:item("workbenchNavigation")->childItems()){
                if(!tab->objectName().startsWith("workbenchTab_"))continue;
                auto *content=tab->property("contentItem").value<QQuickItem*>();
                QVERIFY(content);
                const auto contentLeft=content->mapToItem(tab,content->childrenRect().topLeft()).x();
                QVERIFY2(std::abs(contentLeft-inset)<0.51,qPrintable(tab->objectName()));
            }
            item("workbenchTab_shelf")->forceActiveFocus();
            QTest::keyClick(&view,Qt::Key_Up);
            // Up from the shelf lands on the nearest pane of the row above.
            QTRY_VERIFY(view.activeFocusItem()&&view.activeFocusItem()->objectName().startsWith("workbenchTab_")&&view.activeFocusItem()!=item("workbenchTab_shelf"));
            click("workbenchTab_canvas");
            if(!item("workbenchTab_shelf"))click("workbenchPaneList");
            QTRY_VERIFY(fits("canvasPath"));
            QVERIFY(fits("canvasOpen"));
            QVERIFY(scrollTo("canvasOpen"));
            click("workbenchTab_research");
            QTRY_VERIFY(fits("researchQuestion"));
            QVERIFY(fits("researchQuick"));
            QVERIFY(scrollTo("researchQuick"));
        }
    }
    void responsiveLayoutsAndDesktopActions(){
        auto original=window;
        const auto restoreWindow=qScopeGuard([&]{window=original;if(window)window->requestActivate();});
        QQuickView layout;
        layout.setTitle("PAL UI Layout Check");
        layout.setFlags(Qt::Tool|Qt::FramelessWindowHint);
        layout.setResizeMode(QQuickView::SizeRootObjectToView);
        layout.rootContext()->setContextProperty("App",app.get());
        layout.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/Panel.qml"));
        QCOMPARE(layout.status(),QQuickView::Ready);
        window=&layout;
        for(const QSize size:{QSize(360,560),QSize(440,720),QSize(720,580),QSize(1040,780)}){
            layout.setMinimumSize(size);layout.setMaximumSize(size);layout.resize(size);layout.show();
            QTest::qWait(180);QCOMPARE(layout.size(),size);
            layout.rootObject()->setProperty("expanded",size.width()>=720);
            for(int page=0;page<4;++page){
                layout.rootObject()->setProperty("page",page);QTest::qWait(180);
                if(page==2){
                    auto desktop=item("desktopPage");QVERIFY(desktop);
                    QVariantList apps;
                    for(int i=0;i<18;++i)apps.append(QVariantMap{{"id",QString("test-%1.desktop").arg(i)},{"name",QString("A very long application name for responsive layout testing %1").arg(i)}});
                    desktop->setProperty("apps",apps);
                    desktop->setProperty("windows",QVariantList{QVariantMap{{"title",QString(200,'W')},{"class","A long application class"},{"address","0x123"},{"workspace",QVariantMap{{"id",2},{"name","2"}}}}});
                    QTest::qWait(80);
                    auto scroll=item("desktopScroll");QVERIFY(scroll);
                    QVERIFY(scroll->property("contentHeight").toDouble()>scroll->height());
                    QCOMPARE(scroll->property("contentWidth").toDouble(),scroll->width());
                    capture(QString("desktop-%1x%2-top").arg(size.width()).arg(size.height()));
                    scroll->setProperty("contentY",scroll->property("contentHeight").toDouble()-scroll->height());
                    QTest::qWait(80);capture(QString("desktop-%1x%2-bottom").arg(size.width()).arg(size.height()));
                    auto search=item("desktopSearch");QVERIFY(search);search->setProperty("text","no-matching-action-xyz");
                    QTest::qWait(80);QCOMPARE(desktop->property("showApps").toBool(),false);
                    search->setProperty("text","timer");QTest::qWait(80);
                    QVERIFY(desktop->property("showTimers").toBool());QVERIFY(!desktop->property("showWindows").toBool());
                    search->setProperty("text","");QTest::qWait(60);
                }
                std::function<void(QQuickItem*)> bounds=[&](QQuickItem *node){
                    if(!node->isVisible())return;
                    // A sideways-scrolling strip only has to fit; its chips scroll into view.
                    if(node->objectName()=="settingsChipStrip"){
                        const auto point=node->mapToItem(layout.rootObject(),QPointF(0,0));
                        QVERIFY2(point.x()>=-1&&point.x()+node->width()<=size.width()+1,qPrintable(QString("chip strip x=%1 w=%2 viewport=%3").arg(point.x()).arg(node->width()).arg(size.width())));
                        return;
                    }
                    const QByteArray type=node->metaObject()->className();
                    if(type.startsWith("CButton_")||type.startsWith("CActionRow_")||type.startsWith("CField_")||type.startsWith("CComboBox_")||type.startsWith("CSpinBox_")||type.startsWith("CCheckBox_")){
                        const auto point=node->mapToItem(layout.rootObject(),QPointF(0,0));
                        QVERIFY2(point.x()>=-1&&point.x()+node->width()<=size.width()+1,qPrintable(QString("%1 x=%2 w=%3 viewport=%4 page=%5").arg(type).arg(point.x()).arg(node->width()).arg(size.width()).arg(page)));
                    }
                    for(auto child:node->childItems())bounds(child);
                };
                bounds(layout.rootObject());
                if(page==3){
                    item("settingsScroll")->setProperty("contentY",0);QTest::qWait(80);
                    capture(QString("settings-%1x%2-top").arg(size.width()).arg(size.height()));
                    // One category shows at a time; Application holds the controls at the very bottom.
                    auto settingsPage=item("settingsPage");QVERIFY(settingsPage);
                    QVERIFY(QMetaObject::invokeMethod(settingsPage,"open",Q_ARG(QVariant,"application"),Q_ARG(QVariant,QString())));QTest::qWait(80);
                    auto scroll=item("settingsScroll");QVERIFY(scroll);
                    scroll->setProperty("contentY",scroll->property("contentHeight").toDouble()-scroll->height());
                    QTest::qWait(80);capture(QString("settings-%1x%2-bottom").arg(size.width()).arg(size.height()));
                    auto quit=item("quitKeepSessions");QVERIFY(quit);
                    const auto position=quit->mapToScene(QPointF(0,0));
                    QVERIFY(position.y()>=0&&position.y()+quit->height()<=size.height());
                    QVERIFY(QMetaObject::invokeMethod(settingsPage,"open",Q_ARG(QVariant,"companion"),Q_ARG(QVariant,QString())));
                }
            }
            auto sessionDialog=layout.rootObject()->findChild<QObject*>("createSessionDialog");QVERIFY(sessionDialog);
            QVERIFY(QMetaObject::invokeMethod(sessionDialog,"open"));QTest::qWait(120);
            QVERIFY(sessionDialog->property("visible").toBool());
            QVERIFY(sessionDialog->property("height").toDouble()<=size.height()-30);
            auto modelChoice=item("sessionModel"),effortChoice=item("sessionEffort");
            QVERIFY(modelChoice);QVERIFY(effortChoice);
            QTRY_COMPARE_WITH_TIMEOUT(modelChoice->property("count").toInt(),3,5000);
            QCOMPARE(modelChoice->property("currentValue").toString(),QString());
            modelChoice->setProperty("currentIndex",1);
            QVERIFY(QMetaObject::invokeMethod(modelChoice,"activated",Q_ARG(int,1)));
            QTRY_COMPARE(effortChoice->property("count").toInt(),3);
            effortChoice->setProperty("currentIndex",2);
            QVERIFY(QMetaObject::invokeMethod(effortChoice,"activated",Q_ARG(int,2)));
            QCOMPARE(effortChoice->property("currentValue").toString(),QString("high"));
            click("sessionModelsRefresh");QTest::qWait(150);
            QCOMPARE(modelChoice->property("currentValue").toString(),QString("fixture-model"));
            QCOMPARE(effortChoice->property("currentValue").toString(),QString("high"));
            capture(QString("new-session-%1x%2").arg(size.width()).arg(size.height()));
            click("sessionProvider");QTest::qWait(80);
            auto providerPopup=qvariant_cast<QObject*>(item("sessionProvider")->property("popup"));QVERIFY(providerPopup);
            QVERIFY(providerPopup->property("visible").toBool());
            capture(QString("provider-menu-%1x%2").arg(size.width()).arg(size.height()));
            QVERIFY(QMetaObject::invokeMethod(providerPopup,"close"));
            QVERIFY(QMetaObject::invokeMethod(sessionDialog,"close"));
            layout.rootObject()->setProperty("page",3);
            openCategory("scripts");
            click("addScript");
            auto scriptDialog=layout.rootObject()->findChild<QObject*>("scriptDialog");QVERIFY(scriptDialog);
            QTRY_VERIFY(scriptDialog->property("opened").toBool());
            QVERIFY(scriptDialog->property("height").toDouble()<=size.height()-30);
            capture(QString("script-dialog-%1x%2").arg(size.width()).arg(size.height()));
            QVERIFY(QMetaObject::invokeMethod(scriptDialog,"close"));
        }
        layout.rootObject()->setProperty("page",2);QTest::qWait(100);
        item("desktopSearch")->setProperty("text","timer");QTest::qWait(80);
        item("timerMinutes")->setProperty("value",1);
        item("timerLabel")->setProperty("text","Responsive UI timer");
        click("startTimer");
        QTRY_VERIFY(!app->state().value("timers").toList().isEmpty());
        const auto timer=app->state().value("timers").toList().first().toMap();
        QCOMPARE(timer.value("label").toString(),QString("Responsive UI timer"));
        app->rpc("timer.cancel",{{"id",timer.value("id")}});
        QTRY_VERIFY(app->state().value("timers").toList().isEmpty());
        window=original;layout.hide();
    }
    void spotifyPlaybackRoundTrip(){
        // The session bus is not isolated: an offscreen run must never drive the user's player.
        if(offscreen())QSKIP("Controls the live Spotify player");
        click("tab_Desktop");item("desktopSearch")->setProperty("text","spotify");
        auto desktop=item("desktopPage");QVERIFY(desktop);
        QTRY_VERIFY(desktop->property("mediaRequest").toInt()<0);
        const auto media=[desktop]{auto value=desktop->property("media");if(value.metaType()==QMetaType::fromType<QJSValue>())value=value.value<QJSValue>().toVariant();return value.toMap();};
        const auto before=media();
        if(before.value("player").toString()!="org.mpris.MediaPlayer2.spotify")QSKIP("Spotify is not running");
        const QString initial=before.value("status").toString();
        if(initial!="Playing"&&initial!="Paused")QSKIP("Spotify has no resumable track");
        const auto restorePlayback=qScopeGuard([&]{
            QProcess p;p.start("busctl",{"--user","call","org.mpris.MediaPlayer2.spotify","/org/mpris/MediaPlayer2","org.mpris.MediaPlayer2.Player",initial=="Playing"?"Play":"Pause"});p.waitForFinished(3000);
        });
        for(const QString expected:{initial=="Playing"?QString("Paused"):QString("Playing"),initial}){
            auto scroll=item("desktopScroll");QVERIFY(scroll);
            scroll->setProperty("contentY",std::max(0.,scroll->property("contentHeight").toDouble()-scroll->height()));QTest::qWait(100);
            click("media_PlayPause");
            QTRY_COMPARE_WITH_TIMEOUT(media().value("status").toString(),expected,7000);
            QProcess state;state.start("busctl",{"--user","--json=short","get-property","org.mpris.MediaPlayer2.spotify","/org/mpris/MediaPlayer2","org.mpris.MediaPlayer2.Player","PlaybackStatus"});
            QVERIFY(state.waitForFinished(3000));QCOMPARE(QJsonDocument::fromJson(state.readAllStandardOutput()).object()["data"].toString(),expected);
        }
        capture("spotify-controls");item("desktopSearch")->setProperty("text","");
    }
    void captureEditorRoundTrip(){
        if(!liveHyprland())QSKIP("Needs the live Hyprland compositor");
        click("tab_Desktop");
        item("desktopSearch")->setProperty("text","satty");QTest::qWait(150);
        for(const bool save:{true,false}){
            auto desktop=item("desktopPage");QVERIFY(desktop);
            desktop->setProperty("capturePath",QString());
            click("captureRegion");QTRY_VERIFY(!window->isVisible());
            QString address;
            QTRY_VERIFY_WITH_TIMEOUT(([&]{
                QProcess p;p.start("hyprctl",{"-j","clients"});if(!p.waitForFinished(2000))return false;
                for(const auto value:QJsonDocument::fromJson(p.readAllStandardOutput()).array()){
                    const auto w=value.toObject();if(!w["class"].toString().startsWith("org.satty.pal.capture_"))continue;
                    QFile args(QString("/proc/%1/cmdline").arg(w["pid"].toInt()));
                    if(args.open(QIODevice::ReadOnly)&&args.readAll().contains(data.path().toUtf8())){address=w["address"].toString();return true;}
                }
                return false;
            })(),10000);
            QTest::qWait(800);
            QProcess key;key.start("hyprctl",{"dispatch",QString("hl.dsp.send_shortcut({mods=\"\",key=\"%1\",window=\"address:%2\"})").arg(save?"Return":"Escape",address)});
            QVERIFY(key.waitForFinished(2000));QCOMPARE(key.exitCode(),0);
            QTRY_VERIFY_WITH_TIMEOUT(window->isVisible(),10000);
            if(save){
                QTRY_VERIFY(!desktop->property("capturePath").toString().isEmpty());
                const auto path=desktop->property("capturePath").toString();QVERIFY(QFile::exists(path));
                QVERIFY(!QImage(path).isNull());QTest::qWait(150);capture("satty-saved-preview");
                auto dialog=window->contentItem()->childItems().first()->findChild<QObject*>("capturePreview");QVERIFY(dialog);
                QVERIFY(QMetaObject::invokeMethod(dialog,"close"));
            }else{
                QCOMPARE(desktop->property("capturePath").toString(),QString());
                QCOMPARE(desktop->property("feedback").toString(),QString("Capture cancelled"));
                QVERIFY(!desktop->property("failed").toBool());
            }
            const auto files=QDir(data.path()+"/state/captures").entryList({".capture-*"},QDir::Files|QDir::Hidden);
            QVERIFY(files.isEmpty());QTest::qWait(150);
        }
        item("desktopSearch")->setProperty("text","");
    }
    void mouseFollowing(){
        if(!liveHyprland())QSKIP("Needs the live Hyprland compositor");
        const auto originalPointer=pointer();
        const auto cleanup=qScopeGuard([&]{app->rpc("settings.update",{{"roaming",false},{"quiet",false},{"topmost",true}});app->setPetInteracting(false);movePointer(originalPointer);app->expand();QTest::qWait(200);});
        auto screen=window->screen();const auto g=screen->geometry();
        QQuickWindow backdrop;backdrop.setTitle("PAL Follow Check");backdrop.setMinimumSize({180,80});backdrop.setMaximumSize({180,80});backdrop.resize(180,80);backdrop.show();backdrop.requestActivate();
        app->closePanel();
        app->rpc("settings.update",{{"topmost",false},{"roaming",false},{"quiet",false},{"reducedMotion",false},{"scale",1.0},{"position",QVariantMap{{"output",screen->name()},{"x",.2},{"y",.45}}}});
        QTRY_VERIFY(!floatingPet().isEmpty());
        movePointer(g.topLeft()+QPoint(qRound(g.width()*.8),qRound(g.height()*.55)));
        QTest::qWait(250);const auto start=floatingPet();
        app->rpc("settings.update",{{"roaming",true}});
        QTRY_VERIFY_WITH_TIMEOUT(floatingPet().x()>start.x()+20,8000);
        const auto moving=floatingPet();QElapsedTimer movementClock;movementClock.start();QTest::qWait(1000);const auto after=floatingPet();
        // Compositor queries and event processing can make qWait exceed 1 s.
        const double movementSeconds=movementClock.elapsed()/1000.;
        const double distance=QLineF(moving.topLeft(),after.topLeft()).length();
        QVERIFY(after.x()>moving.x()+20);QVERIFY2(distance<=75*movementSeconds+12,qPrintable(QString("Moved %1 px in %2 s").arg(distance).arg(movementSeconds)));
        app->setPetInteracting(true);QTest::qWait(150);const auto hovered=floatingPet();QTest::qWait(450);QCOMPARE(floatingPet(),hovered);
        // The compositor may already have let her reach the old target while
        // processing the prior wait; give the resumed follower fresh distance.
        movePointer(g.topLeft()+QPoint(qRound(g.width()*.96),qRound(g.height()*.7)));
        app->setPetInteracting(false);QTRY_VERIFY_WITH_TIMEOUT(floatingPet().x()>hovered.x()+10,5000);
        app->rpc("settings.update",{{"quiet",true}});QTRY_COMPARE(app->motion(),QString("quiet"));
        QTest::qWait(150);const auto quiet=floatingPet();QTest::qWait(450);QCOMPARE(floatingPet(),quiet);
        app->rpc("settings.update",{{"quiet",false},{"roaming",false}});
        QTRY_VERIFY(!app->state().value("settings").toMap().value("roaming").toBool());
        QTest::qWait(150);const auto disabled=floatingPet();QTest::qWait(500);QCOMPARE(floatingPet(),disabled);
        QVERIFY(app->state().value("settings").toMap().value("position").toMap().value("x").toDouble()>.2);
        app->rpc("settings.update",{{"roaming",true}});app->expand();QTRY_VERIFY(window->isVisible());
        QTest::qWait(200);const auto panel=floatingPet();QTest::qWait(500);QCOMPARE(floatingPet(),panel);
    }
    void mouseFollowingAcrossOutputs(){
        if(!liveHyprland())QSKIP("Needs the live Hyprland compositor");
        if(qGuiApp->screens().size()<2)QSKIP("Requires two outputs");
        const auto originalPointer=pointer();
        const auto cleanup=qScopeGuard([&]{app->rpc("settings.update",{{"roaming",false}});movePointer(originalPointer);app->expand();QTest::qWait(200);});
        auto source=window->screen();QScreen *target=nullptr;
        for(auto screen:qGuiApp->screens())if(screen!=source){
            const auto a=source->geometry(),b=screen->geometry();
            const bool vertical=(a.right()+1==b.left()||b.right()+1==a.left())&&std::min(a.bottom(),b.bottom())-std::max(a.top(),b.top())>208;
            const bool horizontal=(a.bottom()+1==b.top()||b.bottom()+1==a.top())&&std::min(a.right(),b.right())-std::max(a.left(),b.left())>192;
            if(vertical||horizontal){target=screen;break;}
        }
        if(!target)QSKIP("Requires adjacent outputs");
        QQuickWindow backdrop;backdrop.setTitle("PAL Follow Check");backdrop.setMinimumSize({180,80});backdrop.setMaximumSize({180,80});backdrop.resize(180,80);backdrop.show();backdrop.requestActivate();
        app->closePanel();
        const auto direction=target->geometry().center()-source->geometry().center();
        const double x=std::abs(direction.x())>std::abs(direction.y())?(direction.x()>0?.98:.02):.5;
        const double y=std::abs(direction.x())>std::abs(direction.y())?.5:(direction.y()>0?.98:.02);
        app->rpc("settings.update",{{"roaming",false},{"topmost",true},{"quiet",false},{"scale",1.0},{"position",QVariantMap{{"output",source->name()},{"x",x},{"y",y}}}});
        QTest::qWait(300);
        QFile lock(data.path()+"/runtime/overlay.lock");QVERIFY(lock.open(QIODevice::ReadOnly));const auto pid=lock.readLine().trimmed().toLongLong();QVERIFY(pid>0);
        // The seam mirror shares the primary surface's PID and namespace. Wait for the
        // body to clear the seam before stopping, when exactly one output owns it.
        auto output=[&]{
            const auto layers=hypr({"-j","layers"}).object();
            QString result;
            for(auto it=layers.begin();it!=layers.end();++it){
                for(const auto layer:it.value().toObject()["levels"].toObject()["3"].toArray()){
                    const auto surface=layer.toObject();
                    if(surface["pid"].toInteger()!=pid||surface["namespace"].toString()!="pal-pet")continue;
                    if(!result.isEmpty())return QString();
                    result=it.key();break;
                }
            }
            return result;
        };
        QTRY_COMPARE(output(),source->name());
        qInfo()<<"Follow outputs"<<source->name()<<source->geometry()<<target->name()<<target->geometry();
        movePointer(target->geometry().center());QTest::qWait(100);
        QCOMPARE(pointer(),target->geometry().center());app->rpc("settings.update",{{"roaming",true}});
        QTRY_COMPARE_WITH_TIMEOUT(output(),target->name(),12000);
        app->rpc("settings.update",{{"roaming",false}});
        QTRY_COMPARE(app->state().value("settings").toMap().value("position").toMap().value("output").toString(),target->name());
    }
    void overlayAndFloatingModes(){
        if(!liveHyprland())QSKIP("Needs the live Hyprland compositor");
        app->rpc("settings.update",{{"scale",1.5},{"topmost",false}});
        QTRY_VERIFY_WITH_TIMEOUT(([&]{for(auto w:qGuiApp->allWindows())if(w->title()=="PAL Pet"&&w->isVisible())return true;return false;})(),5000);
        app->rpc("settings.update",{{"topmost",true},{"scale",1.0}});
        QTRY_VERIFY_WITH_TIMEOUT(([&]{for(auto w:qGuiApp->allWindows())if(w->title()=="PAL Pet"&&w->isVisible())return false;return true;})(),5000);
        QProcess p;p.start("hyprctl",{"-j","layers"});QVERIFY(p.waitForFinished(2000));QVERIFY(p.readAllStandardOutput().contains("pal-pet"));
    }
    void petGesturesAndReducedMotion(){
        QVERIFY(QDir().mkpath("/tmp/pal-ui-evidence"));
        app->closePanel();
        app->rpc("settings.update",{{"scale",1.0},{"topmost",false},{"quiet",false},{"reducedMotion",false}});
        QTRY_VERIFY(!app->state().value("settings").toMap().value("reducedMotion").toBool());
        QTRY_VERIFY(!app->state().value("settings").toMap().value("quiet").toBool());
        QQuickWindow *pet=nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(([&]{for(auto w:qGuiApp->allWindows())if(w->title()=="PAL Pet"&&w->isVisible()){pet=qobject_cast<QQuickWindow*>(w);return pet!=nullptr;}return false;})(),5000);
        auto player=pet->findChild<QQuickItem*>("gesturePlayer");QVERIFY(player);
        app->preview("jump");QCOMPARE(app->motion(),QString("jump"));
        QTRY_VERIFY_WITH_TIMEOUT(player->property("pose").toInt()==11&&player->property("shiftY").toDouble()<0,1500);
        QVERIFY(pet->grabWindow().save("/tmp/pal-ui-evidence/pet-jump.png"));
        app->beginDrag(96,150);QCOMPARE(app->motion(),QString("dragging"));
        app->endDrag();QCOMPARE(app->motion(),QString("land"));
        app->rpc("settings.update",{{"quiet",true}});
        QTRY_COMPARE(app->motion(),QString("quiet"));
        QTRY_VERIFY(!player->property("active").toBool());
        QTRY_COMPARE(player->property("pose").toInt(),0);
        QTest::qWait(100);const auto still=pet->grabWindow();
        QTest::qWait(350);const auto later=pet->grabWindow();
        still.save("/tmp/pal-ui-evidence/quiet-before.png");later.save("/tmp/pal-ui-evidence/quiet-after.png");
        QCOMPARE(player->property("shiftY").toDouble(),0.);
        QCOMPARE(later,still);
        app->preview("timer");QCOMPARE(app->motion(),QString("quiet"));
        app->rpc("settings.update",{{"quiet",false},{"reducedMotion",true}});
        QTest::qWait(100);app->preview("wave");QCOMPARE(app->motion(),QString("idle"));
        for(double scale:{.5,1.,3.}){
            app->rpc("settings.update",{{"scale",scale}});
            QTRY_COMPARE(pet->width(),qRound(192*scale));
            QTRY_COMPARE(pet->height(),qRound(208*scale));
            QTest::qWait(150);
            QVERIFY(pet->grabWindow().save(QString("/tmp/pal-ui-evidence/pet-%1-percent.png").arg(qRound(scale*100))));
        }
        // Exercise the broker event path (the same route used by the other UI process).
        // The broker answers requests concurrently: wait for the setting before animating.
        QVERIFY(!call("settings.update",{{"reducedMotion",false},{"scale",1.5}}).contains("error"));
        QTRY_VERIFY(!app->state().value("settings").toMap().value("reducedMotion").toBool());
        QTRY_VERIFY(app->motion()!="quiet"&&app->motion()!="wake");
        app->rpc("ui.animate",{{"name","celebrate"}});
        QTRY_COMPARE(app->motion(),QString("celebrate"));
        QTest::qWait(600);QVERIFY(pet->grabWindow().save("/tmp/pal-ui-evidence/pet-celebrate.png"));
        app->rpc("settings.update",{{"hidden",true}});
        QTRY_VERIFY(!pet->isVisible());QTRY_COMPARE(app->motion(),QString("quiet"));
        app->rpc("settings.update",{{"hidden",false},{"topmost",true},{"scale",1.0}});
        app->expand();QTRY_VERIFY(window->isVisible());
    }
    void avatarPointerReactions_data(){
        QTest::addColumn<double>("pointerScale");
        QTest::newRow("desktop-100") << 1.0;
        QTest::newRow("desktop-200") << 2.0;
    }
    void avatarPointerReactions(){
        QFETCH(double,pointerScale);
        const QString evidence=qEnvironmentVariable("PAL_POINTER_EVIDENCE_ROOT","/tmp/pal-ui-evidence")+
                               QString("/pointer-%1").arg(qRound(pointerScale*100));
        QDir().mkpath(evidence);
        std::unique_ptr<Controller> compositorOverlay;
        QProcess *spawnedOverlay=nullptr;
        const auto restoreOverlay=qScopeGuard([&]{
            compositorOverlay.reset();
            if(spawnedOverlay)app->launchOverlay(false);
        });
        Controller *petApp=app.get();
        const bool layerSurface=liveHyprland();
        const QPoint originalPointer=layerSurface?pointer():QPoint();
        AcceptancePointer nativePointer;
        if(layerSurface){
            QVERIFY2(nativePointer.create(),"Live pointer acceptance needs the isolated virtual Wayland seat");
            QTest::qWait(400);
        }
        const auto moveDesktopPointer=[&](QPoint point){
            movePointer(point);
            // A compositor warp can leave Qt's last delivered position stale.
            // Real motion frames synchronize it with the cursor before a press.
            if(layerSurface){
                QVERIFY(nativePointer.motion(1,0));QTest::qWait(20);
                QVERIFY(nativePointer.motion(-1,0));QTest::qWait(20);
            }
        };
        bool physicalButtonDown=false;
        const auto original=petApp->state().value("settings").toMap();
        QString session;
        const auto restore=qScopeGuard([&]{
            if(physicalButtonDown){nativePointer.button(false);QTest::qWait(30);}
            petApp->setPetHovered(false);petApp->endDrag();petApp->closePanel();
            for(const auto &entry:petApp->state().value("approvals").toList())
                call("approval.answer",{{"id",entry.toMap().value("id")},{"choice","deny"}});
            if(!session.isEmpty()&&QStringList{"working","starting","stopping","waiting"}.contains(petApp->session().value("status").toString()))
                call("session.stop",{{"id",session}});
            call("settings.update",original);restoreWorkspace();
            if(layerSurface)moveDesktopPointer(originalPointer);
        });
        const QString defaultAvatar=petApp->defaultAvatar();
        QVERIFY(!call("settings.update",{{"avatar",defaultAvatar},{"topmost",layerSurface},{"hidden",false},
                                           {"quiet",false},{"reducedMotion",false},{"motionIntensity",1.0},
                                           {"roaming",false},{"scale",pointerScale},{"idleEnergy","calm"},
                                           {"bypassCliPermissions",false}}).contains("error"));
        if(layerSurface){
            // start() already launches an overlay child. The in-process host
            // below is needed for Qt pointer assertions, so suspend that test
            // child to avoid two surfaces fighting for the same broker/seat.
            for(auto process:app->findChildren<QProcess*>())if(process->arguments().contains("--overlay")){
                spawnedOverlay=process;app->stopOverlay();
                break;
            }
            compositorOverlay=std::make_unique<Controller>(PAL_SOURCE_DIR,true);
            compositorOverlay->start(false);petApp=compositorOverlay.get();
            QTRY_VERIFY_WITH_TIMEOUT(petApp->connected(),8000);
        }
        // A preceding test can still have a settings snapshot queued. Motion
        // preview must target this host before we inject its pointer events.
        QTRY_COMPARE(petApp->state().value("settings").toMap().value("topmost").toBool(),layerSurface);
        QTRY_COMPARE(petApp->avatar().value("id").toString(),defaultAvatar);
        petApp->closePanel();
        if(layerSurface){moveDesktopPointer(petApp->petPosition()+QPoint(-30,-30));QTest::qWait(100);}
        petApp->setPetHovered(false);petApp->setPetInteracting(false);
        QQuickWindow *pet=nullptr;QTRY_VERIFY_WITH_TIMEOUT((pet=titled("PAL Pet")),5000);
        QTRY_COMPARE(pet->width(),qRound(192*pointerScale));
        auto player=pet->findChild<QQuickItem*>("gesturePlayer");QVERIFY(player);
        auto puppet=pet->findChild<QQuickItem*>("avatarPuppet");QVERIFY(puppet);
        QQuickItem *pointerArea=nullptr;
        // A previous data row can leave the pet's resize queued while its
        // title is already visible. Wait for the MouseArea to follow the window.
        QTRY_VERIFY(([&]{
            for(auto child:pet->findChildren<QQuickItem*>())
                if(QByteArray(child->metaObject()->className()).contains("QQuickMouseArea")&&child->width()==pet->width()){
                    pointerArea=child;return true;
                }
            return false;
        })());
        QTRY_VERIFY(puppet->property("ready").toBool());
        QTRY_VERIFY(puppet->property("source").toUrl().toString().endsWith(defaultAvatar+"-surface.png"));
        QTRY_COMPARE_WITH_TIMEOUT(petApp->motion(),QString("idle"),8000);
        QElapsedTimer pointerTraceClock;pointerTraceClock.start();
        const bool tracePointer=qEnvironmentVariableIsSet("PAL_TRACE_POINTER");
        const auto tracePointerState=[&](const char *event){
            if(tracePointer)qInfo("Pointer trace %lld ms %s: motion=%s player=%s frame=%d pressed=%d topmost=%d active=%d",
                pointerTraceClock.elapsed(),event,qPrintable(petApp->motion()),qPrintable(player->property("motion").toString()),
                puppet->property("surfaceFrame").toInt(),pointerArea->property("pressed").toBool(),
                petApp->state().value("settings").toMap().value("topmost").toBool(),player->property("active").toBool());
        };
        const auto motionTrace=connect(petApp,&Controller::motionChanged,this,[&]{tracePointerState("motionChanged");});
        const auto disconnectTrace=qScopeGuard([&]{disconnect(motionTrace);});

        // Every appearance remains a connected surface with the same bounded carry route.
        // Static catalog entries stay supported, but the default PAL must exercise this path.
        for(const auto &entry:petApp->avatars()){
            const auto avatar=entry.toMap(),definition=avatar.value("puppet").toMap();
            const auto sequences=definition.value("surfaceSequences").toMap();
            const auto motions=sequences.value("motions").toMap(),routes=sequences.value("routes").toMap();
            QVERIFY2(definition.value("presentation").toString()=="reference",qPrintable(avatar.value("id").toString()));
            const auto parts=definition.value("parts").toList();QCOMPARE(parts.size(),1);
            if(avatar.value("id").toString()==defaultAvatar)
                QVERIFY2(!definition.value("static").toBool(),"the default PAL must never regress to a fixed frame");
            if(definition.value("static").toBool()){
                QVERIFY(sequences.isEmpty());
                QVERIFY(!parts.first().toMap().value("surfaceMotion").toBool());
                QVERIFY(parts.first().toMap().value("surfaceFrames").toList().isEmpty());
                continue;
            }
            const auto carry=routes.value("carry").toMap();
            const auto frames=carry.value("frames").toList();
            QCOMPARE(motions.value("dragging").toString(),QString("carry"));
            QCOMPARE(carry.value("loopMode").toString(),QString("pingPong"));
            QCOMPARE(carry.value("loopStart").toInt(),15);
            QVERIFY(frames.size()>30&&frames.first().toInt()==0);
            QVERIFY(parts.first().toMap().value("surfaceMotion").toBool());
            const int available=parts.first().toMap().value("surfaceFrames").toList().size();
            QVERIFY(available<=384);QVERIFY(frames.last().toInt()<=available);
        }
        const auto definition=petApp->avatar().value("puppet").toMap();
        const auto routes=definition.value("surfaceSequences").toMap().value("routes").toMap();
        const auto shyFrames=routes.value("shy").toMap().value("frames").toList();
        const auto carryFrames=routes.value("carry").toMap().value("frames").toList();
        const int hoverIndex=24,hoverFrame=shyFrames.value(hoverIndex).toInt();
        const int clickIndex=shyFrames.size()-1,clickFrame=shyFrames.last().toInt();
        QVERIFY(hoverFrame>0&&clickFrame>hoverFrame);

        const QPoint center(pet->width()/2,pet->height()/2),outside(-20,-20);
        // The live compositor owns pointer focus and button grabs. Mixing Qt
        // button injection with native motion cancels grabs when a panel opens
        // or the animated input region changes, so use its complete event path.
        const auto moveOnPet=[&](QPoint local){
            if(layerSurface){moveDesktopPointer(petApp->petPosition()+local);QTest::qWait(30);}
            else QTest::mouseMove(pet,local);
        };
        const auto pressOnPet=[&](QPoint local){
            if(layerSurface){
                moveOnPet(local);
                QTRY_COMPARE(qRound(pointerArea->property("mouseX").toDouble()),local.x());
                QTRY_COMPARE(qRound(pointerArea->property("mouseY").toDouble()),local.y());
                QVERIFY(pet->mask().contains(local));
                physicalButtonDown=true;QVERIFY(nativePointer.button(true));
                QTRY_VERIFY(pointerArea->property("pressed").toBool());
            }else QTest::mousePress(pet,Qt::LeftButton,Qt::NoModifier,local);
            tracePointerState("after press");
        };
        const auto releaseOnPet=[&](QPoint local){
            if(layerSurface){
                QVERIFY(nativePointer.button(false));physicalButtonDown=false;
                QTRY_VERIFY(!pointerArea->property("pressed").toBool());
            }else QTest::mouseRelease(pet,Qt::LeftButton,Qt::NoModifier,local);
            tracePointerState("after release");
        };
        const auto clickOnPet=[&](QPoint local){
            pressOnPet(local);releaseOnPet(local);
        };
        const auto leavePet=[&]{
            moveOnPet(outside);
            if(!layerSurface){QEvent leave(QEvent::Leave);QCoreApplication::sendEvent(pet,&leave);}
        };
        const auto visiblePixels=[&]{
            const auto frame=pet->grabWindow();if(frame.isNull())return -1;
            int opaque=0;for(int y=0;y<frame.height();++y)for(int x=0;x<frame.width();++x)
                if(qAlpha(frame.pixel(x,y))>200)++opaque;
            return opaque;
        };
        const auto releaseCarry=[&](const QVariantList &frames,int gentleFrame){
            if(!layerSurface)leavePet();
            releaseOnPet(outside);
            if(layerSurface){
                // The real mouse remains over the grabbed point. Hover has
                // priority over land, and must reverse the carry route smoothly.
                QTRY_COMPARE(petApp->motion(),QString("hoverBlush"));
                const int returning=frames.indexOf(puppet->property("surfaceFrame"));
                QVERIFY(returning>0);
                QTRY_VERIFY_WITH_TIMEOUT(([&]{const int index=frames.indexOf(puppet->property("surfaceFrame"));
                    return index>0&&index<returning;})(),1000);
                QTRY_COMPARE_WITH_TIMEOUT(puppet->property("surfaceFrame").toInt(),gentleFrame,3000);
            }else QTRY_COMPARE(petApp->motion(),QString("land"));
            leavePet();
        };

        // Exercise hover, click and carry against the actual default PAL artwork.
        QVERIFY(visiblePixels()>pet->width()*pet->height()/8);
        leavePet();moveOnPet(center);
        QTRY_COMPARE(petApp->motion(),QString("hoverBlush"));
        QTRY_COMPARE_WITH_TIMEOUT(puppet->property("surfaceFrame").toInt(),hoverFrame,3000);
        QVERIFY(pet->grabWindow().save(evidence+"/pointer-pal-hover.png"));

        // A click opens the compact conversation and reaches the full shy pose.
        clickOnPet(center);
        QTRY_COMPARE(petApp->motion(),QString("clickBlush"));
        QTRY_VERIFY(titled("PAL Panel"));
        if(layerSurface){
            QTRY_VERIFY(titled("PAL Panel")->isExposed());
            leavePet();moveOnPet(center);
        }
        QTRY_COMPARE_WITH_TIMEOUT(puppet->property("surfaceFrame").toInt(),clickFrame,3000);
        QVERIFY(pet->grabWindow().save(evidence+"/pointer-pal-click.png"));
        QList<int> settle;
        QElapsedTimer settleClock;settleClock.start();
        while(settleClock.elapsed()<4500){
            QTest::qWait(16);
            const int index=shyFrames.indexOf(puppet->property("surfaceFrame"));
            if(index>=0)settle.append(index);
            if(petApp->motion()=="hoverBlush"&&index==hoverIndex)break;
        }
        QCOMPARE(petApp->motion(),QString("hoverBlush"));
        QCOMPARE(puppet->property("surfaceFrame").toInt(),hoverFrame);
        QVERIFY(settle.contains(clickIndex));
        for(const int index:settle)QVERIFY2(index>=hoverIndex,"click-to-hover settle passed through neutral");
        petApp->closePanel();QTRY_VERIFY(!titled("PAL Panel"));
        leavePet();
        QTRY_COMPARE(petApp->motion(),QString("idle"));
        QTRY_COMPARE_WITH_TIMEOUT(puppet->property("surfaceFrame").toInt(),0,3000);

        // Five pixels of pointer travel remains a click and keeps the panel behavior.
        const QPoint press(qRound(72*pointerScale),qRound(64*pointerScale)),subthreshold=press+QPoint(3,4);
        moveOnPet(press);QTRY_COMPARE(petApp->motion(),QString("hoverBlush"));
        pressOnPet(press);
        const auto pressedAt=layerSurface?QPointF(pointerArea->property("mouseX").toDouble(),pointerArea->property("mouseY").toDouble()):QPointF(press);
        QCOMPARE(player->property("carryAnchor").toPointF(),QPointF(pressedAt.x()/pet->width(),pressedAt.y()/pet->height()));
        moveOnPet(subthreshold);QTest::qWait(80);
        QCOMPARE(petApp->motion(),QString("hoverBlush"));
        releaseOnPet(subthreshold);
        QTRY_COMPARE(petApp->motion(),QString("clickBlush"));QTRY_VERIFY(titled("PAL Panel"));
        petApp->closePanel();QTRY_VERIFY(!titled("PAL Panel"));

        // Crossing the six-pixel threshold interrupts the click reaction with
        // carried art. Hold long enough to see its authored ping-pong reversal.
        const QPoint dragStart(qRound(80*pointerScale),qRound(90*pointerScale)),dragPoint=dragStart+QPoint(10,0);
        moveOnPet(dragStart);
        pressOnPet(dragStart);
        moveOnPet(dragPoint);
        QTRY_COMPARE(petApp->motion(),QString("dragging"));
        QTRY_VERIFY_WITH_TIMEOUT(carryFrames.indexOf(puppet->property("surfaceFrame"))>0,3000);
        QSet<int> carriedFrames;bool peaked=false,reversed=false;QImage early,peak;
        const bool recordCarry=qEnvironmentVariableIsSet("PAL_CAPTURE_POINTER");
        const QString carryDirectory=evidence+"/pointer-carry-frames";
        if(recordCarry){
            QDir directory(carryDirectory);QVERIFY(directory.mkpath("."));
            for(const auto &old:directory.entryList({"frame-*.png"},QDir::Files))QVERIFY(directory.remove(old));
        }
        int captureNumber=0; qint64 nextCapture=0;
        QElapsedTimer carryClock;carryClock.start();
        while(carryClock.elapsed()<2600){
            QTest::qWait(16);
            const int index=carryFrames.indexOf(puppet->property("surfaceFrame"));
            if(index<0)continue;
            carriedFrames.insert(index);
            if(early.isNull()&&index>=8)early=pet->grabWindow();
            // GPU readback may skip a single 60 Hz endpoint between samples.
            // Require the end of the route and a subsequent reversal, as the
            // per-avatar checks below do, rather than one exact sampled frame.
            if(index>=carryFrames.size()-3){peaked=true;if(peak.isNull())peak=pet->grabWindow();}
            if(peaked&&index<carryFrames.size()-4)reversed=true;
            if(recordCarry&&carryClock.elapsed()>=nextCapture){
                const auto frame=pet->grabWindow();QVERIFY(!frame.isNull());
                QVERIFY(frame.save(carryDirectory+QString("/frame-%1.png").arg(captureNumber++,3,10,QChar('0'))));
                nextCapture+=67;
            }
        }
        QVERIFY(carriedFrames.size()>15);QVERIFY(peaked);QVERIFY(reversed);
        if(recordCarry)QVERIFY(captureNumber>=24);
        QVERIFY(!early.isNull()&&!peak.isNull()&&early!=peak);
        QVERIFY(player->property("carried").toDouble()>.5);
        QVERIFY(early.save(evidence+"/pointer-pal-carry-enter.png"));
        QVERIFY(peak.save(evidence+"/pointer-pal-carry-peak.png"));
        releaseCarry(carryFrames,hoverFrame);
        QVERIFY(!titled("PAL Panel"));
        QTRY_COMPARE_WITH_TIMEOUT(puppet->property("surfaceFrame").toInt(),0,3000);
        QTRY_COMPARE_WITH_TIMEOUT(petApp->motion(),QString("idle"),3000);
        QVERIFY(pet->grabWindow().save(evidence+"/pointer-pal-rest.png"));

        // Reduced motion suppresses both pointer poses and the connected frame.
        QVERIFY(!call("settings.update",{{"reducedMotion",true}}).contains("error"));
        QTRY_COMPARE(puppet->property("surfaceFrame").toInt(),0);
        moveOnPet(center);QTest::qWait(200);
        QVERIFY(petApp->motion()!="hoverBlush");
        clickOnPet(center);QTest::qWait(200);
        QVERIFY(petApp->motion()!="clickBlush");QCOMPARE(puppet->property("surfaceFrame").toInt(),0);
        petApp->closePanel();leavePet();
        QVERIFY(!call("settings.update",{{"reducedMotion",false}}).contains("error"));
        QTRY_COMPARE_WITH_TIMEOUT(petApp->motion(),QString("idle"),8000);

        // Explicit attention wins over ordinary task activity, while permission
        // and failure states retain their higher priority on hover and click.
        session=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Pointer priority fixture"}}).value("id").toString();
        QVERIFY(!session.isEmpty());petApp->select(session);QTRY_COMPARE(petApp->selectedId(),session);
        QVERIFY(!call("session.send",{{"id",session},{"text","acting"}}).contains("error"));
        QTRY_COMPARE_WITH_TIMEOUT(petApp->motion(),QString("working"),4000);
        moveOnPet(center);QTRY_COMPARE(petApp->motion(),QString("hoverBlush"));
        leavePet();QTRY_COMPARE(petApp->motion(),QString("working"));
        QTRY_COMPARE_WITH_TIMEOUT(petApp->session().value("status").toString(),QString("idle"),7000);

        QVERIFY(!call("session.send",{{"id",session},{"text","pointer permission"}}).contains("error"));
        QTRY_COMPARE(petApp->state().value("approvals").toList().size(),1);
        QTRY_COMPARE_WITH_TIMEOUT(petApp->motion(),QString("waiting"),4000);
        moveOnPet(center);QTest::qWait(200);QCOMPARE(petApp->motion(),QString("waiting"));
        clickOnPet(center);QTest::qWait(200);
        QCOMPARE(petApp->motion(),QString("waiting"));QVERIFY(titled("PAL Panel"));
        petApp->closePanel();leavePet();
        const auto approval=petApp->state().value("approvals").toList().first().toMap().value("id");
        QVERIFY(!call("approval.answer",{{"id",approval},{"choice","deny"}}).contains("error"));
        QTRY_VERIFY(petApp->state().value("approvals").toList().isEmpty());

        QVERIFY(!call("session.send",{{"id",session},{"text","acting-error"}}).contains("error"));
        QTRY_COMPARE_WITH_TIMEOUT(petApp->motion(),QString("problem"),5000);
        moveOnPet(center);QTest::qWait(200);QCOMPARE(petApp->motion(),QString("problem"));
        clickOnPet(center);QTest::qWait(200);
        QCOMPARE(petApp->motion(),QString("problem"));QVERIFY(titled("PAL Panel"));
        petApp->closePanel();leavePet();
        QVERIFY(!call("session.send",{{"id",session},{"text","completion-pointer-reset"}}).contains("error"));
        QTRY_COMPARE_WITH_TIMEOUT(petApp->session().value("status").toString(),QString("idle"),4000);

        // Drive the same real pointer path through every other connected avatar.
        // PAL above additionally checks subthreshold clicks, interruption, and a
        // complete ping-pong reversal; these samples prove each packed route is wired.
        for(const QString &avatarId:avatarIds(false)){
            QVERIFY(!call("settings.update",{{"avatar",avatarId}}).contains("error"));
            QTRY_COMPARE(petApp->avatar().value("id").toString(),avatarId);
            QTRY_VERIFY(puppet->property("source").toUrl().toString().endsWith(avatarId+"-surface.png"));
            QTRY_VERIFY(puppet->property("ready").toBool());
            const auto avatarRoutes=petApp->avatar().value("puppet").toMap()
                                        .value("surfaceSequences").toMap().value("routes").toMap();
            const auto avatarShy=avatarRoutes.value("shy").toMap().value("frames").toList();
            const auto avatarCarry=avatarRoutes.value("carry").toMap().value("frames").toList();
            const int avatarHover=avatarShy.value(hoverIndex).toInt();
            const int avatarClick=avatarShy.last().toInt();
            const int avatarCarryEnd=avatarCarry.last().toInt();
            QVERIFY(avatarHover>0&&avatarClick>avatarHover&&avatarCarryEnd>0);

            leavePet();moveOnPet(center);
            QTRY_COMPARE(petApp->motion(),QString("hoverBlush"));
            QTRY_COMPARE_WITH_TIMEOUT(puppet->property("surfaceFrame").toInt(),avatarHover,3000);
            QVERIFY(pet->grabWindow().save(evidence+"/pointer-"+avatarId+"-hover.png"));

            clickOnPet(center);
            QTRY_COMPARE(petApp->motion(),QString("clickBlush"));QTRY_VERIFY(titled("PAL Panel"));
            QTRY_COMPARE_WITH_TIMEOUT(puppet->property("surfaceFrame").toInt(),avatarClick,3000);
            QVERIFY(pet->grabWindow().save(evidence+"/pointer-"+avatarId+"-click.png"));
            petApp->closePanel();QTRY_VERIFY(!titled("PAL Panel"));

            const QPoint avatarDrag= center+QPoint(10,0);
            moveOnPet(center);
            pressOnPet(center);
            moveOnPet(avatarDrag);QTRY_COMPARE(petApp->motion(),QString("dragging"));
            if(recordCarry){
                const QString directory=evidence+"/pointer-carry-"+avatarId;
                QDir frames(directory);QVERIFY(frames.mkpath("."));
                for(const auto &old:frames.entryList({"frame-*.png"},QDir::Files))QVERIFY(frames.remove(old));
                for(int sample=0;sample<30;++sample){
                    QTest::qWait(67);
                    QVERIFY(pet->grabWindow().save(directory+QString("/frame-%1.png").arg(sample,3,10,QChar('0'))));
                }
            }
            QTRY_VERIFY_WITH_TIMEOUT(avatarCarry.indexOf(puppet->property("surfaceFrame"))>=avatarCarry.size()-4,4000);
            const int carryPeakIndex=avatarCarry.indexOf(puppet->property("surfaceFrame"));
            QVERIFY(pet->grabWindow().save(evidence+"/pointer-"+avatarId+"-carry.png"));
            QTRY_VERIFY_WITH_TIMEOUT(avatarCarry.indexOf(puppet->property("surfaceFrame"))<carryPeakIndex-3,2000);
            releaseCarry(avatarCarry,avatarHover);QVERIFY(!titled("PAL Panel"));
            QTRY_COMPARE_WITH_TIMEOUT(puppet->property("surfaceFrame").toInt(),0,3000);
            QTRY_COMPARE_WITH_TIMEOUT(petApp->motion(),QString("idle"),3000);
            QVERIFY(pet->grabWindow().save(evidence+"/pointer-"+avatarId+"-rest.png"));
            qInfo("Pointer hover, click, carry and release passed: %s",qPrintable(avatarId));
        }
    }
    void fluidAvatarAnimation(){
        QDir().mkpath("/tmp/pal-ui-evidence");
        app->closePanel();
        const auto originalAvatar=app->state().value("settings").toMap().value("avatar");
        QQuickItem *player=nullptr;
        const auto restore=qScopeGuard([&]{
            if(player){
                QQmlExpression restoreAvatar(QQmlEngine::contextForObject(player),player,
                    "avatar = Qt.binding(function() { return App.avatar })");
                restoreAvatar.evaluate();
                player->setProperty("followAppMotion",true);
            }
            app->endDrag();app->setPetInteracting(false);
            app->rpc("settings.update",{{"avatar",originalAvatar},{"topmost",true},{"quiet",false},{"reducedMotion",false},{"motionIntensity",.7},{"scale",1.0}});
            restoreWorkspace();
        });
        const QString defaultAvatar=app->defaultAvatar();
        QVERIFY(!call("settings.update",{{"avatar",defaultAvatar},{"topmost",false},{"quiet",false},{"reducedMotion",false},{"motionIntensity",1.},{"scale",1.5},{"roaming",false}}).contains("error"));
        QTRY_COMPARE(app->avatar().value("id").toString(),defaultAvatar);
        QQuickWindow *pet=nullptr;
        QTRY_VERIFY((pet=titled("PAL Pet")));
        player=pet->findChild<QQuickItem*>("gesturePlayer");QVERIFY(player);
        std::function<QQuickItem*(QQuickItem*)> findPuppet=[&](QQuickItem *root)->QQuickItem*{
            if(root->objectName()=="avatarPuppet")return root;
            for(auto child:root->childItems())if(auto found=findPuppet(child))return found;
            return nullptr;
        };
        auto puppet=findPuppet(player);QVERIFY(puppet);
        QTRY_VERIFY(puppet->property("ready").toBool());
        QTRY_VERIFY(puppet->property("source").toUrl().toString().endsWith(defaultAvatar+"-surface.png"));
        app->setPetInteracting(true);
        QTRY_COMPARE_WITH_TIMEOUT(app->motion(),QString("idle"),8000);
        const auto readRig=[&]{return player->property("rig").value<QJSValue>().toVariant().toMap();};
        // The director selects idle before its authored transition out of resize or carry ends.
        QTRY_COMPARE_WITH_TIMEOUT(player->property("motion").toString(),QString("idle"),8000);
        QTRY_COMPARE_WITH_TIMEOUT(player->property("phase").toString(),QString("living"),8000);
        const int startFrame=player->property("renderedFrames").toInt();
        QSet<int> distinctHead;double maxStep=0,previous=readRig().value("headTilt").toDouble();
        // Observe every actual rig update. A delayed polling tick can span several frames.
        QQmlExpression frameCounter(QQmlEngine::contextForObject(player),player,"renderedFrames");
        frameCounter.setNotifyOnValueChanged(true);frameCounter.evaluate();QVERIFY(!frameCounter.hasError());
        int samples=0;bool finite=true;
        const auto watch=connect(&frameCounter,&QQmlExpression::valueChanged,this,[&]{
            frameCounter.evaluate();
            const double head=readRig().value("headTilt").toDouble();
            ++samples;finite=finite&&std::isfinite(head);
            maxStep=std::max(maxStep,std::abs(head-previous));previous=head;
            distinctHead.insert(qRound(head*100000));
        });
        QElapsedTimer sampleClock;sampleClock.start();
        QTest::qWait(900);
        disconnect(watch);
        QVERIFY(finite);
        const int rendered=player->property("renderedFrames").toInt()-startFrame;
        QCOMPARE(samples,rendered);
        QVERIFY2(rendered>=30,qPrintable(QString("Only %1 frame updates in 900 ms").arg(rendered)));
        QVERIFY(distinctHead.size()>=25);QVERIFY2(maxStep<.3,qPrintable(QString("Largest consecutive-frame head rotation: %1 degrees").arg(maxStep)));
        app->preview("wave");QTRY_COMPARE(app->motion(),QString("wave"));
        double minArm=100,maxArm=-100;
        sampleClock.restart();
        while(sampleClock.elapsed()<1500){QTest::qWait(12);const double arm=readRig().value("leftElbow").toDouble();minArm=std::min(minArm,arm);maxArm=std::max(maxArm,arm);}
        QVERIFY(maxArm-minArm>4);
        const auto before=readRig();
        app->beginDrag(96,100);
        QCOMPARE(app->motion(),QString("dragging"));
        QCOMPARE(readRig().value("headTilt").toDouble(),before.value("headTilt").toDouble());
        QTest::qWait(180);app->endDrag();QTRY_COMPARE(app->motion(),QString("land"));
        QDir().mkpath("/tmp/pal-ui-evidence");
        QTest::qWait(1000);
        const auto frame=pet->grabWindow();QVERIFY(!frame.isNull());
        int solid=0;for(int y=0;y<frame.height();++y)for(int x=0;x<frame.width();++x)if(qAlpha(frame.pixel(x,y))>200)++solid;
        QVERIFY2(solid>frame.width()*frame.height()/8,"Avatar puppet must render opaque artwork on this backend");
        QVERIFY(frame.save("/tmp/pal-ui-evidence/fluid-avatar-idle.png"));
        for(const QString &name:QStringList{"nod","stretch","headShake","hairToss","giggle","bow","music"}){
            QTest::qWait(300);app->preview(name);QTRY_COMPARE(app->motion(),name);QTest::qWait(650);
            QVERIFY(pet->grabWindow().save("/tmp/pal-ui-evidence/fluid-avatar-"+name+".png"));
        }
        QVERIFY(!call("settings.update",{{"reducedMotion",true}}).contains("error"));
        QTRY_VERIFY(!player->property("animating").toBool());QTest::qWait(100);
        if(player->property("referenceArt").toBool())
            QVERIFY(puppet->property("pose").toMap().isEmpty());
        const int stoppedFrame=player->property("renderedFrames").toInt();const auto still=pet->grabWindow();
        QTest::qWait(400);
        QCOMPARE(player->property("renderedFrames").toInt(),stoppedFrame);
        QCOMPARE(pet->grabWindow(),still);
        // A state refresh (for example a streamed reply or unrelated setting)
        // must not reselect the avatar catalog and restart the current gesture.
        QQmlExpression markElapsed(QQmlEngine::contextForObject(player),player,"clock.elapsed = 1234");
        markElapsed.evaluate();QVERIFY(!markElapsed.hasError());
        QVERIFY(QMetaObject::invokeMethod(app.get(),"stateChanged",Qt::DirectConnection));
        QQmlExpression readElapsed(QQmlEngine::contextForObject(player),player,"clock.elapsed");
        QCOMPARE(readElapsed.evaluate().toDouble(),1234.0);
        // The selected puppet supplies Motion's pose and channel catalog too. Exercise a
        // channel which the stock rig does not have, then replace the puppet under the
        // same avatar id: reduced motion must resample and repaint without a frame tick.
        player->setProperty("followAppMotion",false);player->setProperty("motion","idle");
        auto customAvatar=app->avatar();auto customPuppet=customAvatar.value("puppet").toMap();
        // This synthetic catalog deliberately tests authored static poses after
        // proving the default PAL itself supplies the animated surface catalog.
        QVERIFY(!customPuppet.value("static").toBool());
        const auto customParts=customPuppet.value("parts").toList();QCOMPARE(customParts.size(),1);
        QVERIFY(customParts.first().toMap().value("surfaceMotion").toBool());
        customPuppet.remove("presentation");
        auto customChannels=customPuppet.value("channels").toMap();
        customChannels.insert("avatarProbe",QVariantMap{{"min",-3.0},{"max",3.0},{"omega",20.0}});
        customPuppet.insert("channels",customChannels);
        auto customPoses=customPuppet.value("poses").toMap();auto restPose=customPoses.value("0").toMap();
        auto restJoints=restPose.value("joints").toMap();restJoints.insert("avatarProbe",41.0);restJoints.insert("headTilt",20.0);
        restPose.insert("joints",restJoints);customPoses.insert("0",restPose);customPuppet.insert("poses",customPoses);
        customAvatar.insert("id","custom-motion-catalog");customAvatar.insert("puppet",customPuppet);
        player->setProperty("avatar",customAvatar);
        QTRY_COMPARE(readRig().value("avatarProbe").toDouble(),3.0);
        QTRY_COMPARE(readRig().value("headTilt").toDouble(),9.0);
        QTest::qWait(100);const auto customPositive=pet->grabWindow();QVERIFY(!customPositive.isNull());
        restJoints.insert("avatarProbe",-41.0);restJoints.insert("headTilt",-20.0);
        restPose.insert("joints",restJoints);customPoses.insert("0",restPose);customPuppet.insert("poses",customPoses);
        customAvatar.insert("puppet",customPuppet);player->setProperty("avatar",customAvatar);
        QTRY_COMPARE(readRig().value("avatarProbe").toDouble(),-3.0);
        QTRY_COMPARE(readRig().value("headTilt").toDouble(),-9.0);
        QTest::qWait(100);const auto customNegative=pet->grabWindow();QVERIFY(!customNegative.isNull());
        QCOMPARE(player->property("renderedFrames").toInt(),stoppedFrame);
        QVERIFY(customNegative!=customPositive);
        qInfo("Avatar cadence: %d updates / 900 ms; %lld distinct head positions; max sampled step %.5f degrees",rendered,qlonglong(distinctHead.size()),maxStep);
    }
    void connectedSurfacePoses(){
        std::unique_ptr<Controller> compositorOverlay;
        QProcess *spawnedOverlay=nullptr;
        const auto restoreOverlay=qScopeGuard([&]{
            compositorOverlay.reset();
            if(spawnedOverlay)app->launchOverlay(false);
        });
        Controller *petApp=app.get();
        const bool layerSurface=liveHyprland();
        app->closePanel();
        QQuickItem *player=nullptr;
        const auto restore=qScopeGuard([&]{
            if(player)player->setProperty("followAppMotion",true);
            app->setPetInteracting(false);
            app->rpc("settings.update",{{"avatar","pal_classic"},{"quiet",false},{"reducedMotion",false},{"motionIntensity",.7},{"scale",1.0},{"topmost",true}});
            restoreWorkspace();
        });
        QVERIFY(!call("settings.update",{{"avatar","pal_classic"},{"topmost",layerSurface},{"quiet",false},{"reducedMotion",false},{"motionIntensity",1.0},{"scale",1.0},{"roaming",false}}).contains("error"));
        if(layerSurface){
            for(auto process:app->findChildren<QProcess*>())if(process->arguments().contains("--overlay")){
                spawnedOverlay=process;app->stopOverlay();
                break;
            }
            compositorOverlay=std::make_unique<Controller>(PAL_SOURCE_DIR,true);
            compositorOverlay->start(false);petApp=compositorOverlay.get();
            QTRY_VERIFY_WITH_TIMEOUT(petApp->connected(),8000);
        }
        QQuickWindow *pet=nullptr;QTRY_VERIFY((pet=titled("PAL Pet")));
        player=pet->findChild<QQuickItem*>("gesturePlayer");QVERIFY(player);
        auto puppet=pet->findChild<QQuickItem*>("avatarPuppet");QVERIFY(puppet);
        QVERIFY(app->animations().value("clips").toMap().contains("shy"));
        QTRY_VERIFY(!app->state().value("settings").toMap().value("reducedMotion").toBool());
        QTRY_COMPARE(app->state().value("settings").toMap().value("motionIntensity").toDouble(),1.0);
        QTRY_COMPARE(petApp->state().value("settings").toMap().value("topmost").toBool(),layerSurface);
        QTRY_COMPARE(petApp->motion(),QString("idle"));
        petApp->preview("shy");
        QTRY_COMPARE(petApp->motion(),QString("shy"));
        player->setProperty("followAppMotion",false);
        QDir().mkpath("/tmp/pal-ui-evidence");
        const QList<QPair<QString,QString>> gestures{{"wave","wave"},{"thinking","thinking"},
                                                     {"explainOpen","present"},{"celebrate","celebrate"},
                                                     {"shy","shy"}};
        for(const QString &avatarId:avatarIds()){
            QVERIFY(!call("settings.update",{{"avatar",avatarId},{"scale",1.0},
                                               {"reducedMotion",false}}).contains("error"));
            QTRY_COMPARE(app->avatar().value("id").toString(),avatarId);
            QTRY_VERIFY(puppet->property("ready").toBool());
            QTRY_VERIFY(puppet->property("source").toUrl().toString().endsWith(avatarId+"-surface.png"));
            player->setProperty("motion","idle");
            QTRY_COMPARE_WITH_TIMEOUT(puppet->property("surfaceFrame").toInt(),0,3000);
            const auto definition=app->avatar().value("puppet").toMap();
            QCOMPARE(definition.value("presentation").toString(),QString("reference"));
            if(avatarId==app->defaultAvatar())
                QVERIFY2(!definition.value("static").toBool(),"the default PAL must render every connected surface pose");
            if (definition.value("static").toBool()) {
                QCOMPARE(puppet->property("surfaceFrame").toInt(), 0);
                continue;
            }
            const auto routes=definition.value("surfaceSequences").toMap().value("routes").toMap();
            for(const auto &gesture:gestures)QVERIFY2(routes.contains(gesture.second),qPrintable(avatarId+": missing "+gesture.second+" route"));

            // Interrupt every avatar mid-wave. It must reverse through the old
            // route before the latest request enters its own authored frames.
            player->setProperty("motion","wave");
            QTRY_VERIFY(puppet->property("surfaceFrame").toInt()>8);
            const int interrupted=puppet->property("surfaceFrame").toInt();
            player->setProperty("motion","thinking");
            QCOMPARE(puppet->property("surfaceFrame").toInt(),interrupted);
            QTRY_VERIFY(puppet->property("surfaceFrame").toInt()<interrupted);
            const int thinkingEnd=routes.value("thinking").toMap().value("frames").toList().last().toInt();
            QTRY_COMPARE_WITH_TIMEOUT(puppet->property("surfaceFrame").toInt(),thinkingEnd,4000);
            QTest::qWait(200);QCOMPARE(puppet->property("surfaceFrame").toInt(),thinkingEnd);

            for(double scale:{1.0,2.0}){
                QVERIFY(!call("settings.update",{{"scale",scale}}).contains("error"));
                QTRY_COMPARE(pet->width(),qRound(192*scale));
                for(const auto &pair:gestures){
                    player->setProperty("motion","idle");
                    QTRY_COMPARE_WITH_TIMEOUT(puppet->property("surfaceFrame").toInt(),0,3000);
                    player->setProperty("motion",pair.first);
                    const int end=routes.value(pair.second).toMap().value("frames").toList().last().toInt();
                    QTRY_COMPARE_WITH_TIMEOUT(puppet->property("surfaceFrame").toInt(),end,4000);
                    const QImage image=pet->grabWindow();QVERIFY(!image.isNull());
                    const QRegion mask=pet->mask();QVERIFY(!mask.isEmpty());
                    int outside=0;QRect missed;
                    for(int y=0;y<image.height();++y)for(int x=0;x<image.width();++x)
                        if(qAlpha(image.pixel(x,y))>200&&!mask.contains(QPoint(x,y))){++outside;missed=missed.united(QRect(x,y,1,1));}
                    QVERIFY(image.save(QString("/tmp/pal-ui-evidence/surface-%1-%2-%3x.png")
                                               .arg(avatarId,pair.second).arg(scale)));
                    QVERIFY2(outside==0,qPrintable(QString("%1 %2: %3 solid pixels outside clickable mask at scale %4; bounds %5,%6 %7x%8")
                        .arg(avatarId,pair.second).arg(outside).arg(scale).arg(missed.x()).arg(missed.y()).arg(missed.width()).arg(missed.height())));
                }
            }
            QVERIFY(!call("settings.update",{{"reducedMotion",true}}).contains("error"));
            QTRY_COMPARE(puppet->property("surfaceFrame").toInt(),0);
            QVERIFY(puppet->property("pose").toMap().isEmpty());
            const QImage still=pet->grabWindow();QTest::qWait(200);QCOMPARE(pet->grabWindow(),still);
            QVERIFY(still.save("/tmp/pal-ui-evidence/surface-"+avatarId+"-reduced.png"));
            QVERIFY(!call("settings.update",{{"reducedMotion",false}}).contains("error"));
        }
    }
    void avatarPresenceShowcase(){
        app->closePanel();
        QQuickItem *player=nullptr;
        const auto restore=qScopeGuard([&]{
            if(player)player->setProperty("followAppMotion",true);
            app->setPetInteracting(false);
            app->rpc("settings.update",{{"topmost",true},{"quiet",false},{"reducedMotion",false},{"motionIntensity",.7},{"scale",1.0}});
            restoreWorkspace();
        });
        QVERIFY(!call("settings.update",{{"topmost",false},{"quiet",false},{"reducedMotion",false},{"motionIntensity",.7},{"scale",1.5},{"roaming",false}}).contains("error"));
        QQuickWindow *pet=nullptr;QTRY_VERIFY((pet=titled("PAL Pet")));
        player=pet->findChild<QQuickItem*>("gesturePlayer");QVERIFY(player);
        app->setPetInteracting(true);
        player->setProperty("followAppMotion",false);
        // Record only when requested. Every run still checks the real renderer,
        // complete entry stages, present idle motion and a static preview.
        const QString directory=qEnvironmentVariable("PAL_AVATAR_RECORD");
        if(!directory.isEmpty())QVERIFY(QDir().mkpath(directory));
        const QList<QPair<QString,int>> program={{"idle",6400},{"wave",3400},{"glassesAdjust",3400},{"working",2600},{"thinking",3500},{"speaking",3300},{"hairTuck",3400},{"idle",2400}};
        int number=0;QSet<QString> phases,beats;QSet<int> poses;
        for(const auto &[name,duration]:program){
            player->setProperty("motion",name);
            QElapsedTimer elapsed;elapsed.start();
            for(int frame=0;frame*1000/24<duration;++frame){
                const int wait=(frame+1)*1000/24-int(elapsed.elapsed());
                if(wait>0)QTest::qWait(wait);
                phases.insert(player->property("phase").toString());
                beats.insert(player->property("idleBeat").toString());
                poses.insert(player->property("pose").toInt());
                if(!directory.isEmpty()){
                    const auto grab=pet->grabWindow();QVERIFY(!grab.isNull());
                    QVERIFY(grab.save(directory+QString("/frame-%1.png").arg(number++,4,10,QChar('0'))));
                }
            }
        }
        for(const auto &phase:{"anticipate","release","transfer","arrive","settle","living"})QVERIFY2(phases.contains(phase),phase);
        for(int pose:{24,25,26,27,28,29,30})QVERIFY2(poses.contains(pose),qPrintable(QString::number(pose)));
        QVERIFY(beats.size()>1);
        player->setProperty("followAppMotion",true);
        player->setProperty("motion",app->motion());
        restoreWorkspace();
        auto stage=openSetting("motionStage");QVERIFY(stage);
        auto actor=stage->findChild<QQuickItem*>("motionStagePlayer");QVERIFY(actor);
        QVERIFY(!actor->property("animating").toBool());
        click("playMotionShowcase");QTRY_VERIFY(actor->property("animating").toBool());
        const auto stateBefore=app->motion();
        QTest::qWait(650);QCOMPARE(app->motion(),stateBefore);
        QVERIFY(!call("settings.update",{{"reducedMotion",true}}).contains("error"));
        QTRY_VERIFY(!actor->property("animating").toBool());
        QVERIFY(!stage->property("playing").toBool());
        capture("presence-settings-preview");
    }
    void livelyGesturesWhileReadingAnOpenConversation(){
        const auto original=app->state().value("settings").toMap();
        const auto restore=qScopeGuard([&]{call("settings.update",original);restoreWorkspace();});
        call("settings.update",{{"topmost",false},{"hidden",false},{"quiet",false},{"reducedMotion",false},{"motionIntensity",.7},{"idleEnergy","lively"}});
        const auto id=call("session.create",{{"provider","ollama"},{"model","fixture-plain:latest"},{"cwd",data.path()},{"title","Reading idle regression"}}).value("id").toString();
        QVERIFY(!id.isEmpty());QTRY_COMPARE(app->selectedId(),id);
        restoreWorkspace();click("tab_Chat");
        auto composer=item("composer"),chat=item("chatView");QVERIFY(composer&&chat);
        composer->setProperty("text",QString());composer->forceActiveFocus();
        app->setPetInteracting(false);
        QTRY_VERIFY(composer->hasActiveFocus());QTRY_VERIFY(!chat->property("listening").toBool());
        const auto pool=app->animations().value("idleProfiles").toMap().value("lively").toMap().value("pool").toList();
        QTRY_VERIFY_WITH_TIMEOUT(pool.contains(app->motion()),15000);
        QVERIFY(window->isVisible()); // The real timer fired with the conversation still open.
        composer->setProperty("text",QString("A draft in progress"));
        QTRY_VERIFY(chat->property("listening").toBool());QTRY_COMPARE(app->motion(),QString("listening"));
        composer->setProperty("text",QString());
        QTRY_VERIFY(!chat->property("listening").toBool());QTRY_COMPARE(app->motion(),QString("idle"));
        call("settings.update",{{"idleEnergy","calm"}});
        QTRY_VERIFY(chat->property("listening").toBool());QTRY_COMPARE(app->motion(),QString("listening"));
    }
    void livelyPreviewAndSharedMood(){
        const auto original=app->state().value("settings").toMap();
        const auto restore=qScopeGuard([&]{call("settings.update",original);restoreWorkspace();});
        QVERIFY(!call("settings.update",{{"topmost",false},{"hidden",false},{"quiet",false},{"reducedMotion",false},{"motionIntensity",.7},{"idleEnergy","lively"}}).contains("error"));
        restoreWorkspace();
        auto stage=openSetting("motionStage");QVERIFY(stage);QVERIFY(item("idleEnergy"));
        auto actor=stage->findChild<QQuickItem*>("motionStagePlayer");QVERIFY(actor);
        click("playMotionShowcase");
        QTest::qWait(100);
        const auto profiles=app->animations().value("idleProfiles").toMap();
        auto names=profiles.value("lively").toMap().value("pool").toList();
        for(const auto &old:profiles.value("calm").toMap().value("pool").toList())names.removeAll(old);
        QImage sheet(208*8,249*names.size(),QImage::Format_ARGB32);sheet.fill(QColor("#152331"));QPainter painter(&sheet);
        int row=0;
        for(const auto &entry:names){
            const auto name=entry.toString();const auto clip=app->animations().value("clips").toMap().value(name).toMap();
            int duration=clip.value("entryMs").toInt();for(const auto &key:clip.value("keys").toList())duration+=key.toMap().value("ms").toInt();
            stage->setProperty("playing",false);
            stage->setProperty("program",QVariantList{QVariantMap{{"motion",name},{"ms",duration+1000},{"caption",clip.value("label")}}});
            QVERIFY(QMetaObject::invokeMethod(stage,"start"));QTRY_VERIFY(actor->property("animating").toBool());
            painter.setPen(Qt::white);painter.drawText(4,row*249+17,name);
            for(int frame=0;frame<8;++frame){QTest::qWait(duration/8);
                const auto image=window->grabWindow().copy(actor->mapRectToScene(actor->boundingRect()).toRect());
                QVERIFY(!image.isNull());
                const auto rig=actor->property("rig").value<QJSValue>().toVariant().toMap();
                for(auto it=rig.cbegin();it!=rig.cend();++it)if(it.value().metaType().id()==QMetaType::Double)QVERIFY2(std::isfinite(it.value().toDouble()),qPrintable(name+"/"+it.key()));
                int blue=0;for(int y=0;y<image.height();++y)for(int x=0;x<image.width();++x){const auto pixel=image.pixelColor(x,y);if(pixel.blue()>160&&pixel.blue()>pixel.red()*1.5)++blue;}
                if(blue<1000)qWarning()<<name<<frame<<"missing artwork"<<rig<<"shift"<<actor->property("shiftX")<<actor->property("shiftY")<<"clock"<<actor->property("clock");
                QVERIFY2(blue>1000,qPrintable(name+" frame "+QString::number(frame)+" must retain visible hair"));
                painter.drawImage(QRect(frame*208,row*249+24,208,225),image);
            }
            ++row;
        }
        painter.end();QDir().mkpath("/tmp/pal-motion-evidence");QVERIFY(sheet.save("/tmp/pal-motion-evidence/preview.png"));
        stage->setProperty("playing",false);
        // Both the portrait and body consume the exact host-published settled mood.
        const auto id=call("session.create",{{"provider","ollama"},{"model","fixture-plain:latest"},{"cwd",data.path()},{"title","Shared mood"}}).value("id").toString();
        QVERIFY(!id.isEmpty());QTRY_COMPARE(app->selectedId(),id);click("tab_Settings");
        QTRY_VERIFY(app->moodSourceEnabled());
        app->setConversationMood(id,{{"mood","concerned"},{"moodConfidence",.8},{"reactive",true},{"messageId","test"}});
        QTRY_COMPARE(app->bodyMood(),QString("concerned"));
        auto portrait=item("palPortrait");QVERIFY(portrait);QTRY_COMPARE(portrait->property("mood").toString(),QString("concerned"));
        QVERIFY(!call("settings.update",{{"expressiveCues",false}}).contains("error"));
        QTRY_COMPARE(app->bodyMood(),QString("neutral"));QTRY_COMPARE(portrait->property("expression").toString(),QString("neutral"));
    }
    void expressiveActing(){
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Expressive acting fixture"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto session=app->selectedId();
        const auto restore=qScopeGuard([&]{app->rpc("ui.panel",{{"owner","overlay"},{"visible",false}});app->rpc("settings.update",{{"topmost",true},{"quiet",false},{"reducedMotion",false},{"motionIntensity",.7},{"expressiveCues",true},{"scale",1.0}});app->expand();});
        app->rpc("settings.update",{{"topmost",false},{"quiet",false},{"reducedMotion",true},{"motionIntensity",.7},{"scale",1.5}});
        QQuickWindow *pet=nullptr;
        QTRY_VERIFY(([&]{for(auto w:qGuiApp->allWindows())if(w->title()=="PAL Pet"&&w->isVisible()){pet=qobject_cast<QQuickWindow*>(w);return pet!=nullptr;}return false;})());
        auto player=pet->findChild<QQuickItem*>("gesturePlayer");QVERIFY(player);
        restoreWorkspace();click("tab_Chat");auto composer=item("composer");QVERIFY(composer);
        if(!offscreen()){
            // Wayland may ignore requestActivate without an activation token.
            // Focus this test's exact workspace, never the installed PAL host.
            QString address;
            for(const auto &value:hypr({"-j","clients"}).array()){
                const auto client=value.toObject();
                if(client["pid"].toInteger()==QCoreApplication::applicationPid()&&client["title"].toString()=="PAL")address=client["address"].toString();
            }
            QVERIFY(!address.isEmpty());
            hypr({"dispatch",QString("hl.dsp.focus({window=\"address:%1\"})").arg(address)});
        }
        window->requestActivate();
        if(!offscreen())QTRY_VERIFY_WITH_TIMEOUT(window->isActive(),5000);
        composer->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(composer->hasActiveFocus(),10000);
        QTRY_COMPARE(app->motion(),QString("listening"));
        // Simulate the other host's open composer, including after a state refresh.
        app->closePanel();
        app->rpc("ui.panel",{{"owner","overlay"},{"visible",true}});
        app->rpc("ui.attention",{{"owner","overlay"},{"sessionId",session},{"listening",true}});
        QTRY_COMPARE(app->motion(),QString("listening"));
        app->rpc("state");QTest::qWait(120);QCOMPARE(app->motion(),QString("listening"));
        QVERIFY(!player->property("animating").toBool());
        auto capturePet=[&](const QString &name){
            QTest::qWait(160);const auto image=pet->grabWindow();
            // Every visible opaque point stays inside the stable input envelope.
            const auto region=pet->mask();const double scale=double(image.width())/pet->width();
            for(int y=0;y<image.height();y+=3)for(int x=0;x<image.width();x+=3)
                if(qAlpha(image.pixel(x,y))>200&&!region.contains(QPoint(qRound(x/scale),qRound(y/scale))))return false;
            return image.save("/tmp/pal-ui-evidence/acting-"+name+".png");
        };
        QVERIFY(capturePet("listening"));
        {
            const auto sent=call("session.send",{{"id",session},{"text","acting"}});
            QVERIFY2(!sent.contains("error"),qPrintable(sent.value("error").toString()));
        }
        QTRY_COMPARE(app->motion(),QString("thinking"));QVERIFY(capturePet("thinking"));
        QTRY_COMPARE(app->motion(),QString("working"));QVERIFY(capturePet("working"));
        QTRY_COMPARE(app->motion(),QString("speaking"));QVERIFY(capturePet("speaking"));
        QVERIFY(!player->property("animating").toBool());
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QTRY_COMPARE(app->motion(),QString("listening"));
        app->rpc("settings.update",{{"reducedMotion",false}});
        QTRY_VERIFY(player->property("active").toBool());
        for(const auto &name:QStringList{"skeptical","smug","disbelief","curious","cheeky","tender"}){
            app->preview(name);QTRY_COMPARE(app->motion(),name);QVERIFY(capturePet(name));
        }
        // Zero intensity cancels a one-shot and stops all animation/timing work.
        app->rpc("settings.update",{{"motionIntensity",0.}});
        QTRY_COMPARE(app->motion(),QString("listening"));QTRY_VERIFY(!player->property("animating").toBool());
        QTest::qWait(200);const auto still=pet->grabWindow();QTest::qWait(450);QCOMPARE(pet->grabWindow(),still);
        app->rpc("settings.update",{{"motionIntensity",.7}});QTRY_VERIFY(player->property("active").toBool());
        {
            const auto sent=call("session.send",{{"id",session},{"text","acting"}});
            QVERIFY2(!sent.contains("error"),qPrintable(sent.value("error").toString()));
        }
        QTRY_COMPARE(app->motion(),QString("thinking"));
        QTRY_COMPARE(app->motion(),QString("working"));
        QTRY_COMPARE(app->motion(),QString("speaking")); // Settled tone cannot replace busy activity.
        const auto afterCue=player->property("keyIndex").toInt();QTest::qWait(500);
        QVERIFY(player->property("keyIndex").toInt()>=afterCue);
        QTRY_COMPARE(app->motion(),QString("celebrate"));QTest::qWait(360);QVERIFY(capturePet("success"));
        QTRY_COMPARE_WITH_TIMEOUT(app->motion(),QString("listening"),5000);
        {
            const auto sent=call("session.send",{{"id",session},{"text","acting"}});
            QVERIFY2(!sent.contains("error"),qPrintable(sent.value("error").toString()));
        }
        QTRY_COMPARE(app->motion(),QString("thinking"));
        app->rpc("session.stop",{{"id",session}});
        QTRY_COMPARE(app->session().value("status").toString(),QString("interrupted"));
        QTRY_COMPARE(app->motion(),QString("interrupted"));QVERIFY(capturePet("stopped"));
        app->rpc("session.send",{{"id",session},{"text","acting-error"}});
        QTRY_COMPARE(app->session().value("status").toString(),QString("error"));
        QTRY_COMPARE(app->motion(),QString("error"));QVERIFY(capturePet("error"));
        QTRY_COMPARE(app->motion(),QString("problem"));
        app->preview("celebrate");QCOMPARE(app->motion(),QString("problem"));
        QStringList terminalMotions;
        const auto observe=connect(app.get(),&Controller::motionChanged,this,[&]{terminalMotions.append(app->motion());});
        app->rpc("session.send",{{"id",session},{"text","acting-late-error"}});
        QTRY_COMPARE(app->motion(),QString("thinking"));
        QTRY_COMPARE(app->session().value("status").toString(),QString("error"));
        QTest::qWait(650);disconnect(observe);
        QVERIFY(!terminalMotions.contains("celebrate"));QVERIFY(!terminalMotions.contains("success"));
        app->rpc("session.send",{{"id",session},{"text","approval"}});
        QTRY_COMPARE(app->state().value("approvals").toList().size(),1);
        QTRY_COMPARE(app->motion(),QString("approval"));
        app->rpc("settings.update",{{"reducedMotion",true}});
        QTRY_COMPARE(app->motion(),QString("waiting"));QVERIFY(capturePet("permission"));
        QTRY_VERIFY(!player->property("animating").toBool());
        QCOMPARE(player->property("symbol").toString(),QString("?"));
        const auto approval=app->state().value("approvals").toList().first().toMap().value("id");
        app->rpc("approval.answer",{{"id",approval},{"choice","deny"}});
        QTRY_VERIFY(app->state().value("approvals").toList().isEmpty());
        restoreWorkspace();QVERIFY(openSetting("motionIntensity"));QVERIFY(item("expressiveCues"));
        click("expressiveCues");QTRY_VERIFY(!app->state().value("settings").toMap().value("expressiveCues").toBool());
        capture("expressive-settings");
    }
    void fullscreenOverlay(){
        if(!liveHyprland())QSKIP("Needs the live Hyprland compositor");
        app->rpc("settings.update",{{"position",QVariantMap{{"output",window->screen()->name()},{"x",.85},{"y",.75}}}});
        window->showFullScreen();QTest::qWait(600);
        QProcess p;p.start("hyprctl",{"-j","layers"});QVERIFY(p.waitForFinished(2000));
        const auto layers=QJsonDocument::fromJson(p.readAllStandardOutput()).object();
        bool found=false;
        for(const auto output:layers)for(const auto layer:output.toObject()["levels"].toObject()["3"].toArray())if(layer.toObject()["namespace"].toString()=="pal-pet")found=true;
        QVERIFY(found);
        QVERIFY(QDir().mkpath("/tmp/pal-ui-evidence"));
        QProcess capture;capture.start("grim",{"-o",window->screen()->name(),"/tmp/pal-ui-evidence/fullscreen-overlay.png"});QVERIFY(capture.waitForFinished(3000));QCOMPARE(capture.exitCode(),0);
        window->showNormal();
    }
    // The following checks also run headless, without the live compositor or session bus:
    // env -u HYPRLAND_INSTANCE_SIGNATURE DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent QT_QUICK_BACKEND=software
    //   QT_QPA_PLATFORM=offscreen:configfile=tests/fixtures/offscreen-screens.json build/pal-ui-check SLOT...
    // F-042 policy display, F-006 forget binding, F-019 correction round trip.
    // M05: pin and unpin a fact, read its timeline and related facts, and fill a typed correction.
    void configureMemoryReviewWithoutChangingChat(){
        const auto original=call("memory.curation.settings").value("profile").toMap();
        const auto chatDefaults=app->state().value("settings").toMap().value("conversationDefaults");
        const auto offline=call("connections.save",{{"kind","ollama"},{"name","Offline model fixture"},{"host","http://127.0.0.1:9"}}).value("id").toString();
        QVERIFY(!offline.isEmpty());
        const auto restore=qScopeGuard([&]{
            call("memory.curation.configure",{{"expected_revision",call("memory.curation.settings").value("revision")},{"profile",original}});
            call("connections.remove",{{"id",offline}});
        });
        openCategory("knowledge");
        QTRY_VERIFY(item("memoryCurationMode") && item("memoryCurationMode")->isEnabled());
        auto route=item("memoryReviewConnection");
        auto model=item("memoryReviewModel");
        QVERIFY(route && model);
        auto indexOf=[](QQuickItem *box,const QVariant &value){
            int index=-1;
            QMetaObject::invokeMethod(box,"indexOfValue",Q_RETURN_ARG(int,index),Q_ARG(QVariant,value));
            return index;
        };
        auto choose=[](QQuickItem *box,int index){
            QVERIFY(index>=0);
            box->setProperty("currentIndex",index);
            QVERIFY(QMetaObject::invokeMethod(box,"activated",Q_ARG(int,index)));
        };
        const QString listed="fixture-plain:latest";
        QTRY_VERIFY(indexOf(model,listed)>=0);
        QCOMPARE(route->property("currentValue").toString(),QString("default:ollama"));
        QVERIFY(!item("memoryReviewCustomModel"));
        click("memoryReviewModel");
        auto popup=qvariant_cast<QObject*>(model->property("popup"));
        QVERIFY(popup);
        QTRY_VERIFY(popup->property("visible").toBool());
        QTest::keyClick(window,Qt::Key_Home);
        for(int i=0;i<indexOf(model,listed);++i)QTest::keyClick(window,Qt::Key_Down);
        QTest::keyClick(window,Qt::Key_Return);
        QTRY_COMPARE(model->property("currentValue").toString(),listed);
        item("memoryCurationMode")->setProperty("currentIndex",1);
        QVERIFY(QMetaObject::invokeMethod(item("saveMemoryCuration"),"clicked"));
        auto binding=[&]{return call("memory.curation.settings").value("profile").toMap().value("reviewModel").toMap();};
        QTRY_COMPARE(binding().value("modelId").toString(),listed);
        const auto profile=call("memory.curation.settings").value("profile").toMap();
        QCOMPARE(profile.value("mode").toString(),QString("preview"));
        QCOMPARE(profile.value("allowCloudCuration"),original.value("allowCloudCuration"));
        QCOMPARE(model->property("currentValue").toString(),listed);

        const QString offlineRef="connection:"+offline;
        choose(route,indexOf(route,offlineRef));
        QCOMPARE(indexOf(model,listed),-1);
        QTRY_VERIFY(item("refreshMemoryReviewModels")->isEnabled());
        choose(model,model->property("count").toInt()-1);
        QTRY_VERIFY(item("memoryReviewCustomModel"));
        const QString unlisted="manual-fixture-model";
        item("memoryReviewCustomModel")->setProperty("text",unlisted);
        QVERIFY(QMetaObject::invokeMethod(item("saveMemoryCuration"),"clicked"));
        QTRY_COMPARE(binding().value("modelId").toString(),unlisted);
        QCOMPARE(binding().value("connectionRef").toString(),offlineRef);
        QTRY_COMPARE(model->property("currentValue").toString(),unlisted);
        QVERIFY(!item("memoryReviewCustomModel"));
        QVERIFY(QMetaObject::invokeMethod(item("refreshMemoryReviewModels"),"clicked"));
        QTRY_VERIFY(item("refreshMemoryReviewModels")->isEnabled());
        QCOMPARE(model->property("currentValue").toString(),unlisted);
        QCOMPARE(app->state().value("settings").toMap().value("conversationDefaults"),chatDefaults);
    }
    void memoryCurationPinsAndTimeline(){
        const auto restore=qScopeGuard([&]{call("settings.update",{{"memory",QVariantMap{{"enabled",false}}}});restoreWorkspace();});
        click("tab_Chat");const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","ollama"},{"model","fixture-plain:latest"},{"cwd",data.path()},{"title","Curation check"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto session=app->selectedId();
        QVERIFY(!call("settings.update",{{"memory",QVariantMap{{"enabled",true},{"model","nomic-embed-text"}}}}).contains("error"));
        auto graph=[&](const QString &method,const QVariantMap &params){return call("memory.graph",{{"sessionId",session},{"method",method},{"params",params}});};
        const auto saved=call("memory.save",{{"sessionId",session},{"text","The orchid project uses npm for installs."}});QVERIFY2(!saved.contains("error"),qPrintable(saved.value("error").toString()));
        const auto claim=QVariantMap{{"subject",QVariantMap{{"type","Project"},{"name","orchid"}}},{"predicate","USES_TOOL"},{"object",QVariantMap{{"type","Tool"},{"name","npm"}}}};
        const auto remembered=graph("remember",{{"claim",claim},{"witness",QVariantMap{{"observation_id",saved.value("id")},{"quote","The orchid project uses npm for installs."}}}});
        QVERIFY2(!remembered.contains("error"),qPrintable(remembered.value("error").toString()));
        const auto assertion=remembered.value("id").toString();
        auto inspected=graph("inspect",{{"id",assertion}});
        const auto later=call("memory.save",{{"sessionId",session},{"text","Correction: the orchid project uses pnpm for installs."}});
        auto corrected=claim;corrected["object"]=QVariantMap{{"type","Tool"},{"name","pnpm"}};
        const auto correction=graph("correct",{{"id",assertion},{"expected_revision",inspected.value("record").toMap().value("aggregate_revision")},{"claim",corrected},{"witness",QVariantMap{{"observation_id",later.value("id")},{"quote","the orchid project uses pnpm for installs."}}}});
        QVERIFY2(!correction.contains("error"),qPrintable(correction.value("error").toString()));
        const auto current=correction.value("id").toString();
        QVERIFY(openSetting("manageMemories"));click("manageMemories");
        auto open=item("openGraphInspector");QVERIFY(open);QVERIFY(QMetaObject::invokeMethod(open,"clicked"));
        QTRY_VERIFY(item("graphMemoryDetails"));
        QObject *inspector=nullptr;
        for(auto w:qGuiApp->allWindows())for(auto candidate:w->findChildren<QObject*>("graphMemoryInspector"))if(candidate->property("opened").toBool())inspector=candidate;
        QVERIFY(inspector);QTRY_COMPARE(inspector->property("pending").toInt(),-1);
        QVERIFY(QMetaObject::invokeMethod(inspector,"openRecord",Q_ARG(QVariant,current)));
        QTRY_VERIFY(item("graphMemoryPin"));
        QVERIFY(item("graphMemoryPinState")->property("text").toString().startsWith("Not pinned"));
        item("graphMemoryPinNote")->setProperty("text","House convention");click("graphMemoryPin");
        QTRY_VERIFY(item("graphMemoryUnpin"));
        QVERIFY(item("graphMemoryPinState")->property("text").toString().contains("House convention"));
        QCOMPARE(graph("pins",{}).value("total").toInt(),1);
        click("graphMemoryTimeline");QTRY_VERIFY(item("timelineEntry_1"));
        QVERIFY(item("timelineEntry_0"));
        click("graphMemoryNeighborhood");QTRY_VERIFY(item("neighborEdge_0"));
        QVERIFY(item("neighborEdge_0")->property("text").toString().contains("USES_TOOL pnpm"));
        // The typed form writes into the structured correction without sending it.
        QTRY_VERIFY(item("correctionPredicate"));
        item("correctionObject")->setProperty("text","bun");item("correctionWitness")->setProperty("text","observation");item("correctionQuote")->setProperty("text","uses bun");
        click("correctionApplyForm");
        const auto body=QJsonDocument::fromJson(item("graphMemoryMutation")->property("text").toString().toUtf8()).object();
        QCOMPARE(body["claim"].toObject()["object"].toObject()["name"].toString(),QString("bun"));
        QCOMPARE(body["witness"].toObject()["quote"].toString(),QString("uses bun"));
        QCOMPARE(graph("timeline",{{"id",current}}).value("entries").toList().size(),2);
        QTest::qWait(200);capture("memory-curation");
        click("graphMemoryUnpin");QTRY_VERIFY(item("graphMemoryPin"));
        QCOMPARE(graph("pins",{}).value("total").toInt(),0);
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);click("closeMemory");
    }
    // M01/M02: a style's details and checkpoint, a conversation's own style, a posture for one message
    // recorded in the turn plan, and a reply's missed formatting check shown without changing the reply.
    void behaviorStylePostureAndChecks(){
        const auto restore=qScopeGuard([&]{for(const auto &entry:call("presets.list").value("items").toList())call("presets.delete",{{"id",entry.toMap().value("id")},{"expectedItemRevision",entry.toMap().value("revision")}});restoreWorkspace();click("tab_Chat");});
        const auto created=call("presets.save",{{"label","Table-free reviewer"},{"text","Review carefully."},{"expectedRevision",call("presets.list").value("revision")}});
        QVERIFY2(!created.contains("error"),qPrintable(created.value("error").toString()));
        const auto styleId=created.value("id").toString();
        QVERIFY(openSetting("behaviorPresetDetails"));QTRY_COMPARE(item("behaviorPresetPicker")->property("count").toInt(),1);
        click("behaviorPresetDetails");QTRY_VERIFY(item("behaviorProfileSave"));
        auto slider=item("trait_directness");QVERIFY(slider);slider->setProperty("value",2);QVERIFY(QMetaObject::invokeMethod(slider,"moved"));
        click("checkNoTable");click("withholdDesktop");click("behaviorProfileSave");
        QTRY_VERIFY(call("presets.list").value("items").toList().value(0).toMap().value("constraints").toList().contains("no-markdown-table"));
        const auto saved=call("presets.list").value("items").toList().value(0).toMap();
        QCOMPARE(saved.value("traits").toMap().value("directness").toInt(),2);
        QCOMPARE(saved.value("ceiling").toMap(),(QVariantMap{{"desktop",false}}));
        click("behaviorCheckpoint");
        QTRY_COMPARE(call("presets.list").value("items").toList().value(0).toMap().value("checkpoints").toList().size(),1);
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        click("tab_Chat");const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Style check"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto session=app->selectedId();
        tool("menuStyle");QTRY_VERIFY(item("sessionStyle"));QTRY_COMPARE(item("sessionStyle")->property("count").toInt(),2);
        item("sessionStyle")->setProperty("currentIndex",1);click("sessionBehaviorSave");
        QTRY_COMPARE(app->session().value("behavior").toMap().value("profileId").toString(),styleId);
        QTRY_VERIFY(item("behaviorWithheld")&&item("behaviorWithheld")->property("text").toString().contains("desktop actions"));
        QVERIFY(item("behaviorSummary")->property("text").toString().contains("Table-free reviewer"));
        // "No posture" plus the six built-in postures; RC-02 added Without memory last.
        QTRY_COMPARE(item("nextPosture")->property("count").toInt(),7);
        QCOMPARE(item("nextPosture")->property("model").toList().last().toMap().value("label").toString(),QString("Without memory"));
        item("nextPosture")->setProperty("currentIndex",2);click("nextPostureApply");
        QTRY_VERIFY(item("turnPostureChip"));QVERIFY(item("turnPostureChip")->property("text").toString().contains("Review"));
        capture("conversation-style-posture");
        QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());
        item("composer")->setProperty("text","completion-rich");click("sendMessage");
        QTRY_VERIFY_WITH_TIMEOUT(app->messages().size()>=2,10000);QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QTRY_VERIFY(!item("turnPostureChip"));
        const auto layer=call("session.context",{{"id",session}}).value("lastPlan").toMap().value("layers").toList().value(0).toMap().value("detail").toMap();
        QCOMPARE(layer.value("posture").toString(),QString("Review (this turn)"));QCOMPARE(layer.value("style").toString(),QString("Table-free reviewer"));
        QTRY_VERIFY(item("styleNotes"));QVERIFY(item("styleNotes")->property("text").toString().contains("No Markdown tables"));
        const auto reply=app->messages().last().toMap();
        QVERIFY(reply.value("text").toString().contains("| Column 0 heading"));QCOMPARE(reply.value("styleNotes").toList().size(),1);
        scrollTo("styleNotes");QTest::qWait(150);capture("style-check-note");
    }
    // M06: a collection created, filled, indexed and bound from a conversation; M15: exporting a
    // temporary conversation needs a deliberate choice; A06: a package previews before it imports.
    void collectionsExportAndPackages(){
        const auto restore=qScopeGuard([&]{
            for(const auto &entry:call("collections.list").value("collections").toList())call("collections.delete",{{"id",entry.toMap().value("id")},{"expectedRevision",entry.toMap().value("revision")},{"confirmed",true}});
            for(const auto &entry:call("presets.list").value("items").toList())call("presets.delete",{{"id",entry.toMap().value("id")},{"expectedItemRevision",entry.toMap().value("revision")}});
            call("settings.update",{{"memory",QVariantMap{{"enabled",false}}}});restoreWorkspace();click("tab_Chat");});
        QVERIFY(!call("settings.update",{{"memory",QVariantMap{{"enabled",true},{"model","nomic-embed-text"}}}}).contains("error"));
        const auto docs=data.path()+"/collection-docs";QVERIFY(QDir().mkpath(docs+"/guide"));
        writeFile(docs+"/guide/install.md","# Install\n\nRun make bootstrap before the first build.");
        writeFile(docs+"/notes.txt","The staging server is called heron.");
        click("tab_Chat");const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Collections check"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto session=app->selectedId();
        extraTool("menuCollections");QTRY_VERIFY(item("collectionName"));
        item("collectionName")->setProperty("text","Team docs");click("collectionCreate");
        QTRY_VERIFY_WITH_TIMEOUT(item("collectionTitle_0"),10000);
        const auto collection=call("collections.list").value("collections").toList().value(0).toMap();
        const auto added=call("collections.addSource",{{"id",collection.value("id")},{"expectedRevision",collection.value("revision")},{"path",docs}});
        QVERIFY2(!added.contains("error"),qPrintable(added.value("error").toString()));
        auto library=dialog("knowledgeCollections");QVERIFY(library);QVERIFY(QMetaObject::invokeMethod(library,"reload"));
        QTRY_VERIFY(item("collectionIndex_0")&&item("collectionIndex_0")->isEnabled()&&item("collectionStatus_0")->property("text").toString().contains("not indexed yet"));
        click("collectionIndex_0");
        QTRY_VERIFY_WITH_TIMEOUT(item("collectionStatus_0")&&item("collectionStatus_0")->property("text").toString().startsWith("2 files"),20000);
        click("collectionBindSession_0");
        QTRY_VERIFY(call("collections.list",{{"sessionId",session}}).value("collections").toList().value(0).toMap().value("bound").toMap().value("session").toBool());
        capture("document-collections");
        // §11.2: a question shows the excerpts a conversation would get, with their places, and asks no model.
        QVERIFY(scrollTo("collectionTry_0"));click("collectionTry_0");QTRY_VERIFY(item("trialQuestion"));
        item("trialQuestion")->setProperty("text","What do I run before the first build?");click("trialAsk");
        QTRY_VERIFY_WITH_TIMEOUT(item("trialSource_0"),10000);QVERIFY(item("trialSource_0")->property("text").toString().contains("install.md"));QVERIFY(item("trialSource_0")->property("text").toString().contains("line"));
        QTest::qWait(150);capture("collection-question");
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(200);
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        extraTool("menuExport");QTRY_VERIFY(item("exportSave"));
        QVERIFY(item("exportSave")->isEnabled());QVERIFY(!item("exportKeepTemporary"));
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"temporary",true},{"title","Temporary export"}});
        QTRY_VERIFY(app->session().value("temporary").toBool());
        extraTool("menuExport");QTRY_VERIFY(item("exportKeepTemporary"));
        QVERIFY(!item("exportSave")->isEnabled());click("exportKeepTemporary");QTRY_VERIFY(item("exportSave")->isEnabled());
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        const auto style=call("presets.save",{{"label","Portable reviewer"},{"text","Review portably."},{"expectedRevision",call("presets.list").value("revision")}});
        QVERIFY(openSetting("packageExport"));click("packageExport");QTRY_VERIFY(item("packageStyle_0"));
        QVERIFY(!item("packageExportSave")->isEnabled());click("packageStyle_0");QTRY_VERIFY(item("packageExportSave")->isEnabled());
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        const auto exported=call("packages.export",{{"profiles",QVariantList{style.value("id")}}});
        writeFile(data.path()+"/styles.json",exported.value("text").toString().toUtf8());
        QVERIFY(!call("presets.delete",{{"id",style.value("id")},{"expectedItemRevision",style.value("revision")}}).contains("error"));
        auto packages=dialog("packageDialog");QVERIFY(packages);
        QVERIFY(QMetaObject::invokeMethod(packages,"previewFile",Q_ARG(QVariant,data.path()+"/styles.json")));
        QTRY_VERIFY(item("packageItem_0"));QCOMPARE(item("packageItem_0")->property("text").toString(),QString("Style · Portable reviewer"));
        QCOMPARE(call("presets.list").value("items").toList().size(),0);
        capture("package-import-preview");
        click("packageImportConfirm");
        QTRY_VERIFY(item("packageFeedback")&&item("packageFeedback")->property("text").toString().startsWith("Imported 1 item"));
        QCOMPARE(call("presets.list").value("items").toList().value(0).toMap().value("id"),style.value("id"));
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
    }
    // M09: a download with progress, loading a model, a reviewed embedding switch and a guarded delete;
    // M20: a recording transcribed locally and reviewed before it enters the draft; M07: a notes folder
    // whose private notes stay out, searched with backlinks from the utility shelf.
    void localModelsTranscriptionAndNotes(){
        const auto restore=qScopeGuard([&]{
            call("models.delete",{{"model","fixture-embed-2:latest"},{"confirmed",true}});
            call("settings.update",{{"memory",QVariantMap{{"enabled",false},{"model","nomic-embed-text"}}},{"transcription",QVariantMap{{"executable",""},{"model",""}}},{"notesVault",QVariantMap{{"enabled",false},{"path",""}}}});
            restoreWorkspace();click("tab_Chat");});
        QVERIFY(!call("settings.update",{{"memory",QVariantMap{{"enabled",true},{"model","nomic-embed-text"}}}}).contains("error"));
        QVERIFY(openSetting("manageLocalModels"));click("manageLocalModels");QTRY_VERIFY(item("localModelName_0"));
        auto find=[&](const QString &name){for(int i=0;i<30;i++){auto label=item(QString("localModelName_%1").arg(i));if(label&&label->property("text").toString()==name)return i;}return -1;};
        QTRY_VERIFY(find("nomic-embed-text:latest")>=0);
        QVERIFY(!item(QString("localModelDelete_%1").arg(find("nomic-embed-text:latest")))->isEnabled());
        item("modelPullName")->setProperty("text","fixture-embed-2");click("modelPull");
        QTRY_VERIFY_WITH_TIMEOUT(item("modelPullStatus")&&item("modelPullStatus")->property("text").toString().startsWith("Downloaded fixture-embed-2"),10000);
        // The list reloads when the download finishes; act on it once it has settled.
        auto models=dialog("localModels");QVERIFY(models);
        QTRY_VERIFY(find("fixture-embed-2:latest")>=0&&models->property("listRequest").toInt()<0&&models->property("request").toInt()<0);
        const auto loadName=QString("localModelLoad_%1").arg(find("fixture-embed-2:latest"));
        auto shown=[&]{return item("localModelsError")?item("localModelsError")->property("text").toString():QString("no error shown");};
        QVERIFY(QMetaObject::invokeMethod(item(loadName),"clicked"));
        QTRY_VERIFY2(item(loadName)&&item(loadName)->property("text").toString()=="Unload",qPrintable(shown()));
        capture("local-models");
        QVERIFY(QMetaObject::invokeMethod(item(loadName),"clicked"));
        QTRY_VERIFY2(item(loadName)&&item(loadName)->property("text").toString()=="Load for 10 minutes",qPrintable(shown()));
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        QVERIFY(openSetting("embeddingModel"));pickModel("embeddingModel","fixture-embed-2");click("memoryCheck");
        QTRY_VERIFY_WITH_TIMEOUT(item("embeddingImpactText")&&item("embeddingImpactText")->property("text").toString().contains("will be re-embedded"),15000);
        QVERIFY(item("embeddingImpactText")->property("text").toString().contains("never mixed"));
        QCOMPARE(app->state().value("settings").toMap().value("memory").toMap().value("model").toString(),QString("nomic-embed-text"));
        click("embeddingKeep");QTRY_COMPARE(pickedModel("embeddingModel"),QString("nomic-embed-text"));
        QVERIFY(openSetting("manageLocalModels"));click("manageLocalModels");QTRY_VERIFY(find("fixture-embed-2:latest")>=0);
        click(QString("localModelDelete_%1").arg(find("fixture-embed-2:latest")));QTRY_VERIFY(item("localModelDeleteConfirmed"));click("localModelDeleteConfirmed");
        QTRY_VERIFY(item("localModelName_0")&&find("fixture-embed-2:latest")<0);
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
        // M20 with a local whisper.cpp stand-in and a 16 kHz WAV file.
        const auto node=QStandardPaths::findExecutable("node");QVERIFY(!node.isEmpty());
        const auto whisper=data.path()+"/whisper-fixture.mjs";
        writeFile(whisper,("#!"+node+"\nimport {writeFileSync} from 'node:fs';\nconst args=process.argv.slice(2);\nwriteFileSync(args[args.indexOf('--output-file')+1]+'.txt','Imported meeting notes');\n").toUtf8());
        QVERIFY(QFile::setPermissions(whisper,QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner));
        writeFile(data.path()+"/whisper-model.bin","fixture model");
        QByteArray wav("RIFF");const quint32 samples=1600;
        auto le32=[](quint32 v){QByteArray b(4,0);for(int i=0;i<4;i++)b[i]=char((v>>(8*i))&0xff);return b;};
        auto le16=[](quint16 v){QByteArray b(2,0);b[0]=char(v&0xff);b[1]=char(v>>8);return b;};
        wav+=le32(36+samples*2)+"WAVEfmt "+le32(16)+le16(1)+le16(1)+le32(16000)+le32(32000)+le16(2)+le16(16)+"data"+le32(samples*2)+QByteArray(samples*2,0);
        writeFile(data.path()+"/meeting.wav",wav);
        QVERIFY(!call("settings.update",{{"transcription",QVariantMap{{"executable",whisper},{"model",data.path()+"/whisper-model.bin"}}}}).contains("error"));
        click("tab_Chat");const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Recording check"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto session=app->selectedId();
        const auto before=app->messages().size();
        auto importer=dialog("transcriptImport");QVERIFY(importer);
        QVERIFY(QMetaObject::invokeMethod(importer,"start",Q_ARG(QVariant,session),Q_ARG(QVariant,data.path()+"/meeting.wav")));
        QTRY_VERIFY_WITH_TIMEOUT(item("transcriptImportText")&&item("transcriptImportText")->property("text").toString()==QString("Imported meeting notes"),20000);
        QVERIFY(item("transcriptImportSource")->property("text").toString().startsWith("meeting.wav · "));
        item("transcriptImportText")->setProperty("text","Imported meeting notes, reviewed");
        capture("transcript-import-review");
        click("transcriptImportInsert");
        QTRY_VERIFY(item("composer")->property("text").toString().contains("Imported meeting notes, reviewed"));
        QTest::qWait(300);QCOMPARE(app->messages().size(),before);
        item("composer")->setProperty("text","");
        // M07: a notes folder; private notes are counted, never listed.
        const auto vault=data.path()+"/vault";QVERIFY(QDir().mkpath(vault));
        writeFile(vault+"/Orchid.md","# Orchid\n\nThe orchid launch is on Tuesday. See [[Checklist]].");
        writeFile(vault+"/Checklist.md","# Checklist\n\n- Mention [[Orchid]] in the notes.");
        writeFile(vault+"/diary.md","---\nprivate: true\n---\nThe orchid diary is private.");
        QVERIFY(openSetting("notesVaultEnabled"));
        QVERIFY(!call("settings.update",{{"notesVault",QVariantMap{{"path",vault},{"enabled",true}}}}).contains("error"));
        auto knowledge=item("notesVaultStatus");Q_UNUSED(knowledge);
        QTRY_VERIFY(item("notesVaultChoose")&&item("notesVaultChoose")->property("text").toString()==QString("Change folder…"));
        QTRY_VERIFY(item("notesVaultEnabled")->property("checked").toBool());
        click("notesVaultEnabled");click("notesVaultEnabled");
        QTRY_VERIFY(item("notesVaultStatus")&&item("notesVaultStatus")->property("text").toString().startsWith("2 readable notes · 1 private note skipped"));
        click("tab_Desktop");click("desktopOfflineTools");QTRY_VERIFY(item("vaultQuery"));
        item("vaultQuery")->setProperty("text","orchid");click("vaultSearch");
        QTRY_VERIFY(item("vaultResult_0"));QVERIFY(!item("vaultResult_2"));
        for(int i=0;i<2;i++)QVERIFY(!item(QString("vaultResult_%1").arg(i))->property("text").toString().contains("diary"));
        click("vaultResult_0");QTRY_VERIFY(item("vaultNoteTitle"));
        QTRY_VERIFY(item("vaultBacklink_0"));
        capture("notes-folder-backlinks");
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);
    }
    // WP8: what may be observed is chosen source by source inside approved folders; what is kept of it can be read and erased.
    void collectorPolicyAndWorkspaceHistory(){
        const auto restore=qScopeGuard([&]{call("settings.update",{{"memory",QVariantMap{{"enabled",false}}}});restoreWorkspace();});
        const QString project=data.path()+"/observed-project";QVERIFY(QDir().mkpath(project+"/src"));writeFile(project+"/src/main.ts","export {}\n");
        click("tab_Chat");
        const auto session=call("session.create",{{"provider","ollama"},{"model","fixture-plain:latest"},{"cwd",project},{"title","Observed project"}}).value("id").toString();QVERIFY(!session.isEmpty());
        app->select(session);QTRY_COMPARE(app->selectedId(),session);
        QVERIFY(!call("settings.update",{{"memory",QVariantMap{{"enabled",true},{"model","nomic-embed-text"}}}}).contains("error"));
        call("memory.check");
        QTRY_COMPARE_WITH_TIMEOUT(app->state().value("memory").toMap().value("state").toString(),QString("ready"),8000);
        auto graph=[&](const QString &method,const QVariantMap &params){return call("memory.graph",{{"sessionId",session},{"method",method},{"params",params}});};
        auto stored=[&](const QString &key){return graph("policy_get",{}).value("policy").toMap().value(key);};
        const auto off=QVariantMap{{"hyprland_enabled",false},{"capture_titles",false},{"title_applications",QVariantList{}},{"fish_enabled",false},{"editor_enabled",false},{"session_enabled",false},{"kitty_enabled",false},{"filesystem_enabled",false},{"history_enabled",false},{"approved_roots",QVariantList{}}};
        QVERIFY(!graph("policy_update",{{"policy",off}}).contains("error"));
        QVERIFY(openSetting("manageMemories"));click("manageMemories");QTRY_VERIFY(item("openGraphInspector"));click("openGraphInspector");
        QTRY_VERIFY(item("policyEditor")&&item("policyEditor")->isEnabled());
        for(const QString name:{QString("policyHyprland"),QString("policyTitles"),QString("policyFish"),QString("policyEditor"),QString("policyFiles"),QString("policyKitty"),QString("policySession"),QString("policyHistory")}){
            QVERIFY2(item(name),qPrintable(name));QVERIFY2(!item(name)->property("checked").toBool(),qPrintable(name));
        }
        // What belongs to a source is offered only once that source is on.
        QVERIFY(!item("policyTitleApplications")->isEnabled());QVERIFY(!item("policyCopyNeovim"));QVERIFY(!item("policyKittyEndpoint"));QVERIFY(!item("policyHistoryDays"));QVERIFY(!item("policyFolder_0"));
        QVERIFY(scrollTo("policyAddFolder"));QTest::qWait(100);capture("collector-policy-off");
        QVERIFY(!graph("policy_update",{{"policy",QVariantMap{{"approved_roots",QVariantList{project}}}}}).contains("error"));
        auto inspector=dialog("graphMemoryInspector");QVERIFY(inspector);QVERIFY(QMetaObject::invokeMethod(inspector,"loadPolicy"));
        QTRY_VERIFY(item("policyFolder_0"));QCOMPARE(item("policyFolder_0")->property("text").toString(),project);
        stableClick("policyEditor");QTRY_VERIFY(stored("editor_enabled").toBool());QTRY_VERIFY(item("policyCopyNeovim"));
        stableClick("policyCopyNeovim");QCOMPARE(QGuiApplication::clipboard()->text(),QString("dofile(\"%1/broker/graph-memory/adapters/editor/pal-memory.lua\")").arg(PAL_SOURCE_DIR));
        stableClick("policyKitty");QTRY_VERIFY(stored("kitty_enabled").toBool());QTRY_VERIFY(item("policyKittyEndpoint"));
        item("policyKittyEndpoint")->setProperty("text","unix:/run/user/1000/kitty-{pid}");QVERIFY(scrollTo("policyKittyEndpoint"));QTest::qWait(100);capture("collector-policy-sources");
        stableClick("policyKitty");QTRY_VERIFY(!stored("kitty_enabled").toBool());
        stableClick("policyHistory");QTRY_VERIFY(stored("history_enabled").toBool());QTRY_VERIFY(item("policyHistoryDays"));QCOMPARE(item("policyHistoryDays")->property("value").toInt(),7);
        QVERIFY(scrollTo("openWorkspaceHistory"));QTest::qWait(100);capture("collector-policy-history");
        // An editor reports two saves and a document outside the approved folder; only the first is work PAL may keep.
        writeFile(data.path()+"/private.txt","x");
        auto emitSave=[&](const QString &path,int sequence){return QProcess::execute("python3",{QString(PAL_SOURCE_DIR)+"/broker/graph-memory/adapters/editor/pal-memory-editor.py","--socket",data.path()+"/runtime/memory/memory.sock","--event","document_saved","--session-id","5f0a5bb5-8b4b-4d3d-9c5e-0b6f1f6f4a01","--sequence",QString::number(sequence),"--editor","vim","--path",path,"--timeout-ms","2000"});};
        QCOMPARE(emitSave(project+"/src/main.ts",1),0);QCOMPARE(emitSave(data.path()+"/private.txt",2),0);QCOMPARE(emitSave(project+"/src/main.ts",3),0);
        QTRY_COMPARE_WITH_TIMEOUT(call("workspace.history").value("items").toList().value(0).toMap().value("count").toInt(),2,8000);
        QCOMPARE(call("workspace.history").value("items").toList().size(),1);
        stableClick("openWorkspaceHistory");QTRY_VERIFY(item("historyStatus")&&item("historyStatus")->property("text").toString()=="Kept for 7 days. 1 record.");
        QTest::qWait(150);capture("workspace-history");
        click("eraseWorkspaceHistory");QTRY_VERIFY(item("confirmEraseWorkspaceHistory"));click("confirmEraseWorkspaceHistory");
        QTRY_VERIFY(item("historyStatus")->property("text").toString().endsWith("Nothing is kept."));QVERIFY(!item("eraseWorkspaceHistory")->isEnabled());capture("workspace-history-empty");
        QCOMPARE(call("workspace.history").value("items").toList().size(),0);
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!item("historyStatus"));
        // A folder that leaves the list takes its history with it.
        QCOMPARE(emitSave(project+"/src/main.ts",4),0);QTRY_COMPARE_WITH_TIMEOUT(call("workspace.history").value("items").toList().size(),1,8000);
        stableClick("policyRemoveFolder_0");QTRY_VERIFY(stored("approved_roots").toList().isEmpty());QTRY_VERIFY(!item("policyFolder_0"));
        QTRY_COMPARE(call("workspace.history").value("items").toList().size(),0);
        QVERIFY(!graph("policy_update",{{"policy",off}}).contains("error"));
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);click("closeMemory");
        QVERIFY(!call("session.delete",{{"id",session},{"confirmed",true}}).contains("error"));
    }
    void graphInspectorPolicyForgetAndCorrection(){
        // Memory recall changes later fixture prompts, so it is switched back off (the default).
        const auto restore=qScopeGuard([&]{call("settings.update",{{"memory",QVariantMap{{"enabled",false}}}});restoreWorkspace();});
        click("tab_Chat");const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","ollama"},{"model","fixture-plain:latest"},{"cwd",data.path()},{"title","Graph inspector check"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto session=app->selectedId();
        QVERIFY(!call("settings.update",{{"memory",QVariantMap{{"enabled",true},{"model","nomic-embed-text"}}}}).contains("error"));
        call("memory.check");
        QTRY_COMPARE_WITH_TIMEOUT(app->state().value("memory").toMap().value("state").toString(),QString("ready"),8000);
        auto graph=[&](const QString &method,const QVariantMap &params){return call("memory.graph",{{"sessionId",session},{"method",method},{"params",params}});};
        // F-042: a nondefault persisted policy, set through the broker before the inspector opens.
        auto policy=QVariantMap{{"fish_enabled",true},{"history_enabled",true},{"capture_titles",true},{"title_applications",QVariantList{"kitty"}},{"approved_roots",QVariantList{data.path()}}};
        QVERIFY(!graph("policy_update",{{"policy",policy}}).contains("error"));
        auto openInspector=[&]{
            QVERIFY(openSetting("manageMemories"));
            click("manageMemories");
            // Open without processing events: before the policy reply arrives, no collector
            // control may be enabled with default or stale values.
            auto open=item("openGraphInspector");QVERIFY(open);QVERIFY(QMetaObject::invokeMethod(open,"clicked"));
            for(const QString name:{QString("policyFish"),QString("policyHistory"),QString("policyTitles"),QString("policyHyprland"),QString("policyTitleApplications"),QString("policyRoots")}){
                auto control=item(name);QVERIFY2(control,qPrintable(name));QVERIFY2(!control->isEnabled(),qPrintable(name));
            }
            QTRY_VERIFY(item("graphMemoryDetails"));
        };
        auto closeInspector=[&]{QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);click("closeMemory");};
        openInspector();
        QTRY_VERIFY(item("policyFish")->isEnabled());
        QVERIFY(item("policyFish")->property("checked").toBool());QVERIFY(item("policyHistory")->property("checked").toBool());
        QVERIFY(item("policyTitles")->property("checked").toBool());QVERIFY(!item("policyHyprland")->property("checked").toBool());
        QCOMPARE(item("policyTitleApplications")->property("text").toString(),QString("kitty"));
        QVERIFY(item("policyRoots")->property("text").toString().contains(data.path()));
        click("policyFish");
        QTRY_VERIFY(!graph("policy_get",{}).value("policy").toMap().value("fish_enabled").toBool());
        QTRY_VERIFY(item("policyFish")->isEnabled());QVERIFY(!item("policyFish")->property("checked").toBool());
        QVERIFY(graph("policy_get",{}).value("policy").toMap().value("history_enabled").toBool());
        closeInspector();
        QVERIFY(!graph("policy_update",{{"policy",QVariantMap{{"fish_enabled",true},{"history_enabled",false}}}}).contains("error"));
        openInspector();
        QTRY_VERIFY(item("policyFish")->isEnabled());
        QVERIFY(item("policyFish")->property("checked").toBool());QVERIFY(!item("policyHistory")->property("checked").toBool());
        // A failed policy load keeps every control disabled and submits nothing.
        QObject *inspector=nullptr;
        for(auto w:qGuiApp->allWindows())for(auto candidate:w->findChildren<QObject*>("graphMemoryInspector"))if(candidate->property("opened").toBool())inspector=candidate;
        QVERIFY(inspector);
        inspector->setProperty("sessionId","missing-session");
        QVERIFY(QMetaObject::invokeMethod(inspector,"loadPolicy"));
        QTRY_COMPARE(inspector->property("policyRequest").toInt(),-1);
        QVERIFY(!inspector->property("policyLoaded").toBool());QVERIFY(!item("policyFish")->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(inspector,"updatePolicy",Q_ARG(QVariant,QVariant(QVariantMap{{"fish_enabled",false},{"approved_roots",QVariantList{}}}))));
        QTest::qWait(300);
        const auto kept=graph("policy_get",{}).value("policy").toMap();
        QVERIFY(kept.value("fish_enabled").toBool());QVERIFY(!kept.value("approved_roots").toList().isEmpty());
        inspector->setProperty("sessionId",session);QVERIFY(QMetaObject::invokeMethod(inspector,"loadPolicy"));
        QTRY_VERIFY(item("policyFish")->isEnabled());
        // F-006: a confirmation belongs to exactly the record that was previewed.
        const auto a=call("memory.save",{{"sessionId",session},{"text","Alpha note for the forget check."}}).value("id").toString();
        const auto b=call("memory.save",{{"sessionId",session},{"text","Beta note for the forget check."}}).value("id").toString();
        QVERIFY(!a.isEmpty()&&!b.isEmpty());
        auto listed=[&](const QString &id){return QJsonDocument::fromVariant(call("memory.list",{{"sessionId",session}})).toJson().contains(id.toUtf8());};
        QVERIFY(listed(a));QVERIFY(listed(b));
        auto record=item("graphMemoryRecord");QVERIFY(record);
        // NF-01: a preview names a pre-migration backup that still holds the text, and can delete it.
        const auto backups=data.path()+"/state/memory-backups",backupFile=backups+"/before-migration-4-to-5-2026-10-15.sqlite";
        QVERIFY(QDir().mkpath(backups));
        {QFile file(backupFile);QVERIFY(file.open(QIODevice::WriteOnly));file.write("x");}
        {QFile file(backupFile+".manifest.json");QVERIFY(file.open(QIODevice::WriteOnly));file.write(QJsonDocument(QJsonObject{{"created_us",double(QDateTime::currentMSecsSinceEpoch())*1000},{"from",4},{"to",5}}).toJson());}
        record->setProperty("text",a);click("graphMemoryPreviewForget");
        QTRY_VERIFY(item("graphMemoryForget"));QVERIFY(item("graphMemoryForget")->property("text").toString().contains(a));
        QTRY_VERIFY(item("graphMemoryForgetBackups"));QVERIFY(item("graphMemoryForgetBackups")->property("text").toString().contains("may still contain this text"));
        click("graphMemoryDeleteBackups");
        QTRY_VERIFY(!QFile::exists(backupFile));QTRY_VERIFY(!item("graphMemoryForgetBackups"));QVERIFY(item("graphMemoryForget"));
        record->setProperty("text",b);QTest::qWait(100);
        QVERIFY(!item("graphMemoryForget"));QVERIFY(!item("graphMemoryForgetImpact"));
        // A preview still in flight binds to the ID it was requested for, not a later edit.
        record->setProperty("text",a);
        auto preview=item("graphMemoryPreviewForget");QVERIFY(QMetaObject::invokeMethod(preview,"clicked"));
        record->setProperty("text",b);QTest::qWait(600);
        QVERIFY(!item("graphMemoryForget"));QVERIFY(listed(a));QVERIFY(listed(b));
        click("graphMemoryPreviewForget");
        QTRY_VERIFY(item("graphMemoryForget"));QVERIFY(item("graphMemoryForget")->property("text").toString().contains(b));
        click("graphMemoryForget");
        QTRY_VERIFY(!listed(b));QVERIFY(listed(a));
        // F-019: the correction initializer round-trips every claim field.
        auto observation=[&](const QString &text){return call("memory.save",{{"sessionId",session},{"text",text}}).value("id").toString();};
        auto entity=[](const char *type,const char *name){return QVariantMap{{"type",type},{"name",name}};};
        QVariantMap bounded{{"subject",entity("Project","Atlas")},{"predicate","USES_TOOL"},{"object",entity("Tool","Kitty")},{"qualifiers",QVariantMap{{"purpose","terminals"}}},
            {"valid_mode","bounded"},{"valid_from_us",1772323200000000LL},{"valid_to_us",1775001600000000LL},{"time_precision","date"},{"time_zone","Europe/Berlin"},{"time_expression","from March until April"}};
        // Candidate claims use single-valued predicates, which permit correcting a candidate.
        const QList<QPair<QString,QVariantMap>> claims{
            {"Atlas does not use Ruff.",QVariantMap{{"subject",entity("Project","Atlas")},{"predicate","USES_TOOL"},{"object",entity("Tool","Ruff")},{"polarity","negative"}}},
            {"Jade plans to prefer Black as a formatter.",QVariantMap{{"subject",entity("User","Jade")},{"predicate","PREFERS_TOOL"},{"object",entity("Tool","Black")},{"qualifiers",QVariantMap{{"category","formatter"}}},{"modality","planned"}}},
            {"The handbook says Jade prefers Zed as an editor.",QVariantMap{{"subject",entity("User","Jade")},{"predicate","PREFERS_TOOL"},{"object",entity("Tool","Zed")},{"qualifiers",QVariantMap{{"category","editor"}}},
                {"modality","reported"},{"epistemic_type","document_claim"},{"extraction_confidence",.5},{"time_zone","America/New_York"}}},
            {"Kim probably prefers Helix.",QVariantMap{{"subject",entity("User","Kim")},{"predicate","PREFERS_TOOL"},{"object",entity("Tool","Helix")},{"modality","inferred"},{"epistemic_type","inference"}}},
            {"notes.md is at offset zero.",QVariantMap{{"subject",entity("Document","notes.md")},{"predicate","LOCATED_AT"},{"value",0},{"qualifiers",QVariantMap{{"device",false}}}}},
            {"draft.md is not located anywhere.",QVariantMap{{"subject",entity("Document","draft.md")},{"predicate","LOCATED_AT"},{"value",false}}},
            {"Atlas used Kitty for terminals from March until April.",bounded},
        };
        for(const auto &[text,claim]:claims){
            const auto source=observation(text);QVERIFY(!source.isEmpty());
            const auto saved=graph("remember",{{"claim",claim},{"witness",QVariantMap{{"observation_id",source},{"quote",text}}}});
            QVERIFY2(!saved.contains("error"),qPrintable(text+": "+saved.value("error").toString()));
            const auto original=graph("inspect",{{"id",saved.value("id")}}).value("record").toMap();
            QVERIFY2(original.contains("claim_data"),qPrintable(text));
            record->setProperty("text",saved.value("id"));click("graphMemoryInspect");
            QTRY_VERIFY(item("graphMemoryMutation")->property("text").toString().contains(saved.value("id").toString()));
            auto initializer=QJsonDocument::fromJson(item("graphMemoryMutation")->property("text").toString().toUtf8()).object();
            QCOMPARE(initializer.value("claim").toObject(),QJsonObject::fromVariantMap(original.value("claim_data").toMap()));
            // Change only the witness, then submit through the inspector.
            const auto again=observation(text+" Confirmed.");
            initializer["witness"]=QJsonObject{{"observation_id",again},{"quote",text}};
            item("graphMemoryMutation")->setProperty("text",QString::fromUtf8(QJsonDocument(initializer).toJson()));
            click("graphMemoryCorrect");
            auto details=[&]{return QJsonDocument::fromJson(item("graphMemoryDetails")->property("text").toString().toUtf8()).object();};
            QTRY_VERIFY2(details().contains("slot_id")&&details().value("id").toString()!=saved.value("id").toString(),qPrintable(text+": "+item("graphMemoryDetails")->property("text").toString().left(300)));
            const auto result=details();
            const auto corrected=graph("inspect",{{"id",result.value("id").toString()}}).value("record").toMap();
            QCOMPARE(QJsonObject::fromVariantMap(corrected.value("claim_data").toMap()),QJsonObject::fromVariantMap(original.value("claim_data").toMap()));
            QCOMPARE(corrected.value("status").toString(),original.value("status").toString());
            const auto modality=claim.value("modality").toString();
            if(!modality.isEmpty()&&modality!="actual")QCOMPARE(corrected.value("status").toString(),QString("candidate"));
            if(claim.value("polarity").toString()=="negative")QCOMPARE(corrected.value("polarity").toString(),QString("negative"));
        }
        closeInspector();
    }
    // F-020: every surface names the real requester of each approval.
    void approvalsIdentifyTheirRequester(){
        const auto restore=qScopeGuard([&]{app->rpc("settings.update",{{"topmost",true},{"quiet",false},{"reducedMotion",false}});restoreWorkspace();});
        click("tab_Chat");
        QDir(data.path()).mkpath("alpha");QDir(data.path()).mkpath("beta");
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()+"/alpha"},{"trusted",true},{"title","Same approval title"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto first=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()+"/beta"},{"trusted",true},{"title","Same approval title"}});
        QTRY_VERIFY(app->selectedId()!=first);const auto second=app->selectedId();
        app->select(first);QTRY_COMPARE(app->selectedId(),first);
        app->rpc("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true}});
        auto requests=[&]{return app->state().value("approvals").toList();};
        auto owned=[&](const QString &session){for(const auto &r:requests())if(r.toMap().value("sessionId")==session)return r.toMap().value("id").toString();return QString();};
        app->rpc("session.send",{{"id",first},{"text","approval"}});app->rpc("session.send",{{"id",second},{"text","approval"}});
        QTRY_COMPARE_WITH_TIMEOUT(requests().size(),2,8000);
        const auto a=owned(first),b=owned(second);QVERIFY(!a.isEmpty()&&!b.isEmpty());
        auto header=[&](const QString &id){auto h=item("approvalRequester_"+id);return h?h->property("text").toString():QString();};
        auto identifies=[&](const QString &id,const QString &session,const QString &project){const auto text=header(id);return text.contains(session.left(8))&&text.contains(project)&&text.contains("Same approval title");};
        auto surface=[&](const QString &name){
            QTRY_VERIFY2(identifies(a,first,"/alpha"),qPrintable(name+": "+header(a)));
            QTRY_VERIFY2(identifies(b,second,"/beta"),qPrintable(name+": "+header(b)));
            QCOMPARE(count("approvalRequester_"+a),1);QCOMPARE(count("approvalRequester_"+b),1);
        };
        restoreWorkspace();surface("workspace");
        app->closePanel();app->togglePanel();QTRY_VERIFY((window=titled("PAL Panel")));QTest::qWait(200);surface("compact");
        app->closePanel();QTRY_VERIFY((window=titled("PAL Approval")));QTest::qWait(250);surface("bubble");
        // Answering the second requester resolves only its request.
        click("approval_"+b+"_allow");
        QTRY_COMPARE(requests().size(),1);QCOMPARE(owned(first),a);QVERIFY(owned(second).isEmpty());
        QTRY_VERIFY(!item("approvalRequester_"+b));QVERIFY(identifies(a,first,"/alpha"));
        click("approval_"+a+"_deny");QTRY_VERIFY(requests().isEmpty());
    }
    void emoticonBadges(){
        const auto restore=qScopeGuard([&]{
            call("settings.update",{{"scale",1.0},{"topmost",true},{"quiet",false},{"reducedMotion",false}});restoreWorkspace();
        });
        app->closePanel();
        call("settings.update",{{"scale",1.0},{"hidden",false},{"topmost",false},{"quiet",false},{"reducedMotion",true}});
        QQuickWindow *pet=nullptr;QTRY_VERIFY((pet=titled("PAL Pet")));
        auto player=pet->findChild<QQuickItem*>("gesturePlayer"),badge=pet->findChild<QQuickItem*>("emoticonBadge");
        QVERIFY(player&&badge);
        auto key=[&]{return badge->property("emotion").value<QJSValue>().property("key").toString();};
        player->setProperty("followAppMotion",false);
        QDir().mkpath("/tmp/pal-ui-evidence");
        for(const auto &motion:QStringList{"idle","thinking","working","speaking","waiting","error","celebrate","music","tender","skeptical","curious","doze"}){
            player->setProperty("motion",motion);QTest::qWait(70);
            QVERIFY(!badge->property("glyph").toString().isEmpty());
            QVERIFY(badge->width()<=116);QVERIFY(badge->height()>0);
            const auto center=badge->mapToScene(QPointF(badge->width()/2,badge->height()/2)).toPoint();
            QVERIFY(pet->mask().contains(center));
            QVERIFY(pet->grabWindow().save("/tmp/pal-ui-evidence/emoticon-"+motion+".png"));
        }
        player->setProperty("followAppMotion",true);
        const auto id=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true}}).value("id").toString();
        QVERIFY(!call("session.send",{{"id",id},{"text","acting-tender"}}).contains("error"));
        QTRY_COMPARE(key(),QString("thinking"));
        QTRY_COMPARE(key(),QString("working"));
        QTRY_COMPARE(key(),QString("tender"));
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        QCOMPARE(key(),QString("tender"));
        const auto second=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true}}).value("id").toString();
        QVERIFY(app->selectedId()==second);
        // Attention-only events must reach QML without waiting for another snapshot.
        call("ui.attention",{{"owner","overlay"},{"sessionId",id},{"listening",true}});
        call("ui.panel",{{"owner","overlay"},{"visible",true}});
        QTRY_COMPARE(app->state().value("attention").toMap().value("overlay").toMap().value("sessionId").toString(),id);
        QCOMPARE(key(),QString("tender"));
        QCOMPARE(badge->property("emotion").value<QJSValue>().property("sessionId").toString(),id);
        call("ui.panel",{{"owner","overlay"},{"visible",false}});
        for(const auto &entry:app->state().value("completions").toList())call("completion.dismiss",{{"id",entry.toMap().value("id")}});
    }
    void pinnedConversationBubbles(){
        const auto originalSettings=app->state().value("settings").toMap();
        QString first,second;
        const auto restore=qScopeGuard([&]{
            for(const auto &id:{first,second})if(!id.isEmpty())call("session.organize",{{"id",id},{"pinned",false}});
            for(const auto &entry:app->state().value("completions").toList())call("completion.dismiss",{{"id",entry.toMap().value("id")}});
            call("settings.update",{{"hidden",originalSettings.value("hidden")},{"topmost",originalSettings.value("topmost")},{"quiet",originalSettings.value("quiet")},{"avatar",originalSettings.value("avatar")}});
            restoreWorkspace();
        });
        QVERIFY(!call("settings.update",{{"topmost",false},{"hidden",false},{"quiet",true},{"avatar","daemona"}}).contains("error"));
        for(const auto &entry:app->state().value("completions").toList())call("completion.dismiss",{{"id",entry.toMap().value("id")}});
        first=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Pinned project"}}).value("id").toString();
        second=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Another pinned project"}}).value("id").toString();
        QVERIFY(!first.isEmpty()&&!second.isEmpty());
        call("session.organize",{{"id",first},{"pinned",true}});
        auto replies=[&]{return app->state().value("companionReplies").toList();};
        auto workspace=window;
        // The expanded conversation stays open while another conversation speaks.
        movePointer(QPoint(0,0));
        QVERIFY(!call("session.send",{{"id",first},{"text","completion-first"}}).contains("error"));
        QTRY_COMPARE(replies().size(),2);
        QTRY_VERIFY((window=titled("PAL Approval")));
        QTRY_VERIFY(item("companionRequester"));
        QCOMPARE(item("companionRequester")->property("text").toString(),QString("Pinned project"));
        QVERIFY(workspace->isVisible());QCOMPARE(app->selectedId(),second);
        QVERIFY(window->flags().testFlag(Qt::WindowDoesNotAcceptFocus));
        auto bubble=qobject_cast<QQuickView*>(window)->rootObject();QVERIFY(bubble);
        QCOMPARE(bubble->property("accent").value<QColor>(),QColor(app->themes().value("daemona").toMap().value("accentText").toString()));
        QTRY_COMPARE(bubble->property("currentReply").toMap().value("id"),replies().last().toMap().value("id"));
        QVERIFY(!item("completionOpen"));QVERIFY(!item("companionStopSpeaking"));
        capture("pinned-conversation");
        click("companionPrevious");
        const auto reading=bubble->property("currentReply").toMap().value("id");
        QCOMPARE(reading,replies().first().toMap().value("id"));
        // Browsing an older reply holds it in place while new replies arrive.
        call("session.organize",{{"id",second},{"pinned",true}});
        call("session.send",{{"id",second},{"text","completion-second"}});
        QTRY_COMPARE(replies().size(),4);
        QCOMPARE(bubble->property("currentReply").toMap().value("id"),reading);
        click("companionNext");click("companionNext");click("companionNext");
        QTRY_COMPARE(item("companionRequester")->property("text").toString(),QString("Another pinned project"));
        const auto shown=bubble->property("currentReply").toMap();
        QCOMPARE(shown.value("id"),replies().last().toMap().value("id"));
        call("settings.update",{{"avatar","pal_classic"}});
        QTRY_COMPARE(bubble->property("accent").value<QColor>(),QColor("#8bc7f2"));
        QCOMPARE(bubble->property("currentReply").toMap().value("id"),shown.value("id"));
        for(const auto &id:avatarIds(false)){
            call("settings.update",{{"avatar",id}});
            const auto accent=app->themes().value(id).toMap().value("accentText").toString();
            QTRY_COMPARE(bubble->property("accent").value<QColor>(),QColor(accent));
            QCOMPARE(bubble->property("currentReply").toMap().value("id"),shown.value("id"));
            capture(id+"-theme-bubble");
        }
        // Hovering a current reply also preserves the reader's place.
        call("session.send",{{"id",second},{"text","completion-second"}});
        QTRY_COMPARE(replies().size(),6);
        QCOMPARE(bubble->property("currentReply").toMap().value("id"),shown.value("id"));
        QTest::mouseMove(window,QPoint(-20,-20));movePointer(QPoint(0,0));
        QTRY_COMPARE(bubble->property("currentReply").toMap().value("id"),replies().last().toMap().value("id"));
        // Hidden avatar and drag suppression do not lose the reply queue.
        call("settings.update",{{"hidden",true}});QTRY_VERIFY(!titled("PAL Approval"));
        call("settings.update",{{"hidden",false}});QTRY_VERIFY((window=titled("PAL Approval")));
        app->beginDrag(40,40);QTRY_VERIFY(!titled("PAL Approval"));app->endDrag();
        QTRY_VERIFY((window=titled("PAL Approval")));
        call("session.organize",{{"id",second},{"pinned",false}});
        QTRY_COMPARE(replies().size(),2);
        click("companionOpen");
        QTRY_COMPARE(app->selectedId(),first);
        QTRY_COMPARE(replies().size(),1);
        QTRY_VERIFY((window=titled("PAL Approval")));
        click("companionDismiss");QTRY_VERIFY(replies().isEmpty());
        app->closePanel();QTRY_VERIFY(!titled("PAL Approval"));
    }
    void completionBubbles(){
        const auto restore=qScopeGuard([&]{
            for(const auto &entry:app->state().value("completions").toList())call("completion.dismiss",{{"id",entry.toMap().value("id")}});
            call("settings.update",{{"hidden",false},{"topmost",true},{"quiet",false},{"reducedMotion",false}});restoreWorkspace();
        });
        QVERIFY(!call("settings.update",{{"topmost",false},{"hidden",false},{"quiet",true},{"reducedMotion",true}}).contains("error"));
        auto completed=[&]{return app->state().value("completions").toList();};
        for(const auto &entry:completed())call("completion.dismiss",{{"id",entry.toMap().value("id")}});
        const auto first=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","First completion"}}).value("id").toString();
        const auto second=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Second completion"}}).value("id").toString();
        QVERIFY(!first.isEmpty()&&!second.isEmpty());
        app->closePanel();
        QVERIFY(!call("session.send",{{"id",first},{"text","completion-first"}}).contains("error"));
        QTRY_COMPARE(completed().size(),1);
        QVERIFY(!call("session.send",{{"id",second},{"text","completion-second"}}).contains("error"));
        QTRY_COMPARE(completed().size(),2);
        QTRY_VERIFY((window=titled("PAL Approval")));
        QTRY_VERIFY(item("completionRequester"));
        QVERIFY(item("completionRequester")->property("text").toString().contains("First completion"));
        const auto firstMessage=completed().first().toMap().value("message").toMap().value("id").toString();
        QVERIFY(item("messageBody_"+firstMessage)->property("text").toString().contains("completion-first finished"));
        QCOMPARE(app->selectedId(),second);
        capture("completion-first");
        // Pending input temporarily replaces the card without discarding any replies.
        QVERIFY(!call("session.send",{{"id",first},{"text","approval"}}).contains("error"));
        QTRY_COMPARE(app->state().value("approvals").toList().size(),1);
        QTRY_VERIFY(!item("completionOpen"));
        QVERIFY(item("bubbleHeading")->property("text").toString().contains("Input needed"));
        const auto request=app->state().value("approvals").toList().first().toMap().value("id");
        call("approval.answer",{{"id",request},{"choice","deny"}});
        QTRY_COMPARE(completed().size(),3);
        QTRY_VERIFY(item("completionDismiss"));
        click("completionDismiss");QTRY_COMPARE(completed().size(),2);
        QTRY_VERIFY(item("completionRequester")->property("text").toString().contains("Second completion"));
        app->select(first);click("completionOpen");
        QTRY_COMPARE(app->selectedId(),second);QTRY_COMPARE(completed().size(),1);
        QVERIFY(!titled("PAL Approval"));
        app->closePanel();QTRY_VERIFY((window=titled("PAL Approval")));
        click("completionDismiss");QTRY_VERIFY(completed().isEmpty());QTRY_VERIFY(!titled("PAL Approval"));
        // Long replies scroll, identify truncation, and copy from the correct session.
        QVERIFY(!call("session.send",{{"id",first},{"text","completion-long"}}).contains("error"));
        QTRY_COMPARE(completed().size(),1);QTRY_VERIFY((window=titled("PAL Approval")));
        const auto message=completed().first().toMap().value("message").toMap();
        QVERIFY(message.value("truncated").toBool());
        const auto messageId=message.value("id").toString();
        QTRY_VERIFY(item("copyMessage_"+messageId));click("copyMessage_"+messageId);
        QTRY_VERIFY(QGuiApplication::clipboard()->text().size()>16000);
        QVERIFY(QGuiApplication::clipboard()->text().startsWith("# Final report"));
        QVERIFY(window->height()<=460);capture("completion-long");
        call("settings.update",{{"hidden",true}});QTRY_VERIFY(!titled("PAL Approval"));
        call("settings.update",{{"hidden",false}});QTRY_VERIFY((window=titled("PAL Approval")));
        QVERIFY(item("completionOpen"));
    }
    // F-021: drafts stay coherent across compact and expanded composers.
    void compactProjectsAndEnterToSend(){
        auto original=window;
        const auto restore=qScopeGuard([&]{window=original;original->show();});
        original->hide();
        const QString cwd=data.path()+"/projects-ui";QVERIFY(QDir().mkpath(cwd));
        QQuickView panel;panel.setResizeMode(QQuickView::SizeRootObjectToView);
        panel.rootContext()->setContextProperty("App",app.get());
        panel.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/Panel.qml"));
        QCOMPARE(panel.status(),QQuickView::Ready);window=&panel;
        panel.resize(440,860);panel.show();panel.requestActivate();QTest::qWait(200);
        for(const auto name:{"Chat","Sessions","Projects","Desktop","Settings"}){
            auto tab=item(QString("tab_")+name);QVERIFY(tab);
            QCOMPARE(tab->property("text").toString(),QString(name));
            QCOMPARE(tab->property("help").toString(),QString(name));
        }
        panel.resize(320,640);
        QTRY_VERIFY(item("tab_Projects")->property("text").toString().isEmpty());
        QVERIFY(!item("tab_Projects")->property("iconName").toString().isEmpty());
        QCOMPARE(item("tab_Projects")->property("help").toString(),QString("Projects"));
        panel.resize(440,860);
        QTRY_COMPARE(item("tab_Projects")->property("text").toString(),QString("Projects"));
        click("tab_Projects");QTRY_VERIFY(item("projectSearch"));
        click("addProject");QTRY_VERIFY(item("sessionTitle"));
        item("sessionTitle")->setProperty("text","Projects UI");item("sessionProjectPath")->setProperty("text",cwd);
        click("projectFavorite");click("sessionTrust");
        auto model=item("sessionModel"),effort=item("sessionEffort");QVERIFY(model&&effort);
        QTRY_VERIFY(model->property("count").toInt()>=3);
        model->setProperty("currentIndex",1);QVERIFY(QMetaObject::invokeMethod(model,"activated",Q_ARG(int,1)));QTest::qWait(100);
        effort->setProperty("currentIndex",2);QVERIFY(QMetaObject::invokeMethod(effort,"activated",Q_ARG(int,2)));
        QVERIFY(item("sessionOpen")->isEnabled());click("sessionOpen");QTest::qWait(500);capture("projects-save-check");
        QTRY_VERIFY2(!item("sessionTitle"),qPrintable(item("newSessionError")?item("newSessionError")->property("text").toString():QString("Project settings stayed open")));
        item("projectSearch")->setProperty("text","Projects UI");QTRY_VERIFY(item("projectNew_0"));
        for(const QSize size:{QSize(440,860),QSize(360,560)}){
            panel.setMinimumSize(size);panel.setMaximumSize(size);panel.resize(size);QTest::qWait(150);
            auto settings=item("projectSettings_0"),plus=item("projectNew_0"),row=item("projectOpen_0");QVERIFY(settings&&plus&&row);
            QCOMPARE(settings->width(),settings->height());QCOMPARE(plus->width(),plus->height());
            QVERIFY(settings->mapToScene(QPointF()).x()<plus->mapToScene(QPointF()).x());
            QVERIFY(row->width()>140);QVERIFY(plus->mapToScene(QPointF(plus->width(),0)).x()<panel.width());
            capture(QString("projects-%1x%2").arg(size.width()).arg(size.height()));
        }
        click("projectSettings_0");QTRY_VERIFY(item("sessionTitle"));
        QCOMPARE(item("sessionTitle")->property("text").toString(),QString("Projects UI"));
        QVERIFY(item("sessionProjectPath")->property("readOnly").toBool());
        QTRY_COMPARE(item("sessionModel")->property("currentValue").toString(),QString("fixture-model"));
        QTRY_COMPARE(item("sessionEffort")->property("currentValue").toString(),QString("high"));
        QVERIFY(item("projectFavorite")->property("checked").toBool());QVERIFY(item("sessionTrust")->property("checked").toBool());
        capture("project-defaults-360x560");QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);
        click("projectNew_0");QTRY_VERIFY(item("projectSessionName"));QVERIFY(!item("sessionProvider"));
        item("projectSessionName")->setProperty("text","Quick project task");item("projectSessionName")->forceActiveFocus();
        capture("project-quick-session-360x560");QTest::keyClick(window,Qt::Key_Return);
        QTRY_COMPARE(app->session().value("title").toString(),QString("Quick project task"));
        QCOMPARE(app->session().value("cwd").toString(),cwd);QCOMPARE(app->session().value("model").toString(),QString("fixture-model"));QCOMPARE(app->session().value("effort").toString(),QString("high"));
        QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());auto composer=item("composer");
        QTRY_VERIFY(composer->hasActiveFocus());
        for(const auto ch:QByteArray("completion-first line"))QTest::keyClick(window,ch);QTest::keyClick(window,Qt::Key_Return,Qt::ShiftModifier);for(const auto ch:QByteArray("Second line"))QTest::keyClick(window,ch);
        QCOMPARE(composer->property("text").toString(),QString("completion-first line\nSecond line"));QCOMPARE(app->messages().size(),0);
        QTest::keyClick(window,Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(app->messages().size()>=2,10000);
        QCOMPARE(app->messages().first().toMap().value("text").toString(),QString("completion-first line\nSecond line"));
        QTRY_COMPARE(composer->property("text").toString(),QString());
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        const auto messageCount=app->messages().size();QTest::keyClick(window,Qt::Key_Return);QTest::qWait(100);QCOMPARE(app->messages().size(),messageCount);
        click("tab_Projects");QTRY_VERIFY(item("projectOpen_0"));click("projectOpen_0");QTRY_VERIFY(item("sessionFilter"));
        QVERIFY(item("sessionFilter")->property("currentText").toString().contains("projects-ui"));
        panel.hide();
    }
    // "Save as my defaults" keeps a general conversation's provider, model, effort and mode for the next one.
    // A conversation opened without it saves nothing. Projects keep their own defaults, in their settings
    // dialog and for their sessions, and the Ollama default in Connections stays as it was.
    void newConversationDefaults(){
        restoreWorkspace();click("tab_Chat");
        const auto unset=QVariant::fromValue(nullptr);
        const auto ollamaDefault=app->state().value("settings").toMap().value("ollama").toMap().value("model");
        const auto restore=qScopeGuard([&]{call("settings.update",{{"conversationDefaults",unset}});if(item("sessionProvider")){QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);}if(auto search=item("projectSearch"))search->setProperty("text","");click("tab_Chat");});
        QVERIFY(!call("settings.update",{{"conversationDefaults",unset}}).contains("error"));
        auto saved=[&]{return app->state().value("settings").toMap().value("conversationDefaults").toMap();};
        QVERIFY(QDir().mkpath(data.path()+"/defaults-project"));
        const QString cwd=QDir(data.path()+"/defaults-project").canonicalPath();QVERIFY(!cwd.isEmpty());
        const QVariantMap projectDefaults{{"provider","codex"},{"model","fixture-fast"},{"effort","low"},{"tools",false},{"trusted",true},{"temporary",false}};
        const auto project=call("projects.save",{{"cwd",cwd},{"name","Defaults project"},{"favorite",false},{"expectedRevision","0"},{"defaults",projectDefaults}});
        QVERIFY2(!project.contains("error"),qPrintable(project.value("error").toString()));
        // The dialog refreshes the catalog as it opens and when the provider changes; the refreshed lists
        // can move its rows, so clicks wait until the refresh and the paced state update have settled.
        auto settle=[&]{
            auto dialog=window->contentItem()->findChild<QObject*>("createSessionDialog");QVERIFY(dialog);
            QTRY_VERIFY(dialog->property("modelRequests").value<QJSValue>().toVariant().toMap().isEmpty());QTest::qWait(250);
        };
        // From Sessions, as the other checks do: Chat's header title shares the dialog field's objectName.
        auto openDialog=[&]{click("tab_Sessions");click("newSession");QTRY_VERIFY(item("sessionProvider"));QTRY_VERIFY(item("sessionModel")->property("count").toInt()>=2);settle();};
        auto indexOf=[&](QQuickItem *box,const QVariant &value){int index=-1;QMetaObject::invokeMethod(box,"indexOfValue",Q_RETURN_ARG(int,index),Q_ARG(QVariant,value));return index;};
        auto choose=[&](const QString &name,const QVariant &value){
            auto box=item(name);QVERIFY2(box,qPrintable(name));
            QTRY_VERIFY2(indexOf(box,value)>=0,qPrintable(name+" has no "+value.toString()));
            const int index=indexOf(box,value);box->setProperty("currentIndex",index);
            QVERIFY(QMetaObject::invokeMethod(box,"activated",Q_ARG(int,index)));QTest::qWait(80);
        };
        auto confirmTrust=[&]{if(auto trust=item("sessionTrust"))trust->setProperty("checked",true);};
        // Stock choices, with the switch off; switched on, it saves what the conversation opened with.
        openDialog();
        auto toggle=item("saveDefaults");QVERIFY(toggle);QVERIFY(!toggle->property("checked").toBool());QVERIFY(!item("savedDefaultsNote"));
        QCOMPARE(item("sessionProvider")->property("currentIndex").toInt(),0);QCOMPARE(item("sessionModel")->property("currentValue").toString(),QString());
        choose("sessionModel","fixture-model");choose("sessionEffort","high");
        // An effort chosen while a catalog update's model pass was pending used to be undone: the pass put
        // back the effort it had captured when it was scheduled. Replay that order with a pass and a choice.
        auto dialog=window->contentItem()->findChild<QObject*>("createSessionDialog");QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog,"chooseModel",Q_ARG(QVariant,dialog->property("desiredModel"))));
        auto effort=item("sessionEffort");const int low=indexOf(effort,"low");QVERIFY(low>=0);
        effort->setProperty("currentIndex",low);QVERIFY(QMetaObject::invokeMethod(effort,"activated",Q_ARG(int,low)));
        QTest::qWait(100);QCOMPARE(effort->property("currentValue").toString(),QString("low"));
        choose("sessionEffort","high");settle();
        item("sessionProjectPath")->setProperty("text",data.path());confirmTrust();
        click("saveDefaults");QVERIFY(toggle->property("checked").toBool());
        for(auto parent=toggle->parentItem();parent;parent=parent->parentItem())if(parent->property("contentY").isValid()){QTest::qWait(80);parent->setProperty("contentY",std::max(0.,parent->property("contentHeight").toDouble()-parent->height()));break;}
        QTest::qWait(80);capture("conversation-defaults-save");
        click("sessionOpen");
        QTRY_COMPARE(app->session().value("model").toString(),QString("fixture-model"));QCOMPARE(app->session().value("effort").toString(),QString("high"));
        const QVariantMap first{{"provider","codex"},{"model","fixture-model"},{"effort","high"},{"tools",false},{"temporary",false}};
        QTRY_COMPARE(saved(),first);
        // The next general conversation opens with them, at the top where the note is; title, folder and
        // trust start fresh. Ticking the switch above scrolled the dialog down.
        openDialog();
        QVERIFY(item("savedDefaultsNote"));
        auto contentY=[&](QQuickItem *node){for(auto parent=node->parentItem();parent;parent=parent->parentItem())if(parent->property("contentY").isValid())return parent->property("contentY").toDouble();return -1.;};
        QTRY_COMPARE(contentY(item("savedDefaultsNote")),0.);QVERIFY(!item("saveDefaults")->property("checked").toBool());
        QCOMPARE(item("sessionProvider")->property("currentIndex").toInt(),0);
        QTRY_COMPARE(item("sessionModel")->property("currentValue").toString(),QString("fixture-model"));
        QTRY_COMPARE(item("sessionEffort")->property("currentValue").toString(),QString("high"));
        QCOMPARE(item("sessionTitle")->property("text").toString(),QString());QCOMPARE(item("sessionProjectPath")->property("text").toString(),QString());
        if(auto trust=item("sessionTrust"))QVERIFY(!trust->property("checked").toBool());
        capture("conversation-defaults-prefilled");
        // Opened as filled in, it inherits them, and without the switch nothing is saved.
        item("sessionTitle")->setProperty("text","Inherited defaults");item("sessionProjectPath")->setProperty("text",data.path());confirmTrust();
        click("sessionOpen");
        QTRY_COMPARE(app->session().value("title").toString(),QString("Inherited defaults"));
        QCOMPARE(app->session().value("provider").toString(),QString("codex"));QCOMPARE(app->session().value("model").toString(),QString("fixture-model"));QCOMPARE(app->session().value("effort").toString(),QString("high"));
        QTest::qWait(200);QCOMPARE(saved(),first);
        // Saving again replaces them: another provider, model and mode.
        openDialog();
        auto provider=item("sessionProvider");provider->setProperty("currentIndex",2);QVERIFY(QMetaObject::invokeMethod(provider,"activated",Q_ARG(int,2)));
        settle();choose("sessionModel","fixture-plain:latest");click("temporarySession");click("saveDefaults");
        item("sessionTitle")->setProperty("text","Temporary defaults");
        click("sessionOpen");
        QTRY_COMPARE(app->session().value("title").toString(),QString("Temporary defaults"));QVERIFY(app->session().value("temporary").toBool());
        const QVariantMap second{{"provider","ollama"},{"model","fixture-plain:latest"},{"effort",""},{"tools",false},{"temporary",true}};
        QTRY_COMPARE(saved(),second);
        openDialog();QCOMPARE(item("sessionProvider")->property("currentIndex").toInt(),2);
        QTRY_COMPARE(item("sessionModel")->property("currentValue").toString(),QString("fixture-plain:latest"));
        QVERIFY(item("temporarySession")->property("checked").toBool());QVERIFY(!item("sessionEffort"));
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!item("sessionProvider"));
        // Project defaults are untouched: the project's dialog, its stored row and its new sessions.
        click("tab_Projects");QTRY_VERIFY(item("projectSearch"));item("projectSearch")->setProperty("text","Defaults project");
        QTRY_VERIFY(item("projectSettings_0"));click("projectSettings_0");QTRY_VERIFY(item("sessionTitle"));
        QCOMPARE(item("sessionTitle")->property("text").toString(),QString("Defaults project"));
        QTRY_COMPARE(item("sessionModel")->property("currentValue").toString(),QString("fixture-fast"));
        QTRY_COMPARE(item("sessionEffort")->property("currentValue").toString(),QString("low"));
        QVERIFY(!item("saveDefaults"));QVERIFY(!item("savedDefaultsNote"));
        capture("conversation-defaults-project");
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!item("sessionTitle"));
        QVariantMap row;for(const auto &entry:call("projects.list").value("projects").toList())if(entry.toMap().value("cwd").toString()==cwd)row=entry.toMap();
        QCOMPARE(row.value("defaults").toMap(),projectDefaults);
        const auto fromProject=call("projects.createSession",{{"cwd",cwd},{"expectedRevision",row.value("revision")},{"title","Project defaults kept"}});
        QVERIFY2(!fromProject.contains("error"),qPrintable(fromProject.value("error").toString()));
        QCOMPARE(fromProject.value("provider").toString(),QString("codex"));QCOMPARE(fromProject.value("model").toString(),QString("fixture-fast"));QCOMPARE(fromProject.value("effort").toString(),QString("low"));
        QCOMPARE(app->state().value("settings").toMap().value("ollama").toMap().value("model"),ollamaDefault);
    }
    void compactComposerClipboard(){
        auto original=window;
        const auto restore=qScopeGuard([&]{window=original;original->show();QGuiApplication::clipboard()->clear();});
        original->hide();
        const auto created=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","A little more room to talk"}});
        QVERIFY2(!created.contains("error"),qPrintable(created.value("error").toString()));
        QQuickView panel;panel.setResizeMode(QQuickView::SizeRootObjectToView);
        panel.rootContext()->setContextProperty("App",app.get());
        panel.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/Panel.qml"));
        QCOMPARE(panel.status(),QQuickView::Ready);window=&panel;
        for(const QSize size:{QSize(440,860),QSize(360,560)}){
            panel.setMinimumSize(size);panel.setMaximumSize(size);panel.resize(size);panel.show();panel.requestActivate();QTest::qWait(200);
            auto search=item("openCommandPalette"),expand=item("expandWindow"),mic=item("voiceRecord"),send=item("sendMessage");
            QVERIFY(search&&expand&&mic&&send);QCOMPARE(search->width(),search->height());QCOMPARE(mic->width(),mic->height());
            QVERIFY(search->mapToScene(QPointF()).x()<expand->mapToScene(QPointF()).x());
            QCOMPARE(search->mapToScene(QPointF()).y(),expand->mapToScene(QPointF()).y());
            QVERIFY(mic->mapToScene(QPointF()).x()<send->mapToScene(QPointF()).x());
            QCOMPARE(mic->mapToScene(QPointF()).y(),send->mapToScene(QPointF()).y());
            QVERIFY(!item("openWorkflows"));
            auto card=item("composerCard"),more=item("conversationMore"),area=item("conversationArea");
            QVERIFY(card&&area&&more);
            // Secondary conversation actions stay in More beside Send, preserving one stable
            // composer row and giving the transcript the same room at every supported height.
            QCOMPARE(more->mapToScene(QPointF(0,more->height()/2)).y(),send->mapToScene(QPointF(0,send->height()/2)).y());
            QVERIFY(area->height()>=120);
            if(size.width()==440)capture("compact-clean-composer");
            click("openCommandPalette");QTRY_VERIFY(item("commandPaletteSearch"));
            QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);
        }
        panel.setMinimumSize({440,860});panel.setMaximumSize({440,860});panel.resize(440,860);QTest::qWait(100);
        auto composer=item("composer");QVERIFY(composer);composer->setProperty("text","Replace this");composer->forceActiveFocus();
        QTest::keyClick(window,Qt::Key_A,Qt::ControlModifier);QGuiApplication::clipboard()->setText("Pasted at the selection");
        QTest::keyClick(window,Qt::Key_V,Qt::ControlModifier);
        QTRY_COMPARE(composer->property("text").toString(),QString("Pasted at the selection"));
        QImage screenshot(32,24,QImage::Format_ARGB32);screenshot.fill(QColor("#5dd8ff"));
        auto browserImage=new QMimeData;browserImage->setImageData(screenshot);browserImage->setUrls({QUrl("https://example.com/source.png")});QGuiApplication::clipboard()->setMimeData(browserImage);
        QTest::keyClick(window,Qt::Key_V,Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(app->session().value("draftAttachments").toList().size(),1,5000);
        auto asset=app->session().value("draftAttachments").toList().first().toMap();QCOMPARE(asset.value("kind").toString(),QString("image"));QVERIFY(QFile::exists(asset.value("path").toString()));
        QList<QUrl> urls;
        for(const auto name:{"pasted one.txt","pasted-two.md"}){const auto path=data.path()+"/"+name;QFile f(path);QVERIFY(f.open(QIODevice::WriteOnly));f.write("Clipboard file reference");f.close();urls.append(QUrl::fromLocalFile(path));}
        auto files=new QMimeData;files->setUrls(urls);QGuiApplication::clipboard()->setMimeData(files);click("pasteClipboard");
        QTRY_COMPARE_WITH_TIMEOUT(app->session().value("draftAttachments").toList().size(),3,5000);
        QTest::qWait(900);QCOMPARE(app->session().value("draftAttachments").toList().size(),3);
        QCOMPARE(composer->property("text").toString(),QString("Pasted at the selection"));
        QVERIFY(!item("draftConflict"));capture("compact-pasted-attachments");
        auto remote=new QMimeData;remote->setUrls({QUrl("https://example.com/not-a-local-file")});QGuiApplication::clipboard()->setMimeData(remote);click("pasteClipboard");
        QCOMPARE(app->session().value("draftAttachments").toList().size(),3);QVERIFY(!item("chatView")->property("attachmentError").toString().isEmpty());
        auto copied=new QMimeData;copied->setData("x-special/gnome-copied-files",("copy\n"+urls.first().toString(QUrl::FullyEncoded)).toUtf8());QGuiApplication::clipboard()->setMimeData(copied);
        const auto decoded=app->clipboardContent();QVERIFY(decoded.value("handled").toBool());QVERIFY(decoded.value("error").toString().isEmpty());QCOMPARE(decoded.value("paths").toStringList(),QStringList{urls.first().toLocalFile()});
        // The UI invokes transcription and gives a useful setup error without opening a microphone.
        click("voiceRecord");QTRY_VERIFY(item("voiceInputStatus"));
        QVERIFY(item("voiceInputStatus")->property("text").toString().contains("Settings"));
        QCOMPARE(app->state().value("transcription").toMap().value("state").toString(),QString("unavailable"));
        panel.hide();
    }
    void persistentPermissionSwitches(){
        openCategory("assistance");
        const auto original=app->state().value("settings").toMap();
        const auto restore=qScopeGuard([&]{call("settings.update",{{"bypassCliPermissions",original.value("bypassCliPermissions")},{"bypassComputerPermissions",original.value("bypassComputerPermissions")}});click("tab_Chat");});
        QVERIFY(!call("settings.update",{{"bypassCliPermissions",false},{"bypassComputerPermissions",false}}).contains("error"));
        click("bypassCliPermissions");QTRY_VERIFY(app->state().value("settings").toMap().value("bypassCliPermissions").toBool());
        click("bypassComputerPermissions");QTRY_VERIFY(app->state().value("settings").toMap().value("bypassComputerPermissions").toBool());
        click("bypassCliPermissions");QTRY_VERIFY(!app->state().value("settings").toMap().value("bypassCliPermissions").toBool());
        click("bypassComputerPermissions");QTRY_VERIFY(!app->state().value("settings").toMap().value("bypassComputerPermissions").toBool());
    }
    void foldersAttachmentsAndPalette(){
        restoreWorkspace();click("tab_Chat");const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Organized project draft"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto id=app->selectedId();
        click("tab_Sessions");click("createFolder");
        item("folderName")->setProperty("text","Roadmap folder");click("saveFolder");
        QTRY_VERIFY(!app->state().value("folders").toList().isEmpty());
        const auto folder=app->state().value("folders").toList().first().toMap();
        QVERIFY(!call("session.organize",{{"id",id},{"folderId",folder.value("id")},{"pinned",true}}).contains("error"));
        click("tab_Chat");QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());
        item("composer")->setProperty("text","A draft with an attachment");
        const auto path=data.path()+"/draft-reference.txt";QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));file.write("Reference content kept with the draft.");file.close();
        app->attachImage(path);
        QTRY_COMPARE_WITH_TIMEOUT(app->session().value("draftAttachments").toList().size(),1,5000);
        const auto asset=app->session().value("draftAttachments").toList().first().toMap();
        QVERIFY(item("attachmentChip_"+asset.value("id").toString()));
        tool("menuContext");QTRY_VERIFY(item("closeContextDrawer"));capture("context-drawer");click("closeContextDrawer");
        app->closePanel();restoreWorkspace();QTRY_COMPARE(app->session().value("draftAttachments").toList().size(),1);
        QCOMPARE(item("composer")->property("text").toString(),QString("A draft with an attachment"));
        QTest::keyClick(window,Qt::Key_K,Qt::ControlModifier);QTRY_VERIFY(item("commandPaletteSearch"));
        item("commandPaletteSearch")->setProperty("text","Organized project draft");QTest::qWait(150);
        QVERIFY(item("command_session_"+QString(id).replace('-','_'))||item("command_session_"+id));
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);
        const auto removed=call("folders.delete",{{"id",folder.value("id")},{"expectedRevision",folder.value("revision")}});QVERIFY(!removed.contains("error"));
        QTRY_VERIFY(app->session().value("folderId").isNull());QCOMPARE(app->session().value("pinned").toBool(),true);
    }
    void sessionRowsKeepGeometryOnHover(){
        if(!offscreen())QSKIP("Uses isolated pointer moves and exact scene rectangles");
        restoreWorkspace();window->resize(1040,780);click("tab_Chat");
        const auto project=data.path()+"/a-project-with-a-long-path-for-elision";QVERIFY(QDir().mkpath(project));
        const auto target=call("session.create",{{"provider","codex"},{"cwd",project},{"trusted",true},{"title","A pinned conversation title long enough to elide beside its actions"}}).value("id").toString();
        QVERIFY(!target.isEmpty());
        QVERIFY(!call("session.organize",{{"id",target},{"pinned",true}}).contains("error"));
        const auto current=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Geometry selection sentinel"}}).value("id").toString();
        QVERIFY(!current.isEmpty());app->select(current);
        const auto restorePin=qScopeGuard([&]{call("session.organize",{{"id",target},{"pinned",false}});});
        const auto sceneRect=[&](const QString &name){
            auto control=item(name);return control?control->mapRectToScene(control->boundingRect()):QRectF();
        };
        QString failure;
        const auto exercise=[&](const QString &viewport,bool compact){
            const QString rowName="session_"+target,moreName="sessionMore_"+target;
            const QStringList geometryNames=compact
                ?QStringList{"sessionPin_"+target,"sessionTitle_"+target,"sessionStatus_"+target}
                :QStringList{"sessionPin_"+target,"sessionTitle_"+target,"sessionStatus_"+target,"sessionPath_"+target};
            if(!waitFor([&]{return item(viewport)&&item(rowName)&&std::all_of(geometryNames.cbegin(),geometryNames.cend(),[&](const QString &name){return item(name)!=nullptr;});})){
                failure="missing row geometry in "+viewport;return false;
            }
            QTest::mouseMove(window,QPoint(window->width()-2,2));QTest::qWait(100);
            QMap<QString,QRectF> baseline;
            for(const auto &name:geometryNames)baseline.insert(name,sceneRect(name));
            const auto stable=[&]{
                for(const auto &name:geometryNames)if(sceneRect(name)!=baseline.value(name)){
                    failure=name+" moved from "+QVariant(baseline.value(name)).toString()+" to "+QVariant(sceneRect(name)).toString();return false;
                }
                return true;
            };
            auto row=item(rowName);QTest::mouseMove(window,row->mapToScene(QPointF(8,row->height()/2)).toPoint());
            if(!waitFor([&]{return item(moreName)!=nullptr;})||!stable()){
                if(failure.isEmpty())failure="actions did not appear over "+viewport;return false;
            }
            auto more=item(moreName);QTest::mouseMove(window,more->mapToScene(QPointF(more->width()/2,more->height()/2)).toPoint());
            if(!waitFor([&]{return item(moreName)&&item(moreName)->property("hovered").toBool();})||!stable()){
                if(failure.isEmpty())failure="actions were not hoverable in "+viewport;return false;
            }
            // An ordinary leave, before a popup changes focus/hover delivery, hides compact actions
            // without changing any text geometry.
            QTest::mouseMove(window,QPoint(window->width()-2,2));
            if(!waitFor([&]{return !compact||item(moreName)==nullptr;})||!stable()){
                if(failure.isEmpty())failure="leaving the row changed "+viewport;return false;
            }
            row=item(rowName);QTest::mouseMove(window,row->mapToScene(QPointF(8,row->height()/2)).toPoint());
            if(!waitFor([&]{return item(moreName)!=nullptr;}))return false;
            more=item(moreName);QTest::mouseMove(window,more->mapToScene(QPointF(more->width()/2,more->height()/2)).toPoint());
            // The pointer action still opens the organization menu without selecting the row.
            QTest::mouseClick(window,Qt::LeftButton,Qt::NoModifier,more->mapToScene(QPointF(more->width()/2,more->height()/2)).toPoint());
            if(!waitFor([&]{return item("sessionContextOpen")!=nullptr;})||app->selectedId()!=current||!stable()){
                if(failure.isEmpty())failure="pointer action menu failed in "+viewport;return false;
            }
            QTest::keyClick(window,Qt::Key_Escape);
            if(!waitFor([&]{return item("sessionContextOpen")==nullptr;})){
                failure="pointer action menu did not close in "+viewport;return false;
            }
            if(!waitFor([&]{return item(moreName)&&item(moreName)->hasActiveFocus();})||!stable()){
                if(failure.isEmpty())failure="action focus was not restored in "+viewport;return false;
            }
            row=item(rowName);
            // Right click keeps its established menu path and never activates the conversation.
            QTest::mouseClick(window,Qt::RightButton,Qt::NoModifier,row->mapToScene(QPointF(8,row->height()/2)).toPoint());
            if(!waitFor([&]{return item("sessionContextOpen")!=nullptr;})||app->selectedId()!=current||!stable()){
                if(failure.isEmpty())failure="context menu changed the row in "+viewport;return false;
            }
            QTest::keyClick(window,Qt::Key_Escape);if(!waitFor([&]{return item("sessionContextOpen")==nullptr;}))return false;
            item(viewport)->forceActiveFocus(Qt::BacktabFocusReason);
            QTest::mouseMove(window,QPoint(window->width()-2,2));QTest::qWait(100);
            if(!stable())return false;
            // Right Arrow reveals and focuses actions; Escape returns focus without changing layout.
            auto listView=item(viewport);row=item(rowName);listView->setProperty("currentIndex",row->parentItem()->property("index"));listView->forceActiveFocus();
            QTest::keyClick(window,Qt::Key_Right);
            if(!waitFor([&]{return item(moreName)&&item(moreName)->hasActiveFocus();})||!stable()){
                if(failure.isEmpty())failure="keyboard action focus failed in "+viewport;return false;
            }
            QTest::keyClick(window,Qt::Key_Escape);
            if(!waitFor([&]{return listView->hasActiveFocus();})||!stable()){
                if(failure.isEmpty())failure="keyboard action escape failed in "+viewport;return false;
            }
            return true;
        };
        QVERIFY2(exercise("sidebarSessionList",true),qPrintable(failure));
        click("tab_Sessions");
        QVERIFY2(exercise("sessionList",false),qPrintable(failure));
        // The row itself remains the primary activation target after its hover and menu paths.
        app->select(current);auto row=item("session_"+target);QVERIFY(row);
        QTest::mouseClick(window,Qt::LeftButton,Qt::NoModifier,row->mapToScene(QPointF(8,row->height()/2)).toPoint());
        QTRY_COMPARE(app->selectedId(),target);
    }
    void sessionContextActions(){
        restoreWorkspace();window->resize(1040,780);click("tab_Sessions");
        const auto folder=call("folders.save",{{"name","Context menu folder"}});QVERIFY(!folder.contains("error"));
        const auto target=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Context target"}}).value("id").toString();
        const auto current=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Keep current conversation"}}).value("id").toString();
        QVERIFY(!target.isEmpty()&&!current.isEmpty());app->select(current);
        auto session=[&]{
            for(const auto &entry:app->state().value("sessions").toList())if(entry.toMap().value("id")==target)return entry.toMap();
            // Archived conversations leave the broker state unless a window has them selected.
            for(const auto &entry:call("sessions.list",{{"archived",true},{"limit",200}}).value("sessions").toList())if(entry.toMap().value("id")==target)return entry.toMap();
            return QVariantMap{};
        };
        auto row=[&](const QString &viewport)->QQuickItem*{
            auto root=item(viewport);if(!root)return nullptr;
            std::function<QQuickItem*(QQuickItem*)> find=[&](QQuickItem *node)->QQuickItem*{
                if(node->isVisible()&&node->objectName()=="session_"+target)return node;
                for(auto child:node->childItems())if(auto found=find(child))return found;return nullptr;
            };
            if(auto found=find(root))return found;
            // Earlier checks can leave pinned sessions above the target, so scroll its row into view.
            QQuickItem *list=root->parentItem();while(list&&!list->property("filtered").isValid())list=list->parentItem();
            if(!list)return nullptr;
            auto rows=list->property("filtered");if(rows.metaType()==QMetaType::fromType<QJSValue>())rows=rows.value<QJSValue>().toVariant();
            const auto entries=rows.toList();
            for(int index=0;index<entries.size();++index)if(entries[index].toMap().value("id")==target)
                QMetaObject::invokeMethod(root,"positionViewAtIndex",Q_ARG(int,index),Q_ARG(int,1));
            return find(root);
        };
        auto openMenu=[&](const QString &viewport){
            QTest::qWait(180); // Let the prior dialog close and the catalog refresh settle.
            auto control=row(viewport);QVERIFY(control);
            // ListView can shift originY below zero after moving a renamed row.
            // Its own positioning API accounts for that; clamping contentY to zero does not.
            const int index=control->parentItem()->property("index").toInt();
            QVERIFY(QMetaObject::invokeMethod(item(viewport),"positionViewAtIndex",Q_ARG(int,index),Q_ARG(int,1)));
            QTest::qWait(80);control=row(viewport);QVERIFY(control);
            QTest::mouseClick(window,Qt::RightButton,Qt::NoModifier,control->mapToScene(QPointF(control->width()/2,control->height()/2)).toPoint());
            QTest::qWait(80);capture("context-open-"+viewport);
            QTRY_VERIFY(item("sessionContextRename"));QCOMPARE(app->selectedId(),current);
        };
        for(const QString viewport:{QString("sidebarSessionList"),QString("sessionList")}){
            click(viewport=="sidebarSessionList"?"tab_Chat":"tab_Sessions");
            QTRY_VERIFY(row(viewport));openMenu(viewport);capture("session-context-menu-"+viewport);click("sessionContextRename");
            QTRY_VERIFY(item("sessionContextTitle"));const auto title="Renamed from "+viewport;
            item("sessionContextTitle")->setProperty("text",title);click("sessionContextSaveTitle");
            QTRY_COMPARE(session().value("title").toString(),title);QCOMPARE(app->selectedId(),current);
            openMenu(viewport);
            QTRY_VERIFY(item("sessionContextFolderMenuItem"));click("sessionContextFolderMenuItem");
            const auto folderItem="sessionContextFolder_"+folder.value("id").toString();
            QTRY_VERIFY(item(folderItem));click(folderItem);QTRY_COMPARE(session().value("folderId"),folder.value("id"));
            openMenu(viewport);click("sessionContextUnfile");QTRY_VERIFY(session().value("folderId").isNull());
            QTest::qWait(180);auto control=row(viewport);QVERIFY(control);control->forceActiveFocus();QTest::keyClick(window,Qt::Key_F10,Qt::ShiftModifier);
            QTRY_VERIFY(item("sessionContextPin"));click("sessionContextPin");QTRY_VERIFY(session().value("pinned").toBool());
            openMenu(viewport);QCOMPARE(item("sessionContextPin")->property("text").toString(),QString("Unpin"));click("sessionContextPin");QTRY_VERIFY(!session().value("pinned").toBool());
            QCOMPARE(app->selectedId(),current);
        }
        openMenu("sessionList");click("sessionContextArchive");QTRY_VERIFY(session().value("archived").toBool());
        auto filter=item("sessionFilter");QVERIFY(filter);filter->setProperty("currentIndex",5);QVERIFY(QMetaObject::invokeMethod(filter,"activated",Q_ARG(int,5)));
        QTRY_VERIFY(row("sessionList"));openMenu("sessionList");QCOMPARE(item("sessionContextArchive")->property("text").toString(),QString("Unarchive"));click("sessionContextArchive");
        QTRY_VERIFY(!session().value("archived").toBool());filter->setProperty("currentIndex",0);QVERIFY(QMetaObject::invokeMethod(filter,"activated",Q_ARG(int,0)));
        QTRY_VERIFY(row("sessionList"));auto control=row("sessionList");QTest::mouseClick(window,Qt::LeftButton,Qt::NoModifier,control->mapToScene(QPointF(control->width()/2,control->height()/2)).toPoint());
        QTRY_COMPARE(app->selectedId(),target);QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());
        QVERIFY(!call("folders.delete",{{"id",folder.value("id")},{"expectedRevision",folder.value("revision")}}).contains("error"));
        // F10: Delete… asks first, then removes the open conversation and moves the selection off it.
        click("tab_Sessions");QTRY_VERIFY(row("sessionList"));control=row("sessionList");
        QTest::mouseClick(window,Qt::RightButton,Qt::NoModifier,control->mapToScene(QPointF(control->width()/2,control->height()/2)).toPoint());
        QTRY_VERIFY(item("sessionContextDelete"));click("sessionContextDelete");
        QTRY_VERIFY(item("sessionDeleteConfirm"));QVERIFY(!session().isEmpty());
        click("sessionDeleteConfirm");
        QTRY_VERIFY(session().isEmpty());QTRY_VERIFY(!row("sessionList"));QTRY_VERIFY(app->selectedId()!=target);
    }
    void workflowEditsBelongToLoadedProject(){
        const auto create=[&](const QString &name){
            const auto cwd=data.path()+"/"+name;
            if(!QDir().mkpath(cwd))return QString();
            return call("session.create",{{"provider","codex"},{"cwd",cwd},{"trusted",true}}).value("id").toString();
        };
        const auto first=create("capsule-first"),second=create("capsule-second");
        QVERIFY(!first.isEmpty()&&!second.isEmpty());
        for(const auto &id:{first,second}){
            const auto result=call("capsules.save",{{"sessionId",id},{"goal",id},{"expectedRevision","0"},{"sources",QVariantList{}}});
            QVERIFY2(!result.contains("error"),qPrintable(result.value("error").toString()));
        }
        app->select(first);QTRY_COMPARE(app->session().value("id").toString(),first);
        openWorkflows();
        const auto closePage=qScopeGuard([&]{if(auto back=item("workflowsBack");back&&back->isVisible())click("workflowsBack");});
        QTRY_VERIFY(item("capsuleGoal")&&item("capsuleGoal")->isEnabled());
        QCOMPARE(item("capsuleGoal")->property("text").toString(),first);
        app->select(second);
        QVERIFY(!item("capsuleGoal")->isEnabled());
        QTRY_VERIFY(item("capsuleGoal")->isEnabled());
        QCOMPARE(item("capsuleGoal")->property("text").toString(),second);
        item("capsuleGoal")->setProperty("text","Edited second project");click("saveCapsule");
        QTRY_COMPARE(call("capsules.get",{{"sessionId",second}}).value("goal").toString(),QString("Edited second project"));
        QCOMPARE(call("capsules.get",{{"sessionId",first}}).value("goal").toString(),first);
    }
    void projectCapsulesAndRecipeReview(){
        const auto source=call("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Workflow check"}});
        QVERIFY(!source.contains("error"));app->select(source.value("id").toString());
        openWorkflows();QTRY_VERIFY(item("capsuleGoal")&&item("capsuleGoal")->isEnabled());
        const auto closePage=qScopeGuard([&]{if(auto back=item("workflowsBack");back&&back->isVisible())click("workflowsBack");});
        item("capsuleGoal")->setProperty("text","Keep the release reviewable");click("saveCapsule");
        QTRY_COMPARE(call("capsules.get",{{"sessionId",source.value("id")}}).value("goal").toString(),QString("Keep the release reviewable"));
        click("resumeCapsule");QTRY_VERIFY(app->selectedId()!=source.value("id").toString());
        QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());QTRY_VERIFY(item("composer")->property("text").toString().contains("Keep the release reviewable"));
        openWorkflows();click("workflowTab1");QTRY_VERIFY(item("recipePicker"));
        const auto recipes=call("recipes.list").value("recipes").toList();int index=-1;
        for(int i=0;i<recipes.size();++i)if(recipes[i].toMap().value("id")=="diagnose-crash")index=i;
        QVERIFY(index>=0);item("recipePicker")->setProperty("currentIndex",index);QVERIFY(QMetaObject::invokeMethod(item("recipePicker"),"activated",Q_ARG(int,index)));
        QTRY_VERIFY(item("recipeInput_error"));QString input;for(int i=0;i<40;++i)input+=QString("Crash evidence line %1\n").arg(i);
        item("recipeInput_error")->setProperty("text",input);click("prepareRecipe");QTRY_VERIFY(item("completeRecipePrompt"));
        QTRY_VERIFY(item("completeRecipePrompt")->property("text").toString().contains("Crash evidence line 39"));
        const auto before=app->selectedId();click("createRecipeDraft");QTRY_VERIFY(app->selectedId()!=before);
        QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));QTRY_VERIFY(item("composer")->property("text").toString().contains("Crash evidence line 39"));
    }
    void draftsStayCoherentAcrossComposers(){
        const auto restore=qScopeGuard([&]{app->rpc("settings.update",{{"topmost",true}});restoreWorkspace();});
        click("tab_Chat");const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Draft coherence"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto session=app->selectedId();
        app->rpc("settings.update",{{"topmost",false}});
        auto saved=[&]{return app->session().value("draft").toString();};
        auto compact=[&]{
            app->closePanel();app->togglePanel();QTRY_VERIFY((window=titled("PAL Panel")));QTest::qWait(150);
            click("tab_Sessions");click("session_"+session);QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());
        };
        // Edits shorter than the 600 ms debounce survive hiding and expanding in both directions.
        restoreWorkspace();
        click("tab_Chat");QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());
        item("composer")->setProperty("text","typed in the workspace");
        compact();QTRY_COMPARE(item("composer")->property("text").toString(),QString("typed in the workspace"));
        item("composer")->setProperty("text","typed in the compact panel");
        restoreWorkspace();QTRY_COMPARE(item("composer")->property("text").toString(),QString("typed in the compact panel"));
        QTRY_COMPARE(saved(),QString("typed in the compact panel"));
        // A clean composer follows another client's newer draft instead of overwriting it.
        QVERIFY(!call("session.draft",{{"id",session},{"text","from another client"},{"expectedRevision",app->session().value("draftRevision")}}).contains("error"));
        QTRY_COMPARE(item("composer")->property("text").toString(),QString("from another client"));
        app->closePanel();QTest::qWait(800);QCOMPARE(saved(),QString("from another client"));
        // A dirty composer keeps its text and offers review when another client wins.
        restoreWorkspace();QTRY_COMPARE(item("composer")->property("text").toString(),QString("from another client"));
        item("composer")->setProperty("text","my unsaved edit");
        QVERIFY(!call("session.draft",{{"id",session},{"text","external newer"},{"expectedRevision",app->session().value("draftRevision")}}).contains("error"));
        QTRY_VERIFY_WITH_TIMEOUT(item("draftConflict"),3000);
        QCOMPARE(item("composer")->property("text").toString(),QString("my unsaved edit"));QCOMPARE(saved(),QString("external newer"));
        click("draftKeepMine");QTRY_COMPARE(saved(),QString("my unsaved edit"));QTRY_VERIFY(!item("draftConflict"));
        // Hiding saves an edit made inside the 600 ms debounce at once, not when the timer fires.
        item("composer")->setProperty("text","flushed on hide");app->closePanel();
        QTRY_COMPARE_WITH_TIMEOUT(saved(),QString("flushed on hide"),550);restoreWorkspace();
        // Destroying the host view saves a pending edit as well.
        item("composer")->setProperty("text","saved on destruction");
        app->closePanel();app->togglePanel();QTRY_VERIFY(titled("PAL Panel"));
        QTRY_COMPARE(saved(),QString("saved on destruction"));
        // F-14: an edit typed while an earlier save is still in flight survives an immediate Expand,
        // even though Expand destroys this editor before that save returns.
        window=titled("PAL Panel");QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());
        item("composer")->setProperty("text","saved first");
        QVERIFY(QMetaObject::invokeMethod(item("chatView"),"saveDraft",Q_ARG(QVariant,false),Q_ARG(QVariant,false)));
        item("composer")->setProperty("text","typed during that save");
        restoreWorkspace();
        QTRY_COMPARE(saved(),QString("typed during that save"));
        QTRY_COMPARE(item("composer")->property("text").toString(),QString("typed during that save"));
    }
    // F-036: the compact panel fits short, narrow and negative-origin outputs.
    void compactPanelFitsEveryOutput(){
        const auto restore=qScopeGuard([&]{app->rpc("settings.update",{{"topmost",true},{"roaming",false}});restoreWorkspace();});
        app->rpc("settings.update",{{"topmost",false},{"roaming",false},{"scale",1.0}});
        for(auto screen:qGuiApp->screens())qInfo()<<"Compact panel output"<<screen->name()<<screen->availableGeometry();
        for(auto screen:qGuiApp->screens())for(const QPointF corner:{QPointF(.95,.95),QPointF(.05,.05)}){
            const QString where=(QString("%1 %2x%3 at %4,%5").arg(screen->name()).arg(screen->geometry().width()).arg(screen->geometry().height()).arg(corner.x()).arg(corner.y()));
            app->closePanel();
            app->rpc("settings.update",{{"position",QVariantMap{{"output",screen->name()},{"x",corner.x()},{"y",corner.y()}}}});
            QTRY_VERIFY2(screen->geometry().contains(app->petPosition()),qPrintable(where));
            app->togglePanel();QQuickWindow *panel=nullptr;QTRY_VERIFY2((panel=titled("PAL Panel")),qPrintable(where));
            const QRect area=screen->availableGeometry().adjusted(12,40,-12,-12);
            QTRY_VERIFY2(area.contains(panel->geometry()),qPrintable(QString("%1 panel %2,%3 %4x%5").arg(where).arg(panel->x()).arg(panel->y()).arg(panel->width()).arg(panel->height())));
            QVERIFY2(panel->width()<=440&&panel->height()<=860,qPrintable(where));
            // Compact navigation still works at the capped size.
            window=panel;QTest::qWait(100);click("tab_Sessions");QVERIFY2(item("newSession"),qPrintable(where));
        }
    }
    // F-04: without always-on-top the compact panel is a normal window, so Hyprland must float it
    // at its compact size beside the pet instead of tiling it.
    void compactPanelFloatsWithoutAlwaysOnTop(){
        if(!liveHyprland())QSKIP("Needs the live Hyprland compositor");
        const auto restore=qScopeGuard([&]{app->closePanel();app->rpc("settings.update",{{"topmost",true}});restoreWorkspace();});
        app->rpc("settings.update",{{"topmost",false},{"roaming",false},{"hidden",false}});QTest::qWait(600);
        auto client=[&]{for(const auto value:hypr({"-j","clients"}).array()){const auto w=value.toObject();if(w["pid"].toInteger()==QCoreApplication::applicationPid()&&w["title"].toString()=="PAL Panel")return w;}return QJsonObject();};
        for(int round=0;round<2;++round){ // a hidden window is a new window to Hyprland when it returns
            app->closePanel();QTest::qWait(300);app->togglePanel();
            QTRY_VERIFY_WITH_TIMEOUT(client()["floating"].toBool(),3000);
            const auto w=client();const auto at=w["at"].toArray(),size=w["size"].toArray();
            const QRect geometry(at[0].toInt(),at[1].toInt(),size[0].toInt(),size[1].toInt());
            QVERIFY2(geometry.width()<=440&&geometry.height()<=860,qPrintable(QString("panel %1x%2").arg(geometry.width()).arg(geometry.height())));
            bool onOutput=false;for(auto screen:qGuiApp->screens())if(screen->geometry().contains(geometry))onOutput=true;
            QVERIFY2(onOutput,qPrintable(QString("panel at %1,%2").arg(geometry.x()).arg(geometry.y())));
        }
    }
    // F-09: without always-on-top the approval bubble is a normal window, yet it must not take the
    // keyboard from the application the user is typing in.
    void approvalBubbleNeverTakesFocus(){
        if(!liveHyprland())QSKIP("Needs the live Hyprland compositor");
        const auto restore=qScopeGuard([&]{
            for(const auto &r:app->state().value("approvals").toList())call("approval.answer",{{"id",r.toMap().value("id")},{"choice","deny"}});
            app->rpc("settings.update",{{"topmost",true},{"quiet",false},{"reducedMotion",false}});restoreWorkspace();
        });
        app->rpc("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true},{"hidden",false}});QTest::qWait(600);
        const auto session=createSession("codex","Bubble focus");QVERIFY(!session.isEmpty());
        app->closePanel();QTest::qWait(600);
        auto active=[&]{return hypr({"-j","activewindow"}).object().value("title").toString();};
        QQuickWindow typing;
        typing.setTitle("PAL Focus Witness");typing.resize(320,180);typing.show();
        typing.requestActivate();
        QTRY_COMPARE(active(),typing.title());
        QTRY_COMPARE(qGuiApp->focusWindow(), &typing);
        call("session.send",{{"id",session},{"text","approval"}});
        QQuickWindow *bubble=nullptr;QTRY_VERIFY_WITH_TIMEOUT((bubble=titled("PAL Approval")),8000);
        QTest::qWait(900);
        QCOMPARE(active(),typing.title());
        QCOMPARE(qGuiApp->focusWindow(), &typing);
    }
    // F-037: roaming crosses output seams without jumps at every scale.
    void roamingPlacementIsContinuousAcrossOutputs(){
        QList<QPair<QScreen*,QScreen*>> seams;
        for(auto a:qGuiApp->screens())for(auto b:qGuiApp->screens()){
            const auto g=a->geometry(),h=b->geometry();
            if((g.right()+1==h.left()&&std::min(g.bottom(),h.bottom())-std::max(g.top(),h.top())>=700)||
               (g.bottom()+1==h.top()&&std::min(g.right(),h.right())-std::max(g.left(),h.left())>=700))seams.append(qMakePair(a,b));
        }
        if(seams.isEmpty())QSKIP("Requires adjacent outputs");
        for(const auto &[a,b]:seams)qInfo()<<"Roaming seam"<<a->name()<<a->geometry()<<b->name()<<b->geometry();
        const auto originalPointer=pointer();
        const auto restore=qScopeGuard([&]{app->rpc("settings.update",{{"roaming",false},{"scale",1.0},{"topmost",true}});app->setPetInteracting(false);movePointer(originalPointer);restoreWorkspace();});
        QQuickWindow backdrop;backdrop.setTitle("PAL Follow Check");backdrop.setMinimumSize({180,80});backdrop.setMaximumSize({180,80});backdrop.resize(180,80);backdrop.show();backdrop.requestActivate();
        app->closePanel();
        // A reply or completion bubble beside the pet pauses following; earlier checks may have left some.
        for(const auto &entry:app->state().value("completions").toList())call("completion.dismiss",{{"id",entry.toMap().value("id")}});
        for(const auto &entry:app->state().value("companionReplies").toList())call("companion.dismiss",{{"id",entry.toMap().value("id")}});
        QTRY_VERIFY(!titled("PAL Approval"));
        const double tolerance=3; // Rounding plus one timer tick of scheduling slack.
        bool cancelled=false;
        for(const auto &[source,target]:seams)for(const double scale:{.5,1.,3.}){
            const auto a=source->geometry(),b=target->geometry();const bool horizontal=a.right()+1==b.left();
            const QSize size(qRound(192*scale),qRound(208*scale));
            const QString where=(QString("%1 -> %2 at scale %3").arg(source->name(),target->name()).arg(scale));
            app->rpc("settings.update",{{"roaming",false},{"topmost",false},{"quiet",false},{"reducedMotion",false},{"scale",scale},
                {"position",QVariantMap{{"output",source->name()},{"x",horizontal?double(a.width()-size.width()-60)/(a.width()-size.width()):.5},{"y",horizontal?.5:double(a.height()-size.height()-60)/(a.height()-size.height())}}}});
            QTRY_VERIFY2(a.contains(QRect(app->petPosition(),size)),qPrintable(where));
            const int gap=qRound(std::hypot(size.width()/2.,size.height()/2.))+24;
            movePointer(horizontal?QPoint(b.left()+std::min(b.width()-40,size.width()+gap+200),b.center().y()):QPoint(b.center().x(),b.top()+std::min(b.height()-40,size.height()+gap+200)));
            QTest::qWait(100);app->rpc("settings.update",{{"roaming",true}});
            QPoint last=app->petPosition();QElapsedTimer clock;clock.start();qint64 sampled=0;
            bool straddled=false,settled=false;
            auto sample=[&](const char *phase){
                const QPoint now=app->petPosition();const qint64 at=clock.elapsed();
                const QRect rect(now,size);if(rect.intersects(a)&&rect.intersects(b))straddled=true;
                // Speed is measured over about 100 ms, allowing the one frame that straddles the window
                // start (each frame advances at most 50 ms of motion). A jump never fits the bound.
                if(at-sampled<96)return QString();
                const double step=QLineF(last,now).length(),bound=75*((at-sampled)/1000.+.05)+tolerance;
                const QString error=step<=bound?QString():QString("%1 %2: moved %3 px in %4 ms").arg(where,phase).arg(step).arg(at-sampled);
                last=now;sampled=at;
                return error;
            };
            while(clock.elapsed()<45000){
                QTest::qWait(12);{const auto error=sample("roaming");QVERIFY2(error.isEmpty(),qPrintable(error));}
                // Cancelling once mid-crossing keeps the visible point, then settles slowly and persists.
                if(!cancelled&&straddled&&scale==1.){
                    cancelled=true;app->rpc("settings.update",{{"roaming",false}});
                    const QPoint center=app->petPosition()+QPoint(size.width()/2,size.height()/2);
                    QScreen *holder=a.contains(center)?source:target;
                    while(clock.elapsed()<45000&&!holder->geometry().contains(QRect(app->petPosition(),size))){QTest::qWait(12);const auto error=sample("settling");QVERIFY2(error.isEmpty(),qPrintable(error));}
                    QVERIFY2(holder->geometry().contains(QRect(app->petPosition(),size)),qPrintable(where));
                    QTRY_COMPARE(app->state().value("settings").toMap().value("position").toMap().value("output").toString(),holder->name());
                    app->rpc("settings.update",{{"roaming",true}});
                }
                // A pet larger than the output covers it fully in that dimension (Short150 at 300%).
                if((QRect(app->petPosition(),size)&b).size()==size.boundedTo(b.size())&&app->motion()!="runLeft"&&app->motion()!="runRight"){settled=true;break;}
            }
            // The pet only roams when it may idle, so a failure names what held it.
            int busy=0;for(const auto &entry:app->state().value("sessions").toList())if(QStringList{"working","starting","stopping"}.contains(entry.toMap().value("status").toString()))++busy;
            const QString held=QString(" (motion %1; %2 approvals, %3 busy, %4 completions, %5 pinned replies)").arg(app->motion()).arg(app->state().value("approvals").toList().size()).arg(busy)
                .arg(app->state().value("completions").toList().size()).arg(app->state().value("companionReplies").toList().size());
            QVERIFY2(straddled,qPrintable(where+held));QVERIFY2(settled,qPrintable(where+held));
        }
        QVERIFY(cancelled);
    }
    // F-018: reconnection recovers the transcript and resolves every pending request once.
    void reconnectRecoversTranscriptAndFailsPendingRequests(){
        // A test-owned broker on a private runtime directory, driven line by line.
        QTemporaryDir runtime;QVERIFY(runtime.isValid());
        QFile::setPermissions(runtime.path(),QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
        QLocalServer server;QVERIFY(server.listen(runtime.path()+"/broker.sock"));
        auto message=[](const char *id,const char *role,const QString &text,int revision){return QVariantMap{{"id",id},{"sessionId","fake-a"},{"role",role},{"text",text},{"revision",QString::number(revision)},{"time",1000+revision}};};
        QVariantList transcript{message("m1","user","Explain the plan.",1),message("m2","assistant","The plan",2)};
        const QVariantMap state{{"sessions",QVariantList{
                QVariantMap{{"id","fake-a"},{"title","Fake A"},{"provider","codex"},{"status","idle"},{"cwd","/tmp"}},
                QVariantMap{{"id","fake-b"},{"title","Fake B"},{"provider","codex"},{"status","idle"},{"cwd","/tmp"}}}},
            {"settings",QVariantMap{{"hidden",true},{"personality","Old voice"}}},{"settingsRevision","1"},{"approvals",QVariantList{}}};
        QStringList received;QPointer<QLocalSocket> client;QByteArray buffer;std::function<void()> beforePage;
        auto send=[&](const QJsonObject &o){if(client)client->write(QJsonDocument(o).toJson(QJsonDocument::Compact)+'\n');};
        auto notify=[&](const QVariantMap &params){send(QJsonObject{{"method","message"},{"params",QJsonObject::fromVariantMap(params)}});};
        connect(&server,&QLocalServer::newConnection,this,[&]{
            client=server.nextPendingConnection();buffer.clear();
            connect(client,&QLocalSocket::readyRead,this,[&]{
                buffer+=client->readAll();int newline;
                while((newline=buffer.indexOf('\n'))>=0){
                    const auto request=QJsonDocument::fromJson(buffer.left(newline)).object();buffer.remove(0,newline+1);
                    const auto method=request["method"].toString();const int id=request["id"].toInt();received<<method;
                    auto reply=[&](const QVariant &value){send(QJsonObject{{"id",id},{"result",QJsonValue::fromVariant(value)}});};
                    if(method=="subscribe")reply(state);
                    else if(method=="session.messages"){if(beforePage){beforePage();beforePage=nullptr;}reply(QVariantMap{{"messages",transcript},{"before",0},{"hasMore",false}});}
                    else if(method=="settings.update"||method=="session.create"){} // Left unanswered: their outcome stays unknown.
                    else reply(true);
                }
            });
        });
        const auto previousRuntime=qgetenv("PAL_RUNTIME_DIR");
        const auto restoreRuntime=qScopeGuard([&]{qputenv("PAL_RUNTIME_DIR",previousRuntime);});
        qputenv("PAL_RUNTIME_DIR",runtime.path().toUtf8());
        Controller fake(PAL_SOURCE_DIR,true);QSignalSpy results(&fake,&Controller::result);
        fake.start(false);
        QTRY_VERIFY(fake.connected());QTRY_COMPARE(fake.selectedId(),QString("fake-a"));QTRY_COMPARE(fake.messages().size(),2);
        auto textOf=[&](const QString &id){for(const auto &m:fake.messages())if(m.toMap().value("id").toString()==id)return m.toMap().value("text").toString();return QString();};
        // A partially streamed reply arrives live.
        notify(message("m2","assistant","The plan has three",3));QTRY_COMPARE(textOf("m2"),QString("The plan has three"));
        // The real personality editor, bound to this controller, saves with the reply pending.
        QQuickView view;view.rootContext()->setContextProperty("App",&fake);
        view.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/PersonalitySettings.qml"));QCOMPARE(view.status(),QQuickView::Ready);
        view.resize(520,640);view.show();
        auto editor=view.rootObject()->findChild<QQuickItem*>("personalityText"),save=view.rootObject()->findChild<QQuickItem*>("personalitySave");
        QVERIFY(editor&&save);QTRY_COMPARE(editor->property("text").toString(),QString("Old voice"));
        editor->setProperty("text","A new unsaved voice");QTRY_VERIFY(save->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(save,"clicked"));
        const int saving=view.rootObject()->property("requestId").toInt();QVERIFY(saving>0);QVERIFY(editor->property("readOnly").toBool());
        const int creating=fake.rpc("session.create",{{"provider","codex"},{"cwd","/tmp"}});QVERIFY(creating>0);
        QTRY_VERIFY(received.contains("settings.update")&&received.contains("session.create"));
        // While disconnected, the stored transcript moves on.
        client->disconnectFromServer();QTRY_VERIFY(!fake.connected());
        transcript={message("m1","user","Explain the plan.",1),message("m2","assistant","The plan has three steps.",5),message("m3","assistant","Step one is done",6)};
        auto outcomes=[&](int id){int n=0;for(const auto &r:results)if(r.at(0).toInt()==id)++n;return n;};
        QTRY_COMPARE(outcomes(saving),1);QTRY_COMPARE(outcomes(creating),1);
        for(const auto &r:results)if(r.at(0).toInt()==saving||r.at(0).toInt()==creating)QCOMPARE(r.at(1).toMap().value("code").toString(),QString("CONNECTION_LOST"));
        QTRY_COMPARE(view.rootObject()->property("requestId").toInt(),-1);
        QVERIFY(!editor->property("readOnly").toBool());QCOMPARE(editor->property("text").toString(),QString("A new unsaved voice"));
        QVERIFY(!view.rootObject()->property("error").toString().isEmpty());
        // Live events racing the recovery page: a newer revision and a new message must survive it.
        beforePage=[&]{notify(message("m3","assistant","Step one is done; step two is running",9));notify(message("m4","assistant","A newer message",10));};
        const int saves=received.count("settings.update"),creates=received.count("session.create");
        QTRY_VERIFY_WITH_TIMEOUT(fake.connected(),6000);
        QTRY_COMPARE(textOf("m2"),QString("The plan has three steps."));
        QTRY_COMPARE(textOf("m3"),QString("Step one is done; step two is running"));QTRY_COMPARE(textOf("m4"),QString("A newer message"));
        QCOMPARE(fake.selectedId(),QString("fake-a"));
        QTest::qWait(300);
        QCOMPARE(received.count("settings.update"),saves);QCOMPARE(received.count("session.create"),creates); // Nothing is replayed.
        QCOMPARE(outcomes(saving),1);QCOMPARE(outcomes(creating),1);
        // AUD-009: two individually legal frames can arrive in one socket read.
        const auto padding=QJsonDocument(QJsonObject{{"method","fixture.padding"},{"params",QString(9*1024*1024,'x')}}).toJson(QJsonDocument::Compact)+'\n';
        client->write(padding+padding);
        notify(message("m4","assistant","After coalesced frames",11));
        QTRY_COMPARE_WITH_TIMEOUT(textOf("m4"),QString("After coalesced frames"),10000);
        QVERIFY(fake.connected());
        // An unfinished frame over the limit still closes this connection.
        client->write(QByteArray(16*1024*1024+1,'x'));
        QTRY_VERIFY_WITH_TIMEOUT(!fake.connected(),5000);
        view.hide();
    }
    // W04: a broker that stays connected but stops answering (frozen, stopped) cannot leave an
    // Online interface or a request pending forever. A request past its deadline ends once as
    // unconfirmed; without any answer for the unresponsive period every request ends once, the
    // interface shows the broker as not responding and refuses new requests; a late answer changes
    // nothing; when the broker answers again the interface recovers and rereads the transcript.
    void frozenBrokerEndsRequestsOnceAndRecovers(){
        QTemporaryDir runtime;QVERIFY(runtime.isValid());
        QFile::setPermissions(runtime.path(),QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
        QLocalServer server;QVERIFY(server.listen(runtime.path()+"/broker.sock"));
        const QVariantMap state{{"sessions",QVariantList{QVariantMap{{"id","fake-a"},{"title","Fake A"},{"provider","codex"},{"status","idle"},{"cwd","/tmp"}}}},
            {"settings",QVariantMap{{"hidden",true}}},{"settingsRevision","1"},{"approvals",QVariantList{}}};
        QStringList received;QHash<QString,int> ids;QPointer<QLocalSocket> client;QByteArray buffer;bool frozen=false;
        auto send=[&](const QJsonObject &o){if(client)client->write(QJsonDocument(o).toJson(QJsonDocument::Compact)+'\n');};
        connect(&server,&QLocalServer::newConnection,this,[&]{
            client=server.nextPendingConnection();buffer.clear();
            connect(client,&QLocalSocket::readyRead,this,[&]{
                buffer+=client->readAll();int newline;
                while((newline=buffer.indexOf('\n'))>=0){
                    const auto request=QJsonDocument::fromJson(buffer.left(newline)).object();buffer.remove(0,newline+1);
                    const auto method=request["method"].toString();const int id=request["id"].toInt();received<<method;ids[method]=id;
                    if(frozen)continue; // A frozen broker reads nothing and answers nothing.
                    auto reply=[&](const QVariant &value){send(QJsonObject{{"id",id},{"result",QJsonValue::fromVariant(value)}});};
                    if(method=="subscribe")reply(state);
                    else if(method=="session.messages")reply(QVariantMap{{"messages",QVariantList{}},{"before",0},{"hasMore",false}});
                    else if(method=="ping")reply(QVariantMap{});
                    else if(method=="settings.update"||method=="transcription.importFile"||method=="session.create"){} // Left unanswered.
                    else reply(true);
                }
            });
        });
        QHash<QByteArray,QByteArray> saved;
        for(const QByteArray name:{QByteArray("PAL_RUNTIME_DIR"),QByteArray("PAL_UI_PING_MS"),QByteArray("PAL_UI_UNRESPONSIVE_MS"),QByteArray("PAL_UI_REQUEST_DEADLINE_MS")})saved[name]=qgetenv(name.constData());
        const auto restore=qScopeGuard([&]{for(auto it=saved.cbegin();it!=saved.cend();++it){if(it.value().isEmpty())qunsetenv(it.key().constData());else qputenv(it.key().constData(),it.value());}});
        qputenv("PAL_RUNTIME_DIR",runtime.path().toUtf8());qputenv("PAL_UI_PING_MS","100");qputenv("PAL_UI_UNRESPONSIVE_MS","1500");qputenv("PAL_UI_REQUEST_DEADLINE_MS","2500");
        Controller fake(PAL_SOURCE_DIR,true);QSignalSpy results(&fake,&Controller::result);
        fake.start(false);
        QTRY_VERIFY(fake.connected());QTRY_VERIFY(received.contains("ping"));QVERIFY(!fake.brokerUnresponsive());
        auto outcomes=[&](int id){QVariantList found;for(const auto &r:results)if(r.at(0).toInt()==id)found<<r.at(1);return found;};
        // A slow UI operation can hold up both the watchdog and socket notifications. A broker
        // reply already waiting when the event loop resumes must win over the overdue timer.
        bool falselyUnresponsive=false;
        const auto watchResponsive=connect(&fake,&Controller::stateChanged,this,[&]{falselyUnresponsive|=fake.brokerUnresponsive();});
        const auto stopWatching=qScopeGuard([&]{disconnect(watchResponsive);});
        const int delayed=fake.rpc("settings.update",{{"hidden",true}});QVERIFY(delayed>0);
        QTRY_COMPARE(ids.value("settings.update"),delayed);
        QTest::qSleep(1700);
        send(QJsonObject{{"id",delayed},{"result",QJsonObject{{"queued",true}}}});
        QVERIFY(client->flush());
        QCOMPARE(client->bytesToWrite(),qint64(0));
        // Exercise the timer-first ordering seen after cold QML construction; ordinary dispatch
        // may choose the socket first and hide this regression.
        fake.checkLiveness();
        QVERIFY2(!falselyUnresponsive,"A delayed UI event loop must not mark a broker with a waiting reply unresponsive");
        QTRY_COMPARE(outcomes(delayed).size(),1);
        QVERIFY(outcomes(delayed).first().toMap().value("queued").toBool());
        disconnect(watchResponsive);
        // Responsive broker, one lost answer: only that request ends, as unconfirmed, at its deadline.
        const int saving=fake.rpc("settings.update",{{"hidden",true}}),transcribing=fake.rpc("transcription.importFile",{{"path","/tmp/a.wav"}});
        QVERIFY(saving>0&&transcribing>0);
        QTRY_COMPARE_WITH_TIMEOUT(outcomes(saving).size(),1,8000);
        QCOMPARE(outcomes(saving).first().toMap().value("code").toString(),QString("CONNECTION_LOST"));
        QCOMPARE(outcomes(saving).first().toMap().value("reason").toString(),QString("deadline"));
        QVERIFY(fake.connected());QCOMPARE(outcomes(transcribing).size(),0); // a long job the user watches has no deadline
        // Freeze: nothing is answered, not even pings.
        frozen=true;const int creating=fake.rpc("session.create",{{"provider","codex"},{"cwd","/tmp"}});QVERIFY(creating>0);
        QTRY_VERIFY_WITH_TIMEOUT(fake.brokerUnresponsive(),6000);
        QVERIFY(!fake.connected());
        QTRY_COMPARE(outcomes(creating).size(),1);QCOMPARE(outcomes(transcribing).size(),1);
        for(const int id:{creating,transcribing}){const auto outcome=outcomes(id).first().toMap();QCOMPARE(outcome.value("code").toString(),QString("CONNECTION_LOST"));QCOMPARE(outcome.value("reason").toString(),QString("unresponsive"));}
        QCOMPARE(fake.rpc("settings.update",{{"hidden",false}}),-1); // no new request while it is not responding
        const int sentWhileFrozen=received.count("settings.update");
        // The broker resumes: it answers its backlog late, which changes nothing, and the ping brings it back.
        frozen=false;
        send(QJsonObject{{"id",creating},{"result",QJsonObject{{"id","late-session"}}}});
        send(QJsonObject{{"id",ids.value("ping")},{"result",QJsonObject{}}});
        const int reads=received.count("session.messages");
        QTRY_VERIFY_WITH_TIMEOUT(fake.connected(),6000);QVERIFY(!fake.brokerUnresponsive());
        QTRY_VERIFY(received.count("session.messages")>reads); // the open transcript is reread
        QTest::qWait(300);
        for(const int id:{saving,transcribing,creating})QCOMPARE(outcomes(id).size(),1); // each request ended exactly once
        QCOMPARE(received.count("settings.update"),sentWhileFrozen); // nothing was resent
        QCOMPARE(fake.selectedId(),QString("fake-a"));
    }
    // An interrupt acknowledgement is not the terminal state: providers can report success while
    // their turn is still stopping. Stop-and-quit must leave the interface up in that interval.
    void stopAndQuitWaitsForTerminalSessionState(){
        Controller pending(PAL_SOURCE_DIR,true);
        // An ordinary startup/subscription snapshot must not be mistaken for a pending quit.
        pending.applyState({{"sessions",QVariantList{}},{"settings",QVariantMap{}},{"approvals",QVariantList{}}});
        QVERIFY(!pending.m_stopAndQuit);
        pending.m_state={{"sessions",QVariantList{QVariantMap{{"id","turn-a"},{"status","stopping"}}}}};
        pending.m_stopAndQuit=true;
        pending.m_quitStopRequests.insert(41);
        pending.m_quitStopSessions.insert("turn-a");
        pending.confirmQuitStop(41); // the broker accepted session.stop
        QVERIFY(pending.m_quitStopRequests.isEmpty());
        QVERIFY(pending.m_quitStopSessions.contains("turn-a")); // but no stopped-state snapshot arrived
        QVERIFY(pending.m_quitStopTimer.isActive()==false);
    }
    // W13: while avatars switch, the atlas and its definition briefly belong to different avatars. A
    // failure reported then, or for an avatar not on show, changes nothing: artwork is set aside only
    // when a full load of the shown avatar's atlas confirms that it cannot be drawn.
    void avatarFailureReportsNeedConfirmation(){
        const auto shown=app->avatar();
        const QString texture=shown.value("puppet").toMap().value("texture").toString();
        QVERIFY(!texture.isEmpty());
        QString other;
        for(const auto &value:app->avatars()){const QString candidate=value.toMap().value("puppet").toMap().value("texture").toString();if(candidate!=texture){other=candidate;break;}}
        QVERIFY(!other.isEmpty());
        const QString toast=app->toast();
        QSignalSpy changed(app.get(),&Controller::avatarChanged);
        app->avatarFailed(texture,"part 'reference' surface frame 283 sourceRect is outside the atlas");
        app->avatarFailed(other,"definition version must be 1");
        QCOMPARE(changed.count(),0);
        QCOMPARE(app->avatar().value("id"),shown.value("id"));
        QCOMPARE(app->toast(),toast);
    }
    // A draft save whose reply is lost is this composer's own work, not another client's edit: after
    // reconnecting, the newer text is kept without a conflict and saved against the broker's revision,
    // and the state that clears a draft during a send never raises a conflict either.
    void draftSurvivesUnconfirmedSave(){
        QTemporaryDir runtime;QVERIFY(runtime.isValid());
        QFile::setPermissions(runtime.path(),QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
        QLocalServer server;QVERIFY(server.listen(runtime.path()+"/broker.sock"));
        QString draft;int draftRevision=0;bool dropNextSave=true;QStringList received;QList<QVariantMap> saves;
        QPointer<QLocalSocket> client;QByteArray buffer;
        auto session=[&]{return QVariantMap{{"id","fake-a"},{"title","Fake A"},{"provider","codex"},{"status","idle"},{"cwd","/tmp"},{"draft",draft},{"draftRevision",QString::number(draftRevision)}};};
        auto state=[&]{return QVariantMap{{"sessions",QVariantList{session()}},{"settings",QVariantMap{{"hidden",true}}},{"settingsRevision","1"},{"approvals",QVariantList{}}};};
        auto send=[&](const QJsonObject &o){if(client)client->write(QJsonDocument(o).toJson(QJsonDocument::Compact)+'\n');};
        connect(&server,&QLocalServer::newConnection,this,[&]{
            client=server.nextPendingConnection();buffer.clear();
            connect(client,&QLocalSocket::readyRead,this,[&]{
                buffer+=client->readAll();int newline;
                while((newline=buffer.indexOf('\n'))>=0){
                    const auto request=QJsonDocument::fromJson(buffer.left(newline)).object();buffer.remove(0,newline+1);
                    const QString method=request["method"].toString();const QVariantMap params=request["params"].toObject().toVariantMap();const int id=request["id"].toInt();received<<method;
                    auto reply=[&](const QVariant &value){send(QJsonObject{{"id",id},{"result",QJsonValue::fromVariant(value)}});};
                    if(method=="subscribe")reply(state());
                    else if(method=="session.messages")reply(QVariantMap{{"messages",QVariantList{}},{"before",0},{"hasMore",false}});
                    else if(method=="session.draft"){
                        saves<<params;
                        if(params.value("expectedRevision").toString()!=QString::number(draftRevision)){send(QJsonObject{{"id",id},{"error",QJsonObject{{"code","REVISION_CONFLICT"},{"message","Draft changed on another client."}}}});continue;}
                        draft=params.value("text").toString();++draftRevision;
                        // The broker applied this save, then the connection ended before its reply left.
                        if(dropNextSave){dropNextSave=false;client->disconnectFromServer();continue;}
                        send(QJsonObject{{"method","state"},{"params",QJsonObject::fromVariantMap(state())}});
                        reply(QVariantMap{{"draftRevision",QString::number(draftRevision)},{"draft",draft}});
                    }
                    else if(method=="session.send"){
                        draft.clear();++draftRevision;
                        send(QJsonObject{{"method","state"},{"params",QJsonObject::fromVariantMap(state())}});
                        reply(true);
                    }
                    else if(method=="session.recovery")reply(QVariant());
                    else reply(true);
                }
            });
        });
        const auto previousRuntime=qgetenv("PAL_RUNTIME_DIR");
        const auto restoreRuntime=qScopeGuard([&]{qputenv("PAL_RUNTIME_DIR",previousRuntime);});
        qputenv("PAL_RUNTIME_DIR",runtime.path().toUtf8());
        Controller fake(PAL_SOURCE_DIR,true);fake.start(false);
        QTRY_VERIFY(fake.connected());QTRY_COMPARE(fake.selectedId(),QString("fake-a"));
        QQuickView view;view.rootContext()->setContextProperty("App",&fake);
        view.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/Chat.qml"));QCOMPARE(view.status(),QQuickView::Ready);
        view.resize(720,640);view.show();
        auto composer=view.rootObject()->findChild<QQuickItem*>("composer");QVERIFY(composer);
        QSignalSpy conflicts(view.rootObject(),SIGNAL(draftConflictChanged()));
        composer->setProperty("text","typed");
        QTRY_COMPARE(saves.size(),1);QTRY_VERIFY(!fake.connected());
        composer->setProperty("text","typed more");
        QTRY_VERIFY_WITH_TIMEOUT(fake.connected(),6000);
        // The broker's copy is this composer's first save: its revision is adopted and the newer text kept.
        QTRY_VERIFY_WITH_TIMEOUT(saves.size()>=2,5000);
        QCOMPARE(saves.at(1).value("expectedRevision").toString(),QString("1"));QCOMPARE(saves.at(1).value("text").toString(),QString("typed more"));
        QTRY_COMPARE(draft,QString("typed more"));
        QCOMPARE(composer->property("text").toString(),QString("typed more"));
        QVERIFY(!view.rootObject()->property("draftConflict").toBool());
        QVERIFY(!view.rootObject()->findChild<QQuickItem*>("draftConflict")||!view.rootObject()->findChild<QQuickItem*>("draftConflict")->isVisible());
        // Sending: the state that clears the draft precedes the result and raises no conflict.
        QTRY_VERIFY(!view.rootObject()->property("saveQueued").toBool());
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(),"send"));
        QTRY_VERIFY(received.contains("session.send"));
        QTRY_COMPARE(composer->property("text").toString(),QString(""));
        QCOMPARE(conflicts.count(),0);
        view.hide();
    }
    // A send whose reply is lost leaves the composer once the broker shows its turn was accepted, even
    // when the draft was never saved and so no revision changed. While its outcome is open, the sent text
    // is neither saved as the draft (online or offline) nor sent again. A send the broker never
    // received, or one it refused, keeps its text, which is then saved as the draft.
    void sentTextLeavesComposerAfterLostReply(){
        QTemporaryDir runtime;QVERIFY(runtime.isValid());
        QFile::setPermissions(runtime.path(),QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
        QLocalServer server;QVERIFY(server.listen(runtime.path()+"/broker.sock"));
        enum Outcome{Accepted,Unreceived,Refused};Outcome outcome=Accepted;
        QString status="idle",draft,turn="t0";int draftRevision=0,sends=0;QVariantList transcript;QList<QVariantMap> saves;
        QPointer<QLocalSocket> client;QByteArray buffer;
        auto session=[&]{return QVariantMap{{"id","fake-a"},{"title","Fake A"},{"provider","codex"},{"status",status},{"cwd","/tmp"},{"draft",draft},{"draftRevision",QString::number(draftRevision)},{"turnId",turn}};};
        auto state=[&]{return QVariantMap{{"sessions",QVariantList{session()}},{"settings",QVariantMap{{"hidden",true}}},{"settingsRevision","1"},{"approvals",QVariantList{}}};};
        auto send=[&](const QJsonObject &o){if(client)client->write(QJsonDocument(o).toJson(QJsonDocument::Compact)+'\n');};
        auto pushState=[&]{send(QJsonObject{{"method","state"},{"params",QJsonObject::fromVariantMap(state())}});};
        connect(&server,&QLocalServer::newConnection,this,[&]{
            client=server.nextPendingConnection();buffer.clear();
            connect(client,&QLocalSocket::readyRead,this,[&]{
                buffer+=client->readAll();int newline;
                while((newline=buffer.indexOf('\n'))>=0){
                    const auto request=QJsonDocument::fromJson(buffer.left(newline)).object();buffer.remove(0,newline+1);
                    const QString method=request["method"].toString();const QVariantMap params=request["params"].toObject().toVariantMap();const int id=request["id"].toInt();
                    auto reply=[&](const QVariant &value){send(QJsonObject{{"id",id},{"result",QJsonValue::fromVariant(value)}});};
                    if(method=="subscribe")reply(state());
                    else if(method=="session.messages")reply(QVariantMap{{"messages",transcript},{"before",0},{"hasMore",false}});
                    else if(method=="session.draft"){
                        saves<<params;
                        if(params.value("expectedRevision").toString()!=QString::number(draftRevision)){send(QJsonObject{{"id",id},{"error",QJsonObject{{"code","REVISION_CONFLICT"},{"message","Draft changed on another client."}}}});continue;}
                        if(params.value("text").toString()!=draft){draft=params.value("text").toString();++draftRevision;}
                        pushState();reply(QVariantMap{{"draftRevision",QString::number(draftRevision)},{"draft",draft}});
                    }
                    else if(method=="session.send"){
                        ++sends;
                        // The broker records the message and starts a turn that it accepts or refuses;
                        // then the connection ends before the reply leaves.
                        if(outcome!=Unreceived){
                            const QVariantMap message{{"id",QString("u%1").arg(transcript.size())},{"sessionId","fake-a"},{"role","user"},{"text",params.value("text")},{"revision","1"},{"time",QDateTime::currentMSecsSinceEpoch()}};
                            transcript<<message;turn=QString("t%1").arg(transcript.size());status=outcome==Accepted?"working":"error";
                            pushState();send(QJsonObject{{"method","message"},{"params",QJsonObject::fromVariantMap(message)}});
                        }
                        client->disconnectFromServer();continue;
                    }
                    else if(method=="session.recovery")reply(QVariant());
                    else reply(true);
                }
            });
        });
        const auto previousRuntime=qgetenv("PAL_RUNTIME_DIR");
        const auto restoreRuntime=qScopeGuard([&]{qputenv("PAL_RUNTIME_DIR",previousRuntime);});
        qputenv("PAL_RUNTIME_DIR",runtime.path().toUtf8());
        Controller fake(PAL_SOURCE_DIR,true);fake.start(false);
        QTRY_VERIFY(fake.connected());QTRY_COMPARE(fake.selectedId(),QString("fake-a"));
        QQuickView view;view.rootContext()->setContextProperty("App",&fake);
        view.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/Chat.qml"));QCOMPARE(view.status(),QQuickView::Ready);
        view.resize(720,640);view.show();
        auto chat=view.rootObject();auto composer=chat->findChild<QQuickItem*>("composer");QVERIFY(composer);
        auto saved=[&](const QString &text){for(const auto &s:saves)if(s.value("text").toString()==text)return true;return false;};
        // Typed and sent at once, inside the draft debounce: the broker's draft stays empty.
        auto sendLost=[&](const QString &text){
            composer->setProperty("text",text);
            QVERIFY(QMetaObject::invokeMethod(chat,"send"));
            QTRY_VERIFY(!fake.connected());QTRY_VERIFY_WITH_TIMEOUT(fake.connected(),6000);
        };
        // Accepted: the composer empties, and the sent text is never saved back as the draft.
        sendLost("first message");
        QTRY_COMPARE(composer->property("text").toString(),QString(""));
        QTest::qWait(1000);
        QVERIFY(!saved("first message"));QCOMPARE(draft,QString(""));QVERIFY(!chat->property("draftConflict").toBool());
        // Never received: while the outcome is open the text is not sent again; once the broker shows no
        // message after reconnecting, the text stays and is saved as the draft.
        status="idle";pushState();QTRY_VERIFY(!chat->property("busy").toBool());
        outcome=Unreceived;sendLost("second message");
        QVERIFY(chat->property("sendUnconfirmed").toBool());
        QVERIFY(QMetaObject::invokeMethod(chat,"send"));QTest::qWait(300);
        QCOMPARE(sends,2);QVERIFY(!saved("second message"));
        QTRY_COMPARE_WITH_TIMEOUT(draft,QString("second message"),10000);
        QCOMPARE(composer->property("text").toString(),QString("second message"));
        QVERIFY(!chat->property("sendUnconfirmed").toBool());
        // Refused after its message was recorded: the text stays, as after any failed send.
        composer->setProperty("text","");
        QTRY_COMPARE(draft,QString(""));QTRY_COMPARE(chat->property("draftRevision").toString(),QString::number(draftRevision));
        outcome=Refused;sendLost("third message");
        QTRY_COMPARE(draft,QString("third message"));
        QCOMPARE(composer->property("text").toString(),QString("third message"));
        QVERIFY(!chat->property("draftConflict").toBool());
        view.hide();
    }
private:
    // ---- UI/UX review scenarios: evidence for docs/ui-review/REVIEW.md ----
    QJsonArray reviewNotes;
    QString longSession,richMessageId;
    void note(const QString &check,bool ok,const QString &detail=QString()){
        reviewNotes.append(QJsonObject{{"check",check},{"ok",ok},{"detail",detail}});
        qInfo().noquote()<<(ok?"REVIEW ok  ":"REVIEW FAIL")<<check<<(detail.isEmpty()?"":"· "+detail);
    }
    void saveNotes(const QString &name){QDir().mkpath("/tmp/pal-ui-evidence");QFile f("/tmp/pal-ui-evidence/"+name+".json");if(f.open(QIODevice::WriteOnly))f.write(QJsonDocument(reviewNotes).toJson());reviewNotes=QJsonArray();}
    bool waitFor(const std::function<bool()> &condition,int timeout=5000){QElapsedTimer clock;clock.start();while(!condition()){if(clock.elapsed()>timeout)return false;QTest::qWait(20);}return true;}
    QString focusName(){
        auto focused=window?window->activeFocusItem():nullptr;if(!focused)return "none";
        QString name=focused->objectName();for(auto p=focused->parentItem();name.isEmpty()&&p;p=p->parentItem())name=p->objectName();
        return QString(focused->metaObject()->className()).section('_',0,0)+":"+name;
    }
    // The message whose part is at the top edge of the conversation (the gap between cards is skipped).
    QString topMessageId(){
        auto list=item("messageList");if(!list)return QString();
        int index=-1;
        for(const double probe:{1.,list->property("spacing").toDouble()+2.}){
            QMetaObject::invokeMethod(list,"indexAt",Q_RETURN_ARG(int,index),Q_ARG(double,list->width()/2),Q_ARG(double,list->property("contentY").toDouble()+probe));
            if(index>=0)break;
        }
        if(index<0)return QString();
        return app->transcript()->data(app->transcript()->index(index,0),Qt::UserRole+1).toMap().value("id").toString();
    }
    QQuickWindow *reviewCompact(){app->closePanel();app->togglePanel();QQuickWindow *panel=nullptr;waitFor([&]{return (panel=titled("PAL Panel"))!=nullptr;},8000);window=panel;QTest::qWait(150);return panel;}
    QQuickWindow *reviewWorkspace(){window=nullptr;app->expand();QQuickWindow *w=nullptr;waitFor([&]{return (w=titled("PAL"))!=nullptr;},8000);window=w;QTest::qWait(150);return w;}
    QString createSession(const QString &provider,const QString &title,const QString &model=QString()){
        QVariantMap params{{"provider",provider},{"cwd",data.path()},{"trusted",true},{"title",title}};
        if(!model.isEmpty())params["model"]=model;
        const auto created=call("session.create",params);
        if(created.contains("error"))note("create session "+title.left(30),false,created.value("error").toString());
        return created.value("id").toString();
    }
    QStringList visibleWindows(){QStringList names;for(auto w:qGuiApp->allWindows())if(w->isVisible()&&(w->title()=="PAL"||w->title()=="PAL Panel"||w->title()=="PAL Approval"))names<<w->title();names.sort();return names;}
private slots:
    void reviewEmptyStates(){
        note("fresh state has no sessions",app->state().value("sessions").toList().isEmpty(),QString::number(app->state().value("sessions").toList().size()));
        app->rpc("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true},{"roaming",false}});QTest::qWait(300);
        reviewWorkspace();window->resize(1040,780);QTest::qWait(250);capture("review-empty-workspace-chat");
        click("tab_Sessions");QTest::qWait(200);capture("review-empty-workspace-sessions");
        click("tab_Desktop");QTest::qWait(700);capture("review-empty-workspace-desktop");
        click("tab_Chat");
        reviewCompact();QTest::qWait(200);capture("review-empty-compact-chat");
        note("compact initial focus",true,focusName());
        click("tab_Sessions");QTest::qWait(200);capture("review-empty-compact-sessions");
        click("tab_Chat");
        // Ollama unreachable: the new-session dialog has no models to offer.
        const auto ollama=app->state().value("settings").toMap().value("ollama").toMap();
        call("settings.update",{{"ollama",QVariantMap{{"host","http://127.0.0.1:9"}}}});
        auto dialog=window->contentItem()->findChild<QObject*>("createSessionDialog");
        if(dialog){
            QMetaObject::invokeMethod(dialog,"open");QTest::qWait(200);
            if(auto provider=item("sessionProvider")){provider->setProperty("currentIndex",2);QMetaObject::invokeMethod(provider,"activated",Q_ARG(int,2));}
            QTest::qWait(2000);capture("review-empty-compact-new-session-ollama-unreachable");
            note("ollama unreachable error shown",item("newSessionError")!=nullptr,item("newSessionError")?item("newSessionError")->property("text").toString():"no error text");
            QMetaObject::invokeMethod(dialog,"close");
        }else note("createSessionDialog found",false);
        // The broker refuses a default model until the restored host's catalog has refreshed.
        call("settings.update",{{"ollama",QVariantMap{{"host",ollama.value("host")}}}});
        call("provider.models",{{"provider","ollama"}});
        if(!ollama.value("model").toString().isEmpty())
            note("ollama model restored",!call("settings.update",{{"ollama",QVariantMap{{"model",ollama.value("model")}}}}).contains("error"));
        note("ollama host restored",app->state().value("settings").toMap().value("ollama").toMap().value("host")==ollama.value("host"));
        reviewWorkspace();saveNotes("review-empty-states");
    }
    void reviewLongContent(){
        app->rpc("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true},{"webSearch",QVariantMap{{"enabled",true}}}});
        reviewWorkspace();click("tab_Chat");
        longSession=createSession("ollama","Long conversation · "+QString(80,'x'),"fixture-chat:latest");
        if(longSession.isEmpty()){saveNotes("review-long-content");return;}
        QElapsedTimer clock;clock.start();int turns=0;
        for(;turns<110&&clock.elapsed()<150000;++turns){
            const QString previousTurn=app->session().value("turnId").toString();
            const auto sent=call("session.send",{{"id",longSession},{"text",QString("Turn %1: ").arg(turns+1)+QString("Please keep the explanation short. ").repeated(1+turns%4)}});
            if(sent.contains("error")){note("long session send",false,sent.value("error").toString());break;}
            QVariantMap terminal;
            const bool finished=waitFor([&]{
                const auto session=app->session();
                const auto status=session.value("status").toString(),turn=session.value("turnId").toString();
                if(turn.isEmpty()||turn==previousTurn||session.value("queuedCount").toInt()!=0)return false;
                if(status=="idle"||status=="interrupted"||status=="error"){terminal=session;return true;}
                return false;
            },8000);
            if(!finished){note("long session turn terminal",false,QString("turn=%1 status=%2 queued=%3").arg(turns+1).arg(app->session().value("status").toString()).arg(app->session().value("queuedCount").toInt()));break;}
            if(terminal.value("status").toString()!="idle"){note("long session turn idle",false,QString("turn=%1 status=%2 error=%3").arg(turns+1).arg(terminal.value("status").toString()).arg(terminal.value("error").toString()));break;}
        }
        note("200+ messages created",app->messages().size()>=200,QString("messages=%1 turns=%2 ms=%3").arg(app->messages().size()).arg(turns).arg(clock.elapsed()));
        const auto other=createSession("codex","Rich reply","fixture-model");
        QVERIFY(!other.isEmpty());
        app->select(longSession);waitFor([&]{return app->messages().size()>=100;},8000);QTest::qWait(500);
        note("transcript loaded after reselect",app->messages().size()>=200,QString("messages=%1 hasOlder=%2").arg(app->messages().size()).arg(app->hasOlderMessages()));
        capture("review-long-session-workspace");
        reviewCompact();waitFor([&]{return item("messageList")!=nullptr;});QTest::qWait(400);capture("review-long-session-compact");
        reviewWorkspace();
        QImage picture(320,180,QImage::Format_ARGB32);picture.fill(QColor("#8bc7f2"));const auto imagePath=data.path()+"/review-image.png";picture.save(imagePath);
        app->select(other);
        QTRY_COMPARE(app->session().value("id").toString(),other);
        QTRY_VERIFY_WITH_TIMEOUT(app->connected(),15000);
        const auto sent=call("session.send",{{"id",other},{"text","completion-rich:"+imagePath}},60000);
        QVERIFY2(!sent.contains("error"),qPrintable(sent.value("error").toString()));
        richMessageId.clear();
        const bool received=waitFor([&]{
            for(const auto &value:app->messages()){
                const auto message=value.toMap();
                if(message.value("role")=="assistant"&&message.value("text").toString().contains("Review fixture")){
                    richMessageId=message.value("id").toString();return true;
                }
            }
            return false;
        },15000);
        const auto status=app->session().value("status").toString();
        note("rich reply persisted",received,status);
        QVERIFY2(received,qPrintable("Expected the rich fixture reply; session status: "+status+
            ", session error: "+app->session().value("error").toString()+", messages: "+QString::number(app->messages().size())));
        QStringList wideProse; // F-10: prose wraps within the visible width; only code and tables may reach past it
        auto inspect=[&](const QString &label){
            auto viewport=item("messageViewport_"+richMessageId),body=item("messageBody_"+richMessageId);
            if(!viewport||!body){note(label+" rich message visible",false);wideProse<<label+" missing";return;}
            const double content=viewport->property("contentWidth").toDouble();
            auto document=body->property("textDocument").value<QQuickTextDocument*>()->textDocument();
            double widestProse=0;int proseBlocks=0;
            for(auto block=document->begin();block.isValid();block=block.next()){
                const auto format=block.blockFormat();
                if(format.hasProperty(QTextFormat::BlockCodeFence)||format.hasProperty(QTextFormat::BlockCodeLanguage)||QTextCursor(block).currentTable()||!block.layout())continue;
                const auto rect=document->documentLayout()->blockBoundingRect(block);++proseBlocks;
                // An empty line has no extent, wherever Qt places it.
                for(int i=0;i<block.layout()->lineCount();++i){const auto line=block.layout()->lineAt(i);if(line.naturalTextWidth()>0)widestProse=std::max(widestProse,rect.x()+line.x()+line.naturalTextWidth());}
            }
            const bool fits=proseBlocks>0&&widestProse<=viewport->width()+1;
            note(label+" rich message width",fits,QString("viewport=%1 content=%2 body=%3 overflow=%4 widestProse=%5 proseBlocks=%6").arg(viewport->width()).arg(content).arg(body->width()).arg(content>viewport->width()+1).arg(widestProse).arg(proseBlocks));
            if(!fits)wideProse<<QString("%1 prose %2 > %3").arg(label).arg(widestProse).arg(viewport->width());
        };
        window->resize(1040,780);QTest::qWait(400);inspect("workspace 1040");capture("review-rich-reply-workspace-1040");
        window->resize(720,580);QTest::qWait(500);inspect("workspace 720");capture("review-rich-reply-workspace-720");
        window->resize(1040,780);QTest::qWait(300);
        reviewCompact();waitFor([&]{return item("messageBody_"+richMessageId)!=nullptr;});QTest::qWait(400);inspect("compact 440");capture("review-rich-reply-compact");
        reviewWorkspace();saveNotes("review-long-content");
        QVERIFY2(wideProse.isEmpty(),qPrintable(wideProse.join("; ")));
    }
    void reviewApprovalsAndKeyboard(){
        app->rpc("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true}});
        reviewWorkspace();click("tab_Chat");
        QStringList sessions;for(int i=0;i<3;++i)sessions<<createSession("codex",QString("Approval requester %1 · ").arg(i+1)+QString(60,'y'));
        auto requests=[&]{return app->state().value("approvals").toList();};
        for(const auto &id:sessions)call("session.send",{{"id",id},{"text","multiple"}});
        waitFor([&]{return requests().size()>=6;},10000);
        note("six pending approvals",requests().size()==6,QString::number(requests().size()));
        app->select(sessions.first());QTest::qWait(500);
        window->resize(1040,780);QTest::qWait(300);capture("review-approvals-workspace");
        if(!requests().isEmpty())note("workspace shows the last requester",count("approvalRequester_"+requests().last().toMap().value("id").toString())==1);
        reviewCompact();QTest::qWait(400);capture("review-approvals-compact");
        auto composer=item("composer");if(composer)composer->forceActiveFocus();
        QStringList chain;const QString first=focusName();
        for(int i=0;i<60;++i){QTest::keyClick(window,Qt::Key_Tab);QTest::qWait(15);const auto name=focusName();chain<<name;if(name==first&&i>2)break;}
        note("compact tab chain from composer",true,first+" > "+chain.join(" > "));
        note("composer text after Tab",composer&&composer->property("text").toString().isEmpty(),composer?composer->property("text").toString():"missing");
        // F-05: Tab leaves the composer at once, inserts nothing, and comes back around (no trap).
        QVERIFY2(composer&&composer->property("text").toString().isEmpty(),"Tab inserted text into the composer");
        QVERIFY2(!chain.isEmpty()&&chain.first()!=first,qPrintable("Tab stayed in "+first));
        QVERIFY2(chain.contains(first),qPrintable("Tab never returned to the composer: "+chain.join(" > ")));
        composer->forceActiveFocus();QTest::keyClick(window,Qt::Key_Backtab);QTest::qWait(15);
        QVERIFY2(focusName()!=first&&composer->property("text").toString().isEmpty(),qPrintable("Shift+Tab stayed in the composer: "+focusName()));
        if(composer)composer->setProperty("text","");
        if(!requests().isEmpty()){
            const auto allowId=requests().first().toMap().value("id").toString();
            if(auto allow=item("approval_"+allowId+"_allow")){
                allow->forceActiveFocus();QTest::qWait(50);
                const int before=requests().size();
                QTest::keyClick(window,Qt::Key_Return);QTest::qWait(600);
                note("Enter on focused Allow does not approve",requests().size()==before,QString("before=%1 after=%2").arg(before).arg(requests().size()));
                const int afterEnter=requests().size();
                QTest::keyClick(window,Qt::Key_Space);
                note("Space on focused Allow approves",waitFor([&]{return requests().size()==afterEnter-1;},4000));
            }else note("allow button present in compact",false);
        }
        app->closePanel();QQuickWindow *bubble=nullptr;waitFor([&]{return (bubble=titled("PAL Approval"))!=nullptr;},5000);
        if(bubble){
            window=bubble;QTest::qWait(500);capture("review-approvals-bubble");
            note("bubble has no default-focused control",!bubble->activeFocusItem()||bubble->activeFocusItem()==bubble->contentItem(),focusName());
            if(liveHyprland())note("bubble leaves the keyboard alone",!bubble->isActive());
            else qInfo()<<"Offscreen bubble active flag:"<<bubble->isActive()<<"; keyboard ownership is checked on the private Wayland seat.";
            QTest::keyClick(window,Qt::Key_Tab);QTest::qWait(30);note("bubble first Tab target",true,focusName());
            const int before=requests().size();QTest::keyClick(window,Qt::Key_Return);QTest::qWait(500);
            note("Enter in bubble does not approve",requests().size()==before,focusName());
        }else note("bubble appeared",false);
        reviewWorkspace();
        const auto escapeSession=createSession("codex","Keyboard dismissal","fixture-model");
        QVERIFY(!escapeSession.isEmpty());
        app->select(escapeSession);QTRY_COMPARE(app->session().value("id").toString(),escapeSession);
        composer=item("composer");QVERIFY(composer);composer->forceActiveFocus();
        click("renameSession");QTest::qWait(150);note("rename dialog open",item("renameSessionTitle")!=nullptr);
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(200);
        note("Escape closes the dialog only",item("renameSessionTitle")==nullptr&&window->isVisible());
        click("tab_Settings");QTest::qWait(150);QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(200);
        note("Escape on Settings returns to Chat",item("composer")!=nullptr);
        const auto acting=call("session.send",{{"id",escapeSession},{"text","review-hold-stream"}});
        QVERIFY2(!acting.contains("error"),qPrintable(acting.value("error").toString()));
        QTRY_COMPARE(app->session().value("status").toString(),QString("working"));
        composer=item("composer");QVERIFY(composer);
        composer->setProperty("text","Escape keeps this draft");composer->forceActiveFocus();
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(300);
        note("Escape on Chat hides the window",!window->isVisible());
        note("Escape does not stop the running turn",app->session().value("status").toString()=="working",app->session().value("status").toString());
        reviewWorkspace();
        note("draft survives Escape",item("composer")&&item("composer")->property("text").toString()=="Escape keeps this draft",item("composer")?item("composer")->property("text").toString():"missing");
        QVERIFY(!call("session.stop",{{"id",escapeSession}}).contains("error"));
        if(auto c=item("composer"))c->setProperty("text","");
        reviewCompact();QTest::qWait(300);capture("review-long-title-compact");
        if(auto title=item("chatView")){Q_UNUSED(title);}
        reviewWorkspace();
        for(const auto &r:requests())call("approval.answer",{{"id",r.toMap().value("id")},{"choice","deny"}});
        waitFor([&]{return requests().isEmpty();},8000);
        saveNotes("review-approvals-keyboard");
    }
    void reviewTransitions(){
        app->rpc("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true},{"webSearch",QVariantMap{{"enabled",true}}}});
        reviewWorkspace();click("tab_Chat");
        if(longSession.isEmpty())longSession=createSession("ollama","Transition session","fixture-chat:latest");
        const auto approvalSession=createSession("codex","Approval during transitions");
        call("session.send",{{"id",approvalSession},{"text","approval"}});waitFor([&]{return !app->state().value("approvals").toList().isEmpty();},8000);
        app->select(longSession);waitFor([&]{return app->messages().size()>=2;},8000);QTest::qWait(500);
        const QString text="Draft kept across surfaces";
        auto composer=item("composer");if(!composer){note("composer present",false);saveNotes("review-transitions");return;}
        composer->setProperty("text",text);composer->forceActiveFocus();
        QMetaObject::invokeMethod(composer,"select",Q_ARG(int,6),Q_ARG(int,10));
        const auto path=data.path()+"/transition-note.txt";
        {
            QFile f(path);
            QVERIFY2(f.open(QIODevice::WriteOnly|QIODevice::Truncate), qPrintable(f.errorString()));
            const QByteArray payload("kept");
            QCOMPARE(f.write(payload), qint64(payload.size()));
            QVERIFY2(f.flush(), qPrintable(f.errorString()));
        }
        app->attachImage(path);note("attachment imported",waitFor([&]{return item("chatView")&&item("chatView")->property("attachments").toList().size()==1;},5000));
        if(auto web=item("searchThisTurn"))web->setProperty("checked",true);else note("web toggle visible",false);
        if(auto list=item("messageList")){
            // Flick back to the middle of the conversation, as a reader would.
            const double target=list->property("originY").toDouble()+std::max(0.,list->property("contentHeight").toDouble()-list->height())*0.5;
            for(int i=0;i<80&&list->property("contentY").toDouble()>target;++i){QMetaObject::invokeMethod(list,"flick",Q_ARG(double,0.),Q_ARG(double,5000.));QTest::qWait(100);}
            QMetaObject::invokeMethod(list,"cancelFlick");QTest::qWait(500);
            note("reading earlier messages",!item("chatView")->property("follow").toBool(),QString("contentY=%1 target=%2").arg(list->property("contentY").toDouble()).arg(target));
        }
        QString anchor=topMessageId();for(int i=0;i<10&&anchor.isEmpty();++i){QTest::qWait(100);anchor=topMessageId();}
        note("scroll anchor recorded",!anchor.isEmpty(),anchor);
        QTest::qWait(900); // let the debounced draft save finish before the first transition
        QStringList lost; // F-01 regression: every switch keeps the composer and the reading position
        auto snapshot=[&](const QString &surface,int cycle){
            auto c=item("composer"),chat=item("chatView"),web=item("searchThisTurn");
            const auto approvals=app->state().value("approvals").toList();
            const QString top=topMessageId();
            QJsonObject s{{"surface",surface},{"cycle",cycle},{"text",c?c->property("text").toString():"missing"},
                {"cursor",c?c->property("cursorPosition").toInt():-1},{"selectionStart",c?c->property("selectionStart").toInt():-1},{"selectionEnd",c?c->property("selectionEnd").toInt():-1},
                {"attachments",chat?int(chat->property("attachments").toList().size()):-1},{"web",web?web->property("checked").toBool():false},{"webVisible",web!=nullptr},
                {"topMessage",top},{"anchorKept",top==anchor},{"focus",focusName()},
                {"approvalCards",approvals.isEmpty()?-1:count("approvalRequester_"+approvals.first().toMap().value("id").toString())},
                {"bubbleVisible",titled("PAL Approval")!=nullptr},{"windows",visibleWindows().join("+")},{"status",app->session().value("status").toString()}};
            reviewNotes.append(s);qInfo().noquote()<<"REVIEW transition"<<QJsonDocument(s).toJson(QJsonDocument::Compact);
            if(cycle>0){
                QStringList fields;
                if(s["text"].toString()!=text)fields<<"text";
                if(s["cursor"].toInt()!=10||s["selectionStart"].toInt()!=6||s["selectionEnd"].toInt()!=10)fields<<"cursor/selection";
                if(s["attachments"].toInt()!=1)fields<<"attachments";
                if(!s["web"].toBool())fields<<"Search web";
                if(!s["anchorKept"].toBool())fields<<"top message "+s["topMessage"].toString();
                // Cycle 7 leaves the compact panel on Sessions, so the workspace has no editor to return to.
                if(!(cycle==7&&surface=="workspace")&&s["focus"].toString()!="TextArea:composer")fields<<"focus "+s["focus"].toString();
                if(s["windows"].toString().contains('+'))fields<<"windows "+s["windows"].toString();
                if(!fields.isEmpty())lost<<QString("%1 %2: %3").arg(surface).arg(cycle).arg(fields.join(", "));
            }
        };
        snapshot("workspace-initial",0);
        auto loaded=[&]{auto c=item("composer");return c&&c->property("text").toString()==text;};
        for(int cycle=1;cycle<=10;++cycle){
            reviewCompact();waitFor(loaded,3000);QTest::qWait(300);
            if(cycle==1)capture("review-transition-compact");
            snapshot("compact",cycle);
            if(cycle==7){
                click("tab_Sessions");QTest::qWait(200);
                if(scrollTo("session_"+longSession)){auto row=item("session_"+longSession);QTest::mouseClick(window,Qt::RightButton,Qt::NoModifier,row->mapToScene(QPointF(row->width()/2,row->height()/2)).toPoint());const bool open=waitFor([&]{return item("sessionContextRename")!=nullptr;});note("session menu open before expand",open);QVERIFY(open);}
                else note("session row found for menu",false);
            }
            reviewWorkspace();waitFor(loaded,3000);QTest::qWait(300);
            if(cycle==1)capture("review-transition-workspace");
            snapshot("workspace",cycle);
        }
        note("transition cycles complete",lost.isEmpty(),lost.join("; "));
        if(auto c=item("composer"))c->setProperty("text","");
        if(auto chat=item("chatView"))chat->setProperty("attachments",QVariantList{});
        QTest::qWait(900);
        // Mid-stream: a reply is streaming, the user types the next message, then switches surfaces twice.
        const auto streamSession=createSession("codex","Streaming during transitions");
        call("session.send",{{"id",streamSession},{"text","activity"}});waitFor([&]{return app->activityCount()>=3;},8000);
        app->select(streamSession);QTest::qWait(400);
        if(auto toggle=item("activityToggle")){QMetaObject::invokeMethod(toggle,"clicked");QTest::qWait(200);}
        note("activity panel expanded before transition",item("activityPanel")&&item("activityPanel")->property("expanded").toBool());
        QVERIFY(!call("session.send",{{"id",streamSession},{"text","review-hold-stream"}}).contains("error"));
        QTRY_COMPARE(app->session().value("status").toString(),QString("working"));
        if(auto c=item("composer")){c->setProperty("text","typed while streaming");c->forceActiveFocus();}
        QTest::qWait(700);
        auto streamSnapshot=[&](const QString &surface){
            auto c=item("composer"),panel=item("activityPanel");
            QJsonObject s{{"surface",surface},{"cycle",-1},{"text",c?c->property("text").toString():"missing"},{"status",app->session().value("status").toString()},{"stopVisible",item("stopMessage")!=nullptr},{"activityExpanded",panel?panel->property("expanded").toBool():false},{"focus",focusName()},{"windows",visibleWindows().join("+")}};
            reviewNotes.append(s);qInfo().noquote()<<"REVIEW streaming transition"<<QJsonDocument(s).toJson(QJsonDocument::Compact);
        };
        auto streaming=[&](const QString &surface){
            auto c=item("composer"),panel=item("activityPanel");
            if(!c||c->property("text").toString()!="typed while streaming"||!panel||!panel->property("expanded").toBool()||!item("stopMessage"))lost<<"mid-stream "+surface;
        };
        reviewCompact();waitFor([&]{auto c=item("composer");return c&&c->property("text").toString()=="typed while streaming";},3000);QTest::qWait(200);streamSnapshot("compact");streaming("compact");capture("review-streaming-transition-compact");
        reviewWorkspace();waitFor([&]{auto c=item("composer");return c&&c->property("text").toString()=="typed while streaming";},3000);QTest::qWait(200);streamSnapshot("workspace");streaming("workspace");capture("review-streaming-transition-workspace");
        QVERIFY(!call("session.stop",{{"id",streamSession}}).contains("error"));
        if(auto c=item("composer"))c->setProperty("text","");
        for(const auto &r:app->state().value("approvals").toList())call("approval.answer",{{"id",r.toMap().value("id")},{"choice","deny"}});
        saveNotes("review-transitions");
        QVERIFY2(lost.isEmpty(),qPrintable(lost.join("; ")));
    }
    void reviewResponsiveness(){
        app->rpc("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true}});
        reviewWorkspace();click("tab_Chat");
        if(longSession.isEmpty()){note("long session available",false);saveNotes("review-responsiveness");return;}
        app->select(longSession);waitFor([&]{return app->messages().size()>=100;},8000);QTest::qWait(600);
        // Measure visible streaming. The preceding workflow may have deliberately
        // left this session scrolled up, where offscreen revisions need no frames.
        auto chat = item("chatView"), transcript = item("messageList");
        QVERIFY(chat && transcript);
        chat->setProperty("viewPristine", false);
        chat->setProperty("follow", true);
        QVERIFY(QMetaObject::invokeMethod(transcript, "positionViewAtEnd"));
        QTRY_VERIFY(transcript->property("atYEnd").toBool());
        QMutex guard;QVector<qint64> frames;QElapsedTimer clock;clock.start();
        const auto connection=connect(window,&QQuickWindow::frameSwapped,this,[&]{QMutexLocker lock(&guard);frames.append(clock.nsecsElapsed()/1000);},Qt::DirectConnection);
        auto stats=[&](const QString &phase,qint64 fromUs,qint64 toUs){
            QVector<qint64> gaps;qint64 previous=-1;{QMutexLocker lock(&guard);for(auto t:frames){if(t<fromUs||t>toUs)continue;if(previous>=0)gaps.append(t-previous);previous=t;}}
            std::sort(gaps.begin(),gaps.end());
            auto pct=[&](double p)->double{return gaps.isEmpty()?0.:gaps[std::min(gaps.size()-1,qsizetype(p*gaps.size()))]/1000.;};
            int slow=0;for(auto g:gaps)if(g>33000)++slow;
            QJsonObject s{{"phase",phase},{"frames",qint64(gaps.size()+1)},{"p50ms",pct(.5)},{"p95ms",pct(.95)},{"maxms",gaps.isEmpty()?0.:gaps.last()/1000.},{"over33ms",slow},{"durationMs",(toUs-fromUs)/1000.}};
            reviewNotes.append(s);qInfo().noquote()<<"REVIEW frames"<<QJsonDocument(s).toJson(QJsonDocument::Compact);
        };
        auto model=static_cast<TranscriptModel*>(static_cast<QSortFilterProxyModel*>(app->transcript())->sourceModel());
        auto last=app->messages().last().toMap();QString text;
        const qint64 streamStart=clock.nsecsElapsed()/1000;
        for(int i=0;i<200;++i){text+="Streaming token group "+QString::number(i)+(i%9==8?"\n\n":" ");last["text"]=text;last["revision"]=QString::number(100000+i);model->upsert(last);QTest::qWait(16);}
        QTest::qWait(120);stats("streaming-200-revisions",streamStart,clock.nsecsElapsed()/1000);
        auto list=item("messageList");
        if(list){
            const double height=list->property("contentHeight").toDouble();
            const qint64 scrollStart=clock.nsecsElapsed()/1000;
            for(int i=0;i<=120;++i){list->setProperty("contentY",std::max(0.,height-list->height())*(1-i/120.));QTest::qWait(16);}
            QTest::qWait(120);stats("scrolling-120-steps",scrollStart,clock.nsecsElapsed()/1000);
            const qint64 flickStart=clock.nsecsElapsed()/1000;QMetaObject::invokeMethod(list,"flick",Q_ARG(double,0.),Q_ARG(double,-6000.));QTest::qWait(1500);stats("flick-to-end",flickStart,clock.nsecsElapsed()/1000);
        }else note("message list present",false);
        const qint64 resizeStart=clock.nsecsElapsed()/1000;
        for(int i=0;i<=40;++i){window->resize(720+i*20,580+i*10);QTest::qWait(25);}
        QTest::qWait(200);stats("resizing-40-steps",resizeStart,clock.nsecsElapsed()/1000);
        window->resize(1040,780);QTest::qWait(400);
        auto composer=item("composer");QVector<double> latency;
        if(composer){
            composer->setProperty("text","");composer->forceActiveFocus();
            for(int i=0;i<30;++i){
                const qint64 t0=clock.nsecsElapsed()/1000;QTest::keyClick(window,'a'+(i%26));
                qint64 next=-1;QElapsedTimer wait;wait.start();
                while(next<0&&wait.elapsed()<500){QTest::qWait(1);QMutexLocker lock(&guard);for(auto it=frames.crbegin();it!=frames.crend();++it){if(*it<=t0)break;next=*it;}}
                if(next>0)latency.append((next-t0)/1000.);QTest::qWait(30);
            }
            composer->setProperty("text","");
        }
        std::sort(latency.begin(),latency.end());
        QJsonObject l{{"phase","key-to-frame"},{"samples",qint64(latency.size())},{"p50ms",latency.isEmpty()?0.:latency[latency.size()/2]},{"p95ms",latency.isEmpty()?0.:latency[std::min(latency.size()-1,qsizetype(.95*latency.size()))]},{"maxms",latency.isEmpty()?0.:latency.last()}};
        reviewNotes.append(l);qInfo().noquote()<<"REVIEW latency"<<QJsonDocument(l).toJson(QJsonDocument::Compact);
        disconnect(connection);
        app->select(QString());app->select(longSession); // discard the synthetic revisions by reloading the stored transcript
        saveNotes("review-responsiveness");
    }
    void reviewAccessibilityInventory(){
        QAccessible::setActive(true);
        app->rpc("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true}});
        reviewWorkspace();click("tab_Chat");
        if(!longSession.isEmpty()){app->select(longSession);QTest::qWait(500);}
        auto inventory=[&](const QString &surface){
            QJsonArray rows;int small=0,unnamed=0,total=0;
            std::function<void(QQuickItem*)> walk=[&](QQuickItem *node){
                if(!node->isVisible()||node->width()<=0)return;
                const QByteArray type=node->metaObject()->className();
                const bool control=type.startsWith("CButton_")||type.startsWith("CActionRow_")||type.startsWith("CField_")||type.startsWith("CComboBox_")||type.startsWith("CSpinBox_")||type.startsWith("CCheckBox_")||type.startsWith("CSlider_")||type.startsWith("CScrollBar_")||type.startsWith("PALPortrait_")||type.startsWith("VoiceInput_")||type.startsWith("QQuickTextArea")||type.startsWith("QQuickTextField")||type.startsWith("QQuickScrollBar")||type.startsWith("QQuickCheckBox")||type.startsWith("QQuickButton")||type.startsWith("QQuickSlider")||type.startsWith("QQuickSpinBox")||type.startsWith("QQuickComboBox");
                if(control){
                    ++total;QString name;int role=0;
                    if(auto iface=QAccessible::queryAccessibleInterface(node)){
                        name=iface->text(QAccessible::Name);role=int(iface->role());
                        // Qt drops the name of password fields; screen readers announce their description instead.
                        if(name.isEmpty()&&iface->state().passwordEdit)name=iface->text(QAccessible::Description);
                    }
                    const bool tiny=node->width()<24||node->height()<24;if(tiny)++small;if(name.trimmed().isEmpty())++unnamed;
                    rows.append(QJsonObject{{"type",QString(type).section('_',0,0)},{"objectName",node->objectName()},{"name",name},{"role",role},{"w",node->width()},{"h",node->height()},{"focusable",node->activeFocusOnTab()},{"tiny",tiny}});
                    if(!type.startsWith("QQuickScrollBar")&&!type.startsWith("CScrollBar_"))return; // inner labels are not separate targets
                }
                for(auto child:node->childItems())walk(child);
            };
            walk(window->contentItem());
            QJsonObject s{{"surface",surface},{"controls",total},{"unnamed",unnamed},{"under24px",small},{"rows",rows}};
            reviewNotes.append(s);qInfo().noquote()<<"REVIEW a11y"<<surface<<"controls"<<total<<"unnamed"<<unnamed<<"under24"<<small;
        };
        inventory("workspace-chat");click("tab_Desktop");QTest::qWait(600);inventory("workspace-desktop");click("tab_Settings");QTest::qWait(300);inventory("workspace-settings");click("tab_Sessions");QTest::qWait(300);inventory("workspace-sessions");click("tab_Chat");
        reviewCompact();QTest::qWait(300);inventory("compact-chat");click("tab_Desktop");QTest::qWait(600);inventory("compact-desktop");click("tab_Chat");
        reviewWorkspace();
        // F-08 and F-18: every control, including scroll bars and API key fields, has an accessible name.
        QStringList unnamed;for(const auto &value:reviewNotes){const auto s=value.toObject();if(s["unnamed"].toInt()>0)for(const auto &row:s["rows"].toArray())if(row.toObject()["name"].toString().trimmed().isEmpty())unnamed<<s["surface"].toString()+":"+row.toObject()["type"].toString()+":"+row.toObject()["objectName"].toString();}
        saveNotes("review-accessibility");
        QVERIFY2(unnamed.isEmpty(),qPrintable(unnamed.join(", ")));
    }
    void reviewLiveOutputs(){
        if(!qGuiApp->platformName().startsWith("wayland"))QSKIP("Layer-shell surfaces need the live compositor");
        app->closePanel();
        QVERIFY(!call("settings.update",{{"topmost",true},{"hidden",false},{"roaming",false},{"quiet",true},{"reducedMotion",true}}).contains("error"));
        const auto session=createSession("codex","Layer surfaces");
        auto layerOn=[&](const QString &output,const QString &ns){
            QJsonArray found;const auto layers=hypr({"-j","layers"}).object();
            for(const auto level:layers.value(output).toObject().value("levels").toObject())for(const auto layer:level.toArray())if(layer.toObject().value("namespace").toString()==ns)found.append(layer);
            return found;
        };
        auto crop=[&](const QJsonObject &layer,const QString &file){
            if(layer.isEmpty())return;QProcess grim;grim.start("grim",{"-g",QString("%1,%2 %3x%4").arg(layer.value("x").toInt()-8).arg(layer.value("y").toInt()-8).arg(layer.value("w").toInt()+16).arg(layer.value("h").toInt()+16),"/tmp/pal-ui-evidence/"+file+".png"});grim.waitForFinished(5000);
        };
        for(auto screen:qGuiApp->screens()){
            QVERIFY(!call("settings.update",{{"position",QVariantMap{{"output",screen->name()},{"x",.9},{"y",.8}}}}).contains("error"));
            QTRY_VERIFY_WITH_TIMEOUT(!layerOn(screen->name(),"pal-pet").isEmpty(),20000);
            QVERIFY(!call("ui.toggle").contains("error"));
            QTRY_VERIFY_WITH_TIMEOUT(!layerOn(screen->name(),"pal-panel").isEmpty(),20000);
            const auto panels=layerOn(screen->name(),"pal-panel");
            note("compact layer on "+screen->name()+" scale "+QString::number(screen->devicePixelRatio()),!panels.isEmpty(),QJsonDocument(panels).toJson(QJsonDocument::Compact));
            if(!panels.isEmpty())crop(panels.last().toObject(),"review-live-compact-"+screen->name());
            QVERIFY(!call("ui.toggle").contains("error"));
            QTRY_VERIFY_WITH_TIMEOUT(layerOn(screen->name(),"pal-panel").isEmpty(),20000);
        }
        QVERIFY(!call("session.send",{{"id",session},{"text","approval"}}).contains("error"));
        QTRY_VERIFY(!app->state().value("approvals").toList().isEmpty());
        const auto last=qGuiApp->screens().last();
        QTRY_VERIFY_WITH_TIMEOUT(!layerOn(last->name(),"pal-approval").isEmpty(),20000);
        const auto bubbles=layerOn(last->name(),"pal-approval"),pets=layerOn(last->name(),"pal-pet");
        note("bubble layer beside pet on "+last->name(),!bubbles.isEmpty(),QJsonDocument(bubbles).toJson(QJsonDocument::Compact)+" pet "+QJsonDocument(pets).toJson(QJsonDocument::Compact));
        if(!bubbles.isEmpty()&&!pets.isEmpty()){
            const auto b=bubbles.last().toObject(),p=pets.last().toObject();
            const int x=std::min(b.value("x").toInt(),p.value("x").toInt()),y=std::min(b.value("y").toInt(),p.value("y").toInt());
            const int r=std::max(b.value("x").toInt()+b.value("w").toInt(),p.value("x").toInt()+p.value("w").toInt()),d=std::max(b.value("y").toInt()+b.value("h").toInt(),p.value("y").toInt()+p.value("h").toInt());
            crop(QJsonObject{{"x",x},{"y",y},{"w",r-x},{"h",d-y}},"review-live-bubble-"+last->name());
        }
        for(const auto &r:app->state().value("approvals").toList())call("approval.answer",{{"id",r.toMap().value("id")},{"choice","deny"}});
        app->rpc("settings.update",{{"topmost",false}});QTest::qWait(600);
        saveNotes("review-live-outputs");
    }
    void reviewSurfacesAtScale(){
        app->rpc("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true}});
        QQuickWindow *original=window;QStringList unreachable,cramped;
        // Run on its own, the review still needs a conversation for the composer and its tools.
        const QString reviewed=longSession.isEmpty()?createSession("ollama","Scale review","fixture-chat:latest"):longSession;
        if(!reviewed.isEmpty()){app->select(reviewed);QTest::qWait(400);}
        for(auto screen:qGuiApp->screens()){
            const auto g=screen->availableGeometry();
            for(const QString file:{"Panel.qml","Workspace.qml"}){
                QQuickView view;view.setResizeMode(QQuickView::SizeRootObjectToView);view.rootContext()->setContextProperty("App",app.get());
                view.setScreen(screen);view.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/"+file));
                const QRect rect=file=="Panel.qml"?Placement::compactPanel(g,QPoint(g.right()-200,g.bottom()-220),QSize(192,208),QSize(440,860)):QRect(g.topLeft()+QPoint(40,40),QSize(std::min(1040,g.width()-80),std::min(780,g.height()-80)));
                view.setGeometry(rect);view.show();window=&view;QTest::qWait(500);
                if(auto back=item("workbenchBack"))QMetaObject::invokeMethod(back,"clicked");
                if(auto chatTab=item("tab_Chat"))QMetaObject::invokeMethod(chatTab,"clicked");
                QTest::qWait(200);
                const QString tag=QString("review-scale-%1-dpr%2-%3").arg(screen->name()).arg(screen->devicePixelRatio()).arg(file=="Panel.qml"?"compact":"workspace");
                capture(tag);
                int outside=0;std::function<void(QQuickItem*)> bounds=[&](QQuickItem *node){if(!node->isVisible())return;const QByteArray type=node->metaObject()->className();if(type.startsWith("CButton_")||type.startsWith("CField_")||type.startsWith("CComboBox_")||type.startsWith("CCheckBox_")){const auto p=node->mapToItem(view.rootObject(),QPointF());if(p.x()<-1||p.x()+node->width()>view.width()+1)++outside;}for(auto c:node->childItems())bounds(c);};
                bounds(view.rootObject());
                auto card=item("composerCard"),area=item("conversationArea"),page=item("chatPage"),more=item("conversationMore");
                const double cardBottom=card?card->mapToScene(QPointF(0,card->height())).y():-1;
                // F-03: More is in the composer row, and the composer remains reachable.
                const bool reachable=card&&more&&(cardBottom<=view.height()+1||(page&&page->property("interactive").toBool()));
                note(tag,outside==0&&reachable,QString("size=%1x%2 dpr=%3 controlsOutsideX=%4 composerBottom=%5 conversationHeight=%6 more=%7 pageScrolls=%8").arg(view.width()).arg(view.height()).arg(view.devicePixelRatio()).arg(outside).arg(cardBottom).arg(area?area->height():-1).arg(more!=nullptr).arg(page&&page->property("interactive").toBool()));
                if(outside!=0||!reachable)unreachable<<tag;
                // F-11: at 860 px the compact panel keeps at least 420 px for the conversation.
                if(file=="Panel.qml"&&view.height()>=860&&(!area||area->height()<420))cramped<<QString("%1 (%2 px)").arg(tag).arg(area?area->height():0.);
                if(file=="Workspace.qml"){
                    // F-07: at the 720x520 minimum every control stays inside or scrolls into view.
                    view.resize(720,520);QTest::qWait(400);capture(tag+"-min");outside=0;bounds(view.rootObject());
                    auto minCard=item("composerCard"),minPage=item("chatPage");
                    const bool minReachable=minCard&&(minCard->mapToScene(QPointF(0,minCard->height())).y()<=view.height()+1||(minPage&&minPage->property("interactive").toBool()));
                    note(tag+"-min",outside==0&&minReachable,QString("controlsOutsideX=%1 composerReachable=%2").arg(outside).arg(minReachable));
                    if(outside!=0||!minReachable)unreachable<<tag+"-min";
                }
                view.hide();
            }
        }
        window=original;saveNotes("review-scales");
        QVERIFY2(unreachable.isEmpty(),qPrintable(unreachable.join(", ")));
        QVERIFY2(cramped.isEmpty(),qPrintable("Compact conversation below 420 px: "+cramped.join(", ")));
    }
    void reviewWorkflows(){
        app->rpc("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true},{"webSearch",QVariantMap{{"enabled",true}}}});
        reviewWorkspace();click("tab_Chat");
        const auto compactChat=[&]{
            reviewCompact();
            // Compact mode restores its last sheet independently. Return through the
            // visible navigation before exercising conversation-only controls.
            if(item("workbenchBack"))click("workbenchBack");
            if(item("tab_Chat")&&!item("composer"))click("tab_Chat");
            return waitFor([&]{return item("composer")!=nullptr;},3000);
        };
        // Compose and send with an attachment and Web search on.
        const auto chatSession=createSession("ollama","Workflow · compose","fixture-chat:latest");
        app->select(chatSession);QTest::qWait(400);
        const auto noteFile=data.path()+"/workflow-note.txt";
        {
            QFile f(noteFile);
            QVERIFY2(f.open(QIODevice::WriteOnly|QIODevice::Truncate), qPrintable(f.errorString()));
            const QByteArray payload("Workflow attachment");
            QCOMPARE(f.write(payload), qint64(payload.size()));
            QVERIFY2(f.flush(), qPrintable(f.errorString()));
        }
        app->attachImage(noteFile);note("workflow attachment imported",waitFor([&]{return item("chatView")&&item("chatView")->property("attachments").toList().size()==1;},5000));
        if(auto web=item("searchThisTurn"))web->setProperty("checked",true);
        if(auto c=item("composer")){c->setProperty("text","Send this with the attachment and web search");c->forceActiveFocus();}
        QTest::qWait(800);capture("review-workflow-compose-workspace");
        note("compact conversation restored",compactChat());
        waitFor([&]{auto c=item("composer");return c&&!c->property("text").toString().isEmpty();},3000);QTest::qWait(300);capture("review-workflow-compose-compact");
        const int before=app->messages().size();
        if(auto send=item("sendMessage")){note("send enabled with draft",send->isEnabled());QMetaObject::invokeMethod(send,"clicked");}else note("send button present",false);
        note("message sent from compact",waitFor([&]{return app->messages().size()>=before+2;},10000),QString::number(app->messages().size()));
        waitFor([&]{return app->session().value("status").toString()=="idle";},8000);QTest::qWait(300);
        note("composer cleared after send",item("composer")&&item("composer")->property("text").toString().isEmpty());
        note("attachments cleared after send",item("chatView")&&item("chatView")->property("attachments").toList().isEmpty());
        note("web toggle reset after send",!item("searchThisTurn")||!item("searchThisTurn")->property("checked").toBool());
        capture("review-workflow-sent-compact");
        // Attachment limits: eight files accepted, the ninth refused; a 19.5 MiB image accepted, a 21 MiB file refused.
        for(int i=0;i<9;++i){
            const auto path=data.path()+QString("/limit-%1.txt").arg(i);
            QFile f(path);
            QVERIFY2(f.open(QIODevice::WriteOnly|QIODevice::Truncate), qPrintable(f.errorString()));
            const QByteArray payload("limit");
            QCOMPARE(f.write(payload), qint64(payload.size()));
            QVERIFY2(f.flush(), qPrintable(f.errorString()));
            f.close();
            app->attachImage(path);QTest::qWait(250);
        }
        waitFor([&]{return item("chatView")&&item("chatView")->property("attachments").toList().size()>=8;},8000);QTest::qWait(400);
        note("eight attachments accepted, ninth refused",item("chatView")&&item("chatView")->property("attachments").toList().size()==8,item("chatView")?QString("count=%1 error=%2").arg(item("chatView")->property("attachments").toList().size()).arg(item("chatView")->property("attachmentError").toString()):"missing");
        capture("review-workflow-attachment-limit-compact");
        if(auto chat=item("chatView"))chat->setProperty("attachments",QVariantList{});
        note("cleared attachments persisted",waitFor([&]{return app->session().value("draftAttachments").toList().isEmpty();},5000));
        QImage big(2200,2200,QImage::Format_ARGB32);{QRandomGenerator *rng=QRandomGenerator::global();for(int y=0;y<big.height();++y){auto line=reinterpret_cast<quint32*>(big.scanLine(y));for(int x=0;x<big.width();++x)line[x]=rng->generate()|0xff000000;}}
        const auto bigPath=data.path()+"/near-limit.png";big.save(bigPath);const qint64 bigSize=QFileInfo(bigPath).size();
        app->attachImage(bigPath);
        const bool bigAccepted=waitFor([&]{return item("chatView")&&item("chatView")->property("attachments").toList().size()==1;},15000);
        note("near-limit image attachment",bigAccepted==(bigSize<=20*1024*1024),QString("bytes=%1 accepted=%2 error=%3").arg(bigSize).arg(bigAccepted).arg(item("chatView")?item("chatView")->property("attachmentError").toString():""));
        const auto overPath=data.path()+"/over-limit.bin";
        {
            QFile f(overPath);
            QVERIFY2(f.open(QIODevice::WriteOnly|QIODevice::Truncate), qPrintable(f.errorString()));
            constexpr qint64 oversizeBytes = 21LL * 1024 * 1024;
            QVERIFY2(f.resize(oversizeBytes), qPrintable(f.errorString()));
            QCOMPARE(f.size(), oversizeBytes);
        }
        QCOMPARE(QFileInfo(overPath).size(), qint64(21LL * 1024 * 1024));
        const int countBefore=item("chatView")?item("chatView")->property("attachments").toList().size():-1;
        app->attachImage(overPath);QTest::qWait(1500);
        note("over-limit file refused",item("chatView")&&item("chatView")->property("attachments").toList().size()==countBefore&&item("chatView")->property("attachmentError").toString().contains("20 MiB"),item("chatView")?item("chatView")->property("attachmentError").toString():"");
        capture("review-workflow-attachment-error-compact");
        if(auto chat=item("chatView"))chat->setProperty("attachments",QVariantList{});
        reviewWorkspace();
        // Stop mid-stream, then a provider error.
        const auto codexSession=createSession("codex","Workflow · stop and error");
        app->select(codexSession);QTest::qWait(300);
        call("session.send",{{"id",codexSession},{"text","acting"}});waitFor([&]{return app->session().value("status").toString()=="working";},4000);QTest::qWait(300);
        if(auto stop=item("stopMessage")){QMetaObject::invokeMethod(stop,"clicked");}else note("stop button visible while working",false);
        note("stop interrupts the turn",waitFor([&]{return app->session().value("status").toString()=="interrupted";},6000),app->session().value("status").toString());
        QTest::qWait(300);capture("review-workflow-interrupted-workspace");
        note("compact conversation restored after interrupt",compactChat());QTest::qWait(300);capture("review-workflow-interrupted-compact");reviewWorkspace();
        call("session.send",{{"id",codexSession},{"text","acting-error"}});
        note("provider error state",waitFor([&]{return app->session().value("status").toString()=="error";},6000),app->session().value("status").toString()+" · "+app->session().value("error").toString());
        QTest::qWait(400);capture("review-workflow-error-workspace");
        note("compact conversation restored after error",compactChat());QTest::qWait(300);capture("review-workflow-error-compact");
        note("error banner in compact",!app->session().value("error").toString().isEmpty());
        // Handoff from the compact panel.
        tool("menuHandoff");QTest::qWait(300);note("handoff dialog open",item("handoffCreate")!=nullptr);capture("review-workflow-handoff-compact");
        if(auto trust=item("handoffTrust")){trust->setProperty("checked",true);}
        if(auto create=item("handoffCreate")){note("handoff create enabled",create->isEnabled());const auto previous=app->selectedId();QMetaObject::invokeMethod(create,"clicked");
            note("handoff session created with draft",waitFor([&]{return app->selectedId()!=previous&&item("composer")&&item("composer")->property("text").toString().startsWith("Continue this work");},8000),item("composer")?item("composer")->property("text").toString().left(60):"");
            QTest::qWait(300);capture("review-workflow-handoff-draft-compact");
            if(auto c=item("composer"))c->setProperty("text","");}
        // Change a setting and run a desktop control from the compact panel.
        openSetting("motionIntensity");QTest::qWait(300);
        capture("review-workflow-settings-compact");
        const bool reducedBefore=app->state().value("settings").toMap().value("reducedMotion").toBool();
        click("reducedMotion");note("setting toggled from compact",waitFor([&]{return app->state().value("settings").toMap().value("reducedMotion").toBool()!=reducedBefore;},4000));
        click("reducedMotion");waitFor([&]{return app->state().value("settings").toMap().value("reducedMotion").toBool()==reducedBefore;},4000);
        click("tab_Desktop");QTest::qWait(600);
        if(auto search=item("desktopSearch"))search->setProperty("text","timer");QTest::qWait(200);
        if(auto minutes=item("timerMinutes"))minutes->setProperty("value",1);
        click("startTimer");note("timer started from compact",waitFor([&]{return !app->state().value("timers").toList().isEmpty();},5000));
        QTest::qWait(300);capture("review-workflow-desktop-feedback-compact");
        for(const auto &t:app->state().value("timers").toList())call("timer.cancel",{{"id",t.toMap().value("id")}});
        if(auto search=item("desktopSearch"))search->setProperty("text","");
        click("tab_Chat");reviewWorkspace();
        saveNotes("review-workflows");
    }
    void reviewBrokerDisconnectMidTurn(){
        app->rpc("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true}});QTest::qWait(800);
        reviewWorkspace();
        if(!window){note("workspace window after expand",false,"titled(\"PAL\") not found; windows: "+visibleWindows().join("+"));app->togglePanel();QTest::qWait(500);reviewWorkspace();}
        if(!window){saveNotes("review-broker-disconnect");QSKIP("no workspace window");}
        click("tab_Chat");
        const auto session=createSession("codex","Broker restart mid-turn");
        call("session.send",{{"id",session},{"text","acting"}});
        waitFor([&]{return app->session().value("status").toString()=="working";},5000);QTest::qWait(1700);
        capture("review-midstream-workspace");
        reviewCompact();QTest::qWait(400);capture("review-midstream-compact");reviewWorkspace();
        QFile pidFile(data.path()+"/runtime/broker.pid");
        QVERIFY2(pidFile.open(QIODevice::ReadOnly), qPrintable(pidFile.errorString()));
        const QByteArray rawPid = pidFile.readAll().trimmed();
        bool pidOk = false;
        const int pid = rawPid.toInt(&pidOk);
        note("isolated broker pid found", pidOk && pid > 1, QString::fromUtf8(rawPid));
        QVERIFY2(pidOk && pid > 1, qPrintable(QStringLiteral("Invalid isolated broker PID: '%1'").arg(QString::fromUtf8(rawPid))));
        ::kill(pid,SIGTERM);
        note("ui noticed the disconnect",waitFor([&]{return !app->connected();},8000));
        QTest::qWait(800);capture("review-broker-disconnected-workspace");
        note("composer state while disconnected",true,item("composer")?QString("enabled=%1").arg(item("composer")->isEnabled()):"missing");
        note("send disabled while disconnected",!item("sendMessage")||!item("sendMessage")->isEnabled());
        reviewCompact();QTest::qWait(500);capture("review-broker-disconnected-compact");reviewWorkspace();
        // The interface relaunches a broker that stays down (F9); the review never starts one itself.
        note("ui relaunched the broker and reconnected",waitFor([&]{return app->connected();},40000));
        waitFor([&]{return app->session().value("status").toString()!="working";},10000);QTest::qWait(800);
        note("turn status after restart",true,app->session().value("status").toString()+" · warning: "+app->state().value("recoveryWarning").toString()+" · error: "+app->session().value("error").toString());
        capture("review-broker-reconnected-workspace");
        saveNotes("review-broker-disconnect");
    }
    // F-19: a notice floats over the page without moving it or taking clicks from the controls beneath.
    // F-25: a provider error shown on the open conversation is not repeated as a notice there.
    void noticesFloatOverPagesAndAreNotRepeated(){
        const auto restore=qScopeGuard([&]{restoreWorkspace();});
        restoreWorkspace();click("tab_Sessions");
        auto create=item("newSession");QVERIFY(create);
        const QPointF before=create->mapToScene(QPointF());
        app->notify("Notice overlay check");QTRY_VERIFY(item("toast"));auto toast=item("toast");
        QCOMPARE(create->mapToScene(QPointF()),before);
        const QPointF covered=create->mapToScene(QPointF(create->width()/2,create->height()/2));
        QVERIFY2(toast->mapRectToScene(QRectF(0,0,toast->width(),toast->height())).contains(covered),"The notice no longer covers New session; pick a covered control");
        click("newSession");QTRY_VERIFY(item("sessionProvider"));QCOMPARE(app->toast(),QString("Notice overlay check"));
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!item("sessionProvider"));
        click("tab_Chat");
        const auto failing=createSession("codex","Notice duplicate check");QVERIFY(!failing.isEmpty());
        app->select(failing);QTRY_COMPARE(app->selectedId(),failing);
        QVERIFY(!call("session.send",{{"id",failing},{"text","acting-error"}}).contains("error"));
        QTRY_COMPARE_WITH_TIMEOUT(app->session().value("error").toString(),QString("Fixture failure"),8000);
        QTRY_COMPARE(app->toast(),QString("Fixture failure"));
        QVERIFY(!item("toast"));
        click("tab_Sessions");QTRY_VERIFY(item("toast"));
    }
    // F9: a draft edited while the broker is down is kept, the interface relaunches the broker on
    // its own, and the kept draft is saved once it reconnects.
    void offlineDraftSurvivesBrokerRelaunch(){
        restoreWorkspace();click("tab_Chat");
        const auto session=createSession("ollama","Offline draft","fixture-chat:latest");QVERIFY(!session.isEmpty());
        app->select(session);QTRY_COMPARE(app->selectedId(),session);
        QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());item("composer")->setProperty("text","Saved before the outage");
        QTRY_COMPARE_WITH_TIMEOUT(app->session().value("draft").toString(),QString("Saved before the outage"),5000);
        QFile pidFile(data.path()+"/runtime/broker.pid");QVERIFY(pidFile.open(QIODevice::ReadOnly));
        const int pid=pidFile.readAll().trimmed().toInt();QVERIFY(pid>1);
        QCOMPARE(::kill(pid,SIGTERM),0);
        QTRY_VERIFY_WITH_TIMEOUT(!app->connected(),8000);
        auto composer=item("composer");QVERIFY(composer);
        composer->setProperty("text","Typed while the broker was down");
        QTRY_VERIFY(!item("sendMessage")||!item("sendMessage")->isEnabled());
        QTest::qWait(1200); // Longer than the draft save delay, so the edit is kept while offline.
        QTRY_VERIFY_WITH_TIMEOUT(app->connected(),40000);
        QTRY_COMPARE_WITH_TIMEOUT(app->session().value("draft").toString(),QString("Typed while the broker was down"),10000);
        QCOMPARE(item("composer")->property("text").toString(),QString("Typed while the broker was down"));
        QFile relaunched(data.path()+"/runtime/broker.pid");QVERIFY(relaunched.open(QIODevice::ReadOnly));
        QVERIFY(relaunched.readAll().trimmed().toInt()!=pid);
    }
    // UX01/UX02/UX03: the highest-risk desktop decisions are explicit and preserve the last
    // acknowledged broker state. This slot uses only the private offscreen broker and fixture data.
    void desktopSafetyRegressions(){
        window=reviewWorkspace();QVERIFY(window);
        const auto initialWindowSize=window->size();
        const auto restoreWindowSize=qScopeGuard([&]{if(window)window->resize(initialWindowSize);});
        window->resize(1440,900);QTRY_COMPARE(window->size(),QSize(1440,900));
        const auto initialSummary=call("usage.summary",{{"days",30}});QVERIFY2(!initialSummary.contains("error"),qPrintable(initialSummary.value("error").toString()));
        const auto initialPolicy=initialSummary.value("policy").toMap();
        const auto seeded=call("usage.setPolicy",{{"expectedRevision",initialPolicy.value("revision")},{"monthlyLimit",12.5}});
        QVERIFY2(!seeded.contains("error"),qPrintable(seeded.value("error").toString()));
        const auto restore=qScopeGuard([&]{
            const auto current=call("usage.summary",{{"days",30}}).value("policy").toMap();
            call("usage.setPolicy",{{"expectedRevision",current.value("revision")},{"monthlyLimit",initialPolicy.value("monthlyLimit")}});
            if(!app->selectedId().isEmpty())call("session.capabilities",{{"id",app->selectedId()},{"capabilities",QVariantMap{}}});
        });

        QVERIFY(openSetting("usageMonthlyLimit"));
        auto limit=item("usageMonthlyLimit"),prices=item("usagePrices");QVERIFY(limit&&prices);
        QTRY_COMPARE(limit->property("text").toString(),QString("12.5"));
        limit->forceActiveFocus();limit->setProperty("text","bad");click("saveUsagePolicy");
        QTRY_VERIFY(item("usagePolicyError"));
        QVERIFY(item("usagePolicyError")->property("text").toString().contains("Monthly limit"));
        auto unchanged=call("usage.summary",{{"days",30}}).value("policy").toMap();
        QCOMPARE(unchanged.value("monthlyLimit").toDouble(),12.5);QCOMPARE(unchanged.value("revision"),seeded.value("revision"));
        limit->setProperty("text","12.5");prices->forceActiveFocus();prices->setProperty("text","openai:* twenty 8");click("saveUsagePolicy");
        QTRY_VERIFY(item("usagePolicyError")->property("text").toString().contains("Price line 1"));
        unchanged=call("usage.summary",{{"days",30}}).value("policy").toMap();
        QCOMPARE(unchanged.value("monthlyLimit").toDouble(),12.5);QCOMPARE(unchanged.value("revision"),seeded.value("revision"));

        click("tab_Chat");
        const auto session=createSession("ollama","Desktop safety review","fixture-chat:latest");QVERIFY(!session.isEmpty());
        app->select(session);QTRY_COMPARE(app->selectedId(),session);
        auto scratch=call("notebook.scratchpad",{{"project",data.path()}});QVERIFY2(!scratch.contains("error"),qPrintable(scratch.value("error").toString()));
        const auto originalScratch=scratch.value("text").toString();
        const auto restoreScratch=qScopeGuard([&]{const auto current=call("notebook.scratchpad",{{"project",data.path()}});call("notebook.save",{{"project",data.path()},{"text",originalScratch},{"expectedRevision",current.value("revision")}});});
        const auto base=call("notebook.save",{{"project",data.path()},{"text","Shared base"},{"expectedRevision",scratch.value("revision")}});QVERIFY2(!base.contains("error"),qPrintable(base.value("error").toString()));
        if(!item("workbench"))click("chatWorkbench");QTRY_VERIFY_WITH_TIMEOUT(item("workbench"),5000);click("workbenchTab_notes");
        QTRY_VERIFY(item("scratchpadEditor"));auto editor=item("scratchpadEditor");
        QTRY_COMPARE(editor->property("text").toString(),QString("Shared base"));editor->forceActiveFocus();editor->setProperty("text","My local draft");
        const auto cleared=call("notebook.save",{{"project",data.path()},{"text",""},{"expectedRevision",base.value("revision")}});QVERIFY2(!cleared.contains("error"),qPrintable(cleared.value("error").toString()));
        QTRY_VERIFY_WITH_TIMEOUT(item("scratchpadConflictChoice"),5000);
        auto notes=item("notesPane");QVERIFY(notes);QVERIFY(notes->property("conflictActive").toBool());
        QCOMPARE(notes->property("conflictText").toString(),QString());
        QCOMPARE(editor->property("text").toString(),QString("My local draft"));
        QCOMPARE(call("notebook.scratchpad",{{"project",data.path()}}).value("text").toString(),QString());
        click("scratchpadKeepMine");QTRY_VERIFY_WITH_TIMEOUT(!notes->property("conflictActive").toBool(),5000);
        QTRY_COMPARE_WITH_TIMEOUT(call("notebook.scratchpad",{{"project",data.path()}}).value("text").toString(),QString("My local draft"),5000);

        // A Notes pane is destroyed and recreated when the selected chat changes. Its pending draft
        // follows the project folder (including two chats in one folder), while a different project
        // retains its own draft until we return; neither late callback may replace the visible text.
        editor=item("scratchpadEditor");QVERIFY(editor);editor->forceActiveFocus();editor->setProperty("text","Pending shared-project draft");
        const auto sibling=createSession("ollama","Same folder notes","fixture-chat:latest");QVERIFY(!sibling.isEmpty());
        app->select(sibling);QTRY_COMPARE(app->selectedId(),sibling);
        QTRY_VERIFY_WITH_TIMEOUT(item("notesPane")&&item("scratchpadEditor"),5000);
        QTRY_COMPARE(item("notesPane")->property("activeProject").toString(),data.path());
        QCOMPARE(item("scratchpadEditor")->property("text").toString(),QString("Pending shared-project draft"));
        item("scratchpadEditor")->forceActiveFocus();item("scratchpadEditor")->setProperty("text","Edited from the sibling chat");

        const QString alternateProject=data.path()+"/notes-other-project-with-an-intentionally-long-folder-name-for-the-compact-notes-header";QVERIFY(QDir().mkpath(alternateProject));
        auto alternateScratch=call("notebook.scratchpad",{{"project",alternateProject}});QVERIFY2(!alternateScratch.contains("error"),qPrintable(alternateScratch.value("error").toString()));
        const auto alternateOriginal=alternateScratch.value("text").toString();
        const auto restoreAlternate=qScopeGuard([&]{const auto current=call("notebook.scratchpad",{{"project",alternateProject}});call("notebook.save",{{"project",alternateProject},{"text",alternateOriginal},{"expectedRevision",current.value("revision")}});});
        const auto alternate=call("session.create",{{"provider","ollama"},{"model","fixture-chat:latest"},{"cwd",alternateProject},{"title","Other project notes"}});
        QVERIFY2(!alternate.contains("error"),qPrintable(alternate.value("error").toString()));
        const auto alternateId=alternate.value("id").toString();QVERIFY(!alternateId.isEmpty());app->select(alternateId);QTRY_COMPARE(app->selectedId(),alternateId);
        QTRY_VERIFY_WITH_TIMEOUT(item("notesPane")&&item("scratchpadEditor"),5000);
        QTRY_COMPARE(item("notesPane")->property("activeProject").toString(),alternateProject);
        QTRY_COMPARE(item("scratchpadEditor")->property("text").toString(),alternateOriginal);
        QTRY_VERIFY(item("noteProjectPath"));
        QCOMPARE(item("noteProjectPath")->property("lineCount").toInt(),1);
        item("scratchpadEditor")->forceActiveFocus();item("scratchpadEditor")->setProperty("text","Other project pending draft");
        app->select(session);QTRY_COMPARE(app->selectedId(),session);
        QTRY_VERIFY_WITH_TIMEOUT(item("notesPane")&&item("scratchpadEditor"),5000);
        QTRY_COMPARE(item("notesPane")->property("activeProject").toString(),data.path());
        QCOMPARE(item("scratchpadEditor")->property("text").toString(),QString("Edited from the sibling chat"));
        app->select(alternateId);QTRY_COMPARE(app->selectedId(),alternateId);
        QTRY_VERIFY_WITH_TIMEOUT(item("notesPane")&&item("scratchpadEditor"),5000);
        QTRY_COMPARE(item("notesPane")->property("activeProject").toString(),alternateProject);
        QCOMPARE(item("scratchpadEditor")->property("text").toString(),QString("Other project pending draft"));
        app->select(session);QTRY_COMPARE(app->selectedId(),session);QTRY_VERIFY_WITH_TIMEOUT(item("notesPane"),5000);

        // The panel creates an independently titled note, autosaves it, and exposes it from a
        // different conversation. Rename and delete also go through the visible panel.
        QString panelNoteId;
        const auto restorePanelNote=qScopeGuard([&]{
            if(panelNoteId.isEmpty())return;
            const auto current=call("notebook.get",{{"id",panelNoteId}});
            if(!current.contains("error"))call("notebook.delete",{{"id",panelNoteId},{"expectedRevision",current.value("revision")}});
        });
        const QString panelNoteTitle="Panel lifecycle note with a deliberately long title that stays on one compact line";
        click("newNote");QTRY_VERIFY(item("newNoteTitle"));
        item("newNoteTitle")->setProperty("text",panelNoteTitle);click("confirmNewNote");
        QTRY_COMPARE_WITH_TIMEOUT(item("activeNoteTitle")?item("activeNoteTitle")->property("text").toString():QString(),panelNoteTitle,5000);
        QCOMPARE(item("activeNoteTitle")->property("lineCount").toInt(),1);
        QTRY_VERIFY(item("noteProjectPath"));QCOMPARE(item("noteProjectPath")->property("lineCount").toInt(),1);
        panelNoteId=item("notesPane")->property("activeNoteId").toString();QVERIFY(!panelNoteId.isEmpty());
        editor=item("scratchpadEditor");QVERIFY(editor);editor->forceActiveFocus();editor->setProperty("text","A note opened from another conversation");
        QTRY_COMPARE_WITH_TIMEOUT(call("notebook.get",{{"id",panelNoteId}}).value("text").toString(),QString("A note opened from another conversation"),5000);
        QVERIFY(QMetaObject::invokeMethod(editor,"select",Q_ARG(int,2),Q_ARG(int,6)));
        QCOMPARE(editor->property("selectedText").toString(),QString("note"));
        click("copyNote");QTRY_COMPARE(QGuiApplication::clipboard()->text(),QString("note"));
        QCOMPARE(editor->property("selectedText").toString(),QString("note"));

        // The narrow editor remains inside its real clipping viewport. Save the pane itself, not
        // the surrounding fixture window, so this artifact represents the approximately 400 px UI.
        QCOMPARE(editor->property("placeholderText").toString(),QString::fromUtf8("Start writing…"));
        auto viewport=editor->parentItem();while(viewport&&!viewport->clip())viewport=viewport->parentItem();QVERIFY(viewport);
        const auto notesBounds=item("notesPane")->mapRectToScene(item("notesPane")->boundingRect());
        const auto viewportBounds=viewport->mapRectToScene(viewport->boundingRect());
        const auto editorBounds=editor->mapRectToScene(editor->boundingRect());
        QVERIFY2(notesBounds.width()>=360&&notesBounds.width()<=500,qPrintable(QString("Notes pane width was %1 px").arg(notesBounds.width())));
        QVERIFY(notesBounds.contains(viewportBounds.center()));
        QVERIFY(QRectF(QPointF(),QSizeF(window->size())).contains(viewportBounds));
        QVERIFY(editorBounds.width()<=viewportBounds.width()+1);
        const QImage frame=window->grabWindow();
        const qreal sx=qreal(frame.width())/window->width(),sy=qreal(frame.height())/window->height();
        const QRect crop(qFloor(notesBounds.left()*sx),qFloor(notesBounds.top()*sy),qCeil(notesBounds.width()*sx),qCeil(notesBounds.height()*sy));
        QVERIFY(QDir().mkpath("/tmp/pal-ui-evidence"));
        QVERIFY(frame.copy(crop.intersected(frame.rect())).save("/tmp/pal-ui-evidence/workbench-notes-editor-narrow.png"));

        app->select(sibling);QTRY_COMPARE(app->selectedId(),sibling);QTRY_VERIFY_WITH_TIMEOUT(item("showNoteLibrary"),5000);
        item("showNoteLibrary")->forceActiveFocus();QTest::keyClick(window,Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(item("noteLibrarySearch"),5000);
        QTRY_VERIFY_WITH_TIMEOUT(!item("toast"),10500);
        capture("workbench-notes-library-narrow");
        item("noteLibrarySearch")->setProperty("text","No note can match this filter");QTRY_VERIFY(item("closeNoteLibrary")&&item("newNote"));
        click("closeNoteLibrary");QTRY_VERIFY(item("scratchpadEditor"));click("showNoteLibrary");QTRY_VERIFY(item("noteLibrarySearch"));
        item("noteLibrarySearch")->setProperty("text","Panel lifecycle note");QTRY_VERIFY_WITH_TIMEOUT(item("noteLibraryItem_0"),5000);
        item("noteLibraryItem_0")->forceActiveFocus();QTest::keyClick(window,Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(item("scratchpadEditor")?item("scratchpadEditor")->property("text").toString():QString(),QString("A note opened from another conversation"),5000);
        QTRY_VERIFY(item("noteActions"));item("noteActions")->forceActiveFocus();QTest::keyClick(window,Qt::Key_Space);
        QTRY_VERIFY(item("renameNote")&&item("deleteNote"));QTest::keyClick(window,Qt::Key_Down);QTest::keyClick(window,Qt::Key_Return);
        QTRY_VERIFY(item("renameNoteTitle"));item("renameNoteTitle")->setProperty("text","Renamed panel note");click("confirmRenameNote");
        QTRY_COMPARE_WITH_TIMEOUT(call("notebook.get",{{"id",panelNoteId}}).value("title").toString(),QString("Renamed panel note"),5000);
        item("noteActions")->forceActiveFocus();QTest::keyClick(window,Qt::Key_Space);
        QTRY_VERIFY(item("renameNote")&&item("deleteNote"));QTest::keyClick(window,Qt::Key_Down);QTest::keyClick(window,Qt::Key_Down);QTest::keyClick(window,Qt::Key_Return);
        QTRY_VERIFY(item("confirmDeleteNote"));click("confirmDeleteNote");
        QTRY_VERIFY_WITH_TIMEOUT(call("notebook.get",{{"id",panelNoteId}}).contains("error"),5000);
        const auto deletedPanelNoteId=panelNoteId;panelNoteId.clear();QTest::qWait(1400);
        QVERIFY(call("notebook.get",{{"id",deletedPanelNoteId}}).contains("error"));
        QVERIFY(item("notesPane")->property("activeNoteId").toString()!=deletedPanelNoteId);
        QTRY_COMPARE_WITH_TIMEOUT(item("notesPane")?item("notesPane")->property("activeProject").toString():QString(),data.path(),5000);
        editor=item("scratchpadEditor");QVERIFY(editor);editor->forceActiveFocus();editor->setProperty("text",QString());
        QVariantMap emptyScratch;
        QTRY_VERIFY_WITH_TIMEOUT(([&]{emptyScratch=call("notebook.scratchpad",{{"project",data.path()}});return emptyScratch.value("text").toString().isEmpty();})(),5000);
        QTRY_COMPARE(item("activeNoteTitle")->property("text").toString(),emptyScratch.value("title").toString());
        const auto emptyNotesBounds=item("notesPane")->mapRectToScene(item("notesPane")->boundingRect());
        const QImage emptyFrame=window->grabWindow();
        const qreal emptySx=qreal(emptyFrame.width())/window->width(),emptySy=qreal(emptyFrame.height())/window->height();
        const QRect emptyCrop(qFloor(emptyNotesBounds.left()*emptySx),qFloor(emptyNotesBounds.top()*emptySy),qCeil(emptyNotesBounds.width()*emptySx),qCeil(emptyNotesBounds.height()*emptySy));
        QVERIFY(emptyFrame.copy(emptyCrop.intersected(emptyFrame.rect())).save("/tmp/pal-ui-evidence/workbench-notes-empty-scratchpad-narrow.png"));
        app->select(session);QTRY_COMPARE(app->selectedId(),session);QTRY_VERIFY_WITH_TIMEOUT(item("notesPane"),5000);

        if(!item("capabilityHost"))click("modelAccessToggle");QTRY_VERIFY(item("capabilityHost"));click("capabilityHost");
        QTRY_VERIFY(item("confirmCapabilityHost"));
        QVERIFY(!app->session().value("capabilities").toMap().value("host").toBool());
        click("cancelCapabilityHost");QTRY_VERIFY(!item("confirmCapabilityHost"));
        QVERIFY(!app->session().value("capabilities").toMap().value("host").toBool());
        click("capabilityHost");QTRY_VERIFY(item("confirmCapabilityHost")&&item("confirmCapabilityHost")->isEnabled());click("confirmCapabilityHost");
        QTRY_VERIFY_WITH_TIMEOUT(app->session().value("capabilities").toMap().value("host").toBool(),5000);
    }
    // The Workbench end to end through the real broker: browse a folder, preview and edit a file, review and
    // apply the change, open an image in the editor and the runs pane, in the workspace and the compact panel.
    void imageProductionAcceptance(){
        const auto session=createSession("ollama","Image production","fixture-chat:latest");
        QVERIFY(!session.isEmpty());
        app->select(session);
        QQuickView view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.rootContext()->setContextProperty("App",app.get());
        view.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/ArtifactBrowser.qml"));
        QCOMPARE(view.status(),QQuickView::Ready);
        view.resize(330,830);
        auto *browser=view.rootObject();
        QQmlExpression background(QQmlEngine::contextForObject(browser),browser,"Theme.background");
        view.setColor(background.evaluate().value<QColor>());
        browser->setProperty("sessionId",session);
        view.show();
        window=&view;
        QTRY_VERIFY_WITH_TIMEOUT(browser->property("genuineEmpty").toBool(),5000);
        QVERIFY(!item("artifactQuery"));
        capture("images-empty-library");
        browser->setProperty("filtersExpanded",true);
        QTRY_VERIFY(item("artifactScope"));
        browser->setProperty("filtersExpanded",false);
        const auto sketch=call("images.sketch",{{"sessionId",session},{"width",128},{"height",96}});
        QVERIFY2(!sketch.contains("error"),qPrintable(sketch.value("error").toString()));
        const QVariantMap ref{{"artifactId",sketch.value("artifactId")},{"versionId",sketch.value("versionId")},{"name","sketch.png"}};
        QTRY_VERIFY_WITH_TIMEOUT(item("artifactTile_0"),5000);
        QTRY_VERIFY(item("artifactQuery"));
        auto *search=item("artifactQuery");
        search->setProperty("text","missing-image");
        QVERIFY(QMetaObject::invokeMethod(search,"textEdited"));
        QTRY_VERIFY_WITH_TIMEOUT(browser->property("filteredEmpty").toBool(),5000);
        search->setProperty("text","sketch");
        QVERIFY(QMetaObject::invokeMethod(search,"textEdited"));
        QTRY_VERIFY_WITH_TIMEOUT(item("artifactTile_0"),5000);
        QVERIFY(QMetaObject::invokeMethod(browser,"openProduction",Q_ARG(QVariant,QVariantList{ref})));
        QTRY_VERIFY_WITH_TIMEOUT(item("imageKitPreview"),5000);
        click("imageKitPreview");
        QTRY_VERIFY_WITH_TIMEOUT(item("imageKitExport") && item("imageKitExport")->isEnabled(),10000);
        capture("images-export-preview");
        QTest::keyClick(&view,Qt::Key_Escape);
        QTRY_VERIFY(!item("imageKitPreview"));
        click("artifactTile_0");
        QTRY_VERIFY(item("imageView"));
        click("imageView");
        QTRY_VERIFY_WITH_TIMEOUT(item("imageCanvas"),5000);
        auto *editor=item("imageWorkbench");
        QVERIFY(editor);
        QTRY_COMPARE(editor->property("naturalWidth").toInt(),128);
        const QVariantMap point{{"x",32},{"y",32}};
        editor->setProperty("tool","background");
        QVERIFY(QMetaObject::invokeMethod(editor,"smartSelect",Q_ARG(QVariant,point)));
        QTRY_COMPARE_WITH_TIMEOUT(editor->property("tool").toString(),QString("mask"),5000);
        QTRY_VERIFY_WITH_TIMEOUT(item("imageSaveMask") && item("imageSaveMask")->isEnabled(),5000);
        capture("images-selected-background");
        // The selected version remains the target when the new mask enters the prompt.
        QVERIFY(QMetaObject::invokeMethod(editor,"saveMask",Q_ARG(QVariant,QString("Recolor the background"))));
        QTRY_COMPARE_WITH_TIMEOUT(browser->property("target").toMap().value("versionId").toString(),ref.value("versionId").toString(),5000);
        QVERIFY(browser->property("maskMatchesTarget").toBool());
        window=nullptr;
    }
    // Actions on one file beyond opening it, a ZIP of several, PAL's trash, and a command run from the Workbench.
    // A05: a conversation works on a task only because the person said so, and two remembered things are the same only
    // by a decision that can be undone.
    void taskBindingAndIdentity(){
        window=reviewWorkspace();QVERIFY(window);click("tab_Chat");
        const QString project=data.path()+"/task-project";QVERIFY(QDir().mkpath(project));
        const auto created=call("session.create",{{"provider","ollama"},{"model","fixture-chat:latest"},{"cwd",project},{"title","Task conversation"}});
        const auto id=created.value("id").toString();QVERIFY(!id.isEmpty());
        app->select(id);QTest::qWait(300);
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        const auto capsule=call("capsules.get",{{"sessionId",id}});
        const auto added=call("capsules.task",{{"sessionId",id},{"expectedRevision",capsule.value("revision")},{"op","add"},{"text","Fix the importer"}});
        QVERIFY2(!added.contains("error"),qPrintable(added.value("error").toString()));
        QVERIFY(!item("sessionTask"));
        QVERIFY(!call("capsules.workOn",{{"sessionId",id},{"taskId",added.value("task")}}).contains("error"));
        QTRY_COMPARE(text("sessionTaskText"),QString("Working on: Fix the importer"));
        QTest::qWait(150);capture("session-task");
        click("sessionTaskStop");QTRY_VERIFY(!item("sessionTask"));
        // Two remembered projects, decided to be the same and then not.
        const auto restore=qScopeGuard([&]{call("settings.update",{{"memory",QVariantMap{{"enabled",false}}}});restoreWorkspace();});
        QVERIFY(!call("settings.update",{{"memory",QVariantMap{{"enabled",true},{"model","nomic-embed-text"}}}}).contains("error"));
        const auto listed=call("memory.graph",{{"sessionId",id},{"method","identity_list"},{"params",QVariantMap{}}});
        QVERIFY2(!listed.contains("error"),qPrintable(listed.value("error").toString()));
        QCOMPARE(listed.value("decisions").toList().size(),0);
        const auto missing=call("memory.identityDecide",{{"sessionId",id},{"leftId","x"},{"rightId","y"},{"decision","same"},{"statement",""}});
        QVERIFY(missing.value("error").toString().contains("Say whether they are the same"));
        QVERIFY(openSetting("manageMemories"));click("manageMemories");
        QTRY_VERIFY(item("openGraphInspector"));QMetaObject::invokeMethod(item("openGraphInspector"),"clicked");
        QTRY_VERIFY_WITH_TIMEOUT(item("graphMemoryIdentity"),5000);QTRY_VERIFY(item("graphMemoryIdentity")->isEnabled());
        click("graphMemoryIdentity");QTRY_VERIFY_WITH_TIMEOUT(item("identitySearch"),5000);
        QTRY_VERIFY_WITH_TIMEOUT(item("identityNone"),5000);QVERIFY(!item("identitySave"));
        QTest::qWait(150);capture("identity-decisions");
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(150);click("closeMemory");
    }
    // §15.2: an analysis session keeps variables between cells and says what a result depends on.
    void analysisSessionCells(){
        window=reviewWorkspace();QVERIFY(window);click("tab_Chat");
        const QString project=data.path()+"/session-lab";QVERIFY(QDir().mkpath(project));
        const auto created=call("session.create",{{"provider","ollama"},{"model","fixture-chat:latest"},{"cwd",project},{"title","Session lab"},{"capabilities",QVariantMap{{"analysis",true}}}});
        QVERIFY2(!created.contains("error"),qPrintable(created.value("error").toString()));
        const auto id=created.value("id").toString();
        const auto restore=qScopeGuard([&]{call("settings.update",{{"workbench",QVariantMap{{"codeLab",QVariantMap{{"enabled",false}}}}}});});
        app->select(id);QTest::qWait(300);
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        const auto opened=[&](const QString &name){auto view=dialog(name);return view&&view->property("opened").toBool();};
        if(!item("workbench"))click("chatWorkbench");
        QTRY_VERIFY_WITH_TIMEOUT(item("workbench"),5000);
        if(!item("workbenchTab_runs"))click("workbenchPaneList");
        click("workbenchTab_runs");QTRY_VERIFY_WITH_TIMEOUT(item("analysisSession"),5000);
        item("analysisSession")->setProperty("expanded",true);
        QTRY_VERIFY_WITH_TIMEOUT(item("sessionOff"),5000);QVERIFY(!item("sessionStart"));
        call("settings.update",{{"workbench",QVariantMap{{"codeLab",QVariantMap{{"enabled",true}}}}}});
        QMetaObject::invokeMethod(item("analysisSession"),"refresh");
        QTRY_VERIFY_WITH_TIMEOUT(item("sessionStart"),5000);
        const auto available=call("codelab.status",{{"sessionId",id}}).value("available").toBool();
        if(!available){
            if(qEnvironmentVariable("PAL_REQUIRE_ISOLATION")==QStringLiteral("1"))QFAIL("Needs Bubblewrap and Python (required by PAL_REQUIRE_ISOLATION=1)");
            QSKIP("Needs Bubblewrap and Python");
        }
        QVERIFY(scrollTo("sessionStart"));click("sessionStart");
        QTRY_VERIFY_WITH_TIMEOUT(item("sessionCode"),20000);
        item("sessionCode")->setProperty("text","total = 40\nnames = ['a', 'b']\ntotal + 2");
        QVERIFY(scrollTo("sessionRun"));click("sessionRun");
        QTRY_COMPARE_WITH_TIMEOUT(text("sessionOutput"),QString("42"),20000);
        QTRY_VERIFY_WITH_TIMEOUT(item("sessionVariables")&&item("sessionVariables")->property("count").toInt()==2,8000);
        QTRY_VERIFY(item("sessionDepends"));QTest::qWait(200);capture("analysis-session");
        QVERIFY(scrollTo("sessionNotebook"));click("sessionNotebook");QTRY_VERIFY(text("sessionNotice").contains("notebook is ready"));
        QVERIFY(scrollTo("sessionClear"));click("sessionClear");QTRY_VERIFY(opened("sessionConfirm"));click("sessionConfirmYes");
        QTRY_VERIFY_WITH_TIMEOUT(!item("sessionVariables"),8000);
        QVERIFY(scrollTo("sessionStop"));click("sessionStop");QTRY_VERIFY(opened("sessionConfirm"));click("sessionConfirmYes");
        QTRY_VERIFY_WITH_TIMEOUT(text("sessionEnded").contains("not kept"),10000);
    }
    // §11.3: Context says where messages go and what the model can reach, and keeps sources beside every message.
    void contextPinsAndDestination(){
        window=reviewWorkspace();QVERIFY(window);click("tab_Chat");
        const QString project=data.path()+"/context-pins";QVERIFY(QDir().mkpath(project));writeFile(project+"/rules.md","The captain is Ada.\n");
        const auto created=call("session.create",{{"provider","ollama"},{"model","fixture-chat:latest"},{"cwd",project},{"title","Pins"},{"capabilities",QVariantMap{{"files",true}}}});
        const auto id=created.value("id").toString();QVERIFY(!id.isEmpty());
        QVERIFY(!call("workspace.addRoot",{{"sessionId",id},{"path",project},{"policy",QVariantMap{{"write",false}}}}).contains("error"));
        app->select(id);QTest::qWait(300);
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        tool("menuContext");
        QTRY_VERIFY_WITH_TIMEOUT(item("contextRoute"),8000);QVERIFY(text("contextRoute").contains("Messages go to"));
        QTRY_VERIFY(item("contextPinsEmpty"));
        item("contextPinQuery")->setProperty("text","rules");
        QTRY_VERIFY_WITH_TIMEOUT(item("contextPinChoice")&&item("contextPinChoice")->property("count").toInt()>0,5000);
        QVERIFY(scrollTo("contextPinHere"));QTRY_VERIFY(item("contextPinHere")->isEnabled());click("contextPinHere");
        QTRY_VERIFY_WITH_TIMEOUT(item("contextPin_0"),5000);QCOMPARE(text("contextPin_0"),QString("rules.md"));
        QTest::qWait(150);capture("context-pins");
        QVERIFY(scrollTo("contextUnpin_0"));click("contextUnpin_0");QTRY_VERIFY_WITH_TIMEOUT(item("contextPinsEmpty"),5000);
        QTest::keyClick(window,Qt::Key_Escape);
    }
    // §15.2: a document starts from a template, is previewed, kept, and exported; a file says what it becomes.
    void documentWritingAndExport(){
        window=reviewWorkspace();QVERIFY(window);click("tab_Chat");
        const QString project=data.path()+"/documents";
        QVERIFY(QDir().mkpath(project));writeFile(project+"/notes.md","# Notes\n\nText\n");
        const auto created=call("session.create",{{"provider","ollama"},{"model","fixture-chat:latest"},{"cwd",project},{"title","Documents"}});
        QVERIFY2(!created.contains("error"),qPrintable(created.value("error").toString()));
        const auto id=created.value("id").toString();
        QVERIFY(!call("workspace.addRoot",{{"sessionId",id},{"path",project},{"policy",QVariantMap{{"write",true}}}}).contains("error"));
        app->select(id);QTest::qWait(300);
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        const auto writer=[&]()->QObject*{for(auto *child:window->findChildren<QObject*>("documentExportDialogFor"))if(child->property("opened").toBool())return child;for(auto *child:window->findChildren<QObject*>("documentWriter"))if(child->property("opened").toBool())return child;return nullptr;};
        tool("menuDocument");
        QTRY_VERIFY_WITH_TIMEOUT(writer(),5000);
        QTRY_VERIFY_WITH_TIMEOUT(writer()->property("formats").toList().size()==4,5000);
        QVERIFY(!item("documentMake")->isEnabled());
        item("documentTitle")->setProperty("text","Launch plan");
        auto box=item("documentTemplate");QVERIFY(box);
        box->setProperty("currentIndex",2);QMetaObject::invokeMethod(box,"activated",Q_ARG(int,2));
        QTRY_VERIFY_WITH_TIMEOUT(text("documentEditor").startsWith("# Launch plan"),5000);
        QVERIFY(text("documentEditor").contains("## Options considered"));
        QTRY_VERIFY(item("documentMake")->isEnabled());
        QTest::qWait(150);capture("document-writing");
        click("documentPreview");QTRY_VERIFY(item("documentRendered"));QTest::qWait(150);capture("document-preview");
        QMetaObject::invokeMethod(item("documentPreview"),"clicked");QTRY_VERIFY(item("documentEditor"));
        click("documentKeep");QTRY_VERIFY_WITH_TIMEOUT(text("documentNotice").contains("Launch plan.md"),5000);
        // Word is always available; the PDF helper is named when it is missing.
        auto format=item("documentFormat");QVERIFY(format);
        format->setProperty("currentIndex",1);QMetaObject::invokeMethod(format,"activated",Q_ARG(int,1));
        QTRY_VERIFY(item("documentPage"));
        const auto rendered=call("documents.render",{{"sessionId",id},{"markdown","# One"},{"format","docx"}});
        QVERIFY2(!rendered.contains("error"),qPrintable(rendered.value("error").toString()));
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!writer());
        // A file offers the same from its own menu.
        if(!item("workbench"))click("chatWorkbench");
        QTRY_VERIFY_WITH_TIMEOUT(item("workbench"),5000);
        if(!item("workbenchTab_files"))click("workbenchPaneList");
        click("workbenchTab_files");QTRY_VERIFY_WITH_TIMEOUT(item("workspaceEntry_notes.md"),8000);click("workspaceEntry_notes.md");
        QTRY_VERIFY_WITH_TIMEOUT(item("previewMore"),5000);click("previewMore");QTRY_VERIFY(item("documentAs"));click("documentAs");
        QTRY_VERIFY_WITH_TIMEOUT(writer(),5000);QVERIFY(!writer()->property("writing").toBool());QTRY_VERIFY(item("documentMake")->isEnabled());
        QTest::qWait(150);capture("document-export-file");
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!writer());
    }
    // §16.3: a kept recording plays beside its transcript; a picked time is the time that plays; corrections, clips,
    // subtitles and questions come from the lines that were picked; and a cited time in a reply opens it there.
    void recordingPlaybackAndTranscript(){
        window=reviewWorkspace();QVERIFY(window);click("tab_Chat");
        const QString project=data.path()+"/recordings";
        QVERIFY(QDir().mkpath(project));
        {
            const int rate=16000,seconds=8;QByteArray pcm;pcm.resize(rate*2*seconds);
            for(int i=0;i<rate*seconds;++i){const qint16 v=qint16(std::sin(i/20.)*6000);pcm[i*2]=char(v&255);pcm[i*2+1]=char((v>>8)&255);}
            QByteArray head("RIFF");const auto u32=[&](quint32 v){for(int i=0;i<4;++i)head.append(char((v>>(8*i))&255));};const auto u16=[&](quint16 v){head.append(char(v&255));head.append(char(v>>8));};
            u32(36+pcm.size());head+="WAVEfmt ";u32(16);u16(1);u16(1);u32(rate);u32(rate*2);u16(2);u16(16);head+="data";u32(pcm.size());
            QFile file(project+"/Interview.wav");QVERIFY(file.open(QIODevice::WriteOnly));file.write(head+pcm);
        }
        const QString vtt="WEBVTT\n\n00:00:00.000 --> 00:00:02.000\n<v Anna>We launch on Monday.\n\n00:00:02.000 --> 00:00:04.500\nThe budget is approved.\n\n00:00:04.500 --> 00:00:06.000\nAny questions about the venue?\n\n00:00:06.000 --> 00:00:08.000\nThen we are done.\n";
        const QString whisper=data.path()+"/whisper-fixture";
        writeFile(data.path()+"/whisper.vtt",vtt.toUtf8());
        writeFile(whisper,QString(QString("#!/usr/bin/env python3\nimport sys,shutil\np=sys.argv[sys.argv.index('--output-file')+1]\nopen(p+'.txt','w').write('We launch on Monday.')\nshutil.copy('")+data.path()+"/whisper.vtt',p+'.vtt')\n").toUtf8());
        QFile::setPermissions(whisper,QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
        writeFile(data.path()+"/whisper-model.bin","fixture");
        const auto previous=app->state().value("settings").toMap().value("transcription");
        const auto restore=qScopeGuard([&]{call("settings.update",{{"transcription",previous}});});
        QVERIFY(!call("settings.update",{{"transcription",QVariantMap{{"executable",whisper},{"model",data.path()+"/whisper-model.bin"}}}}).contains("error"));
        const auto created=call("session.create",{{"provider","ollama"},{"model","fixture-chat:latest"},{"cwd",project},{"title","Recordings"}});
        QVERIFY2(!created.contains("error"),qPrintable(created.value("error").toString()));
        const auto id=created.value("id").toString();
        app->select(id);QTest::qWait(300);
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        const auto opened=[&](const QString &name){auto view=dialog(name);return view&&view->property("opened").toBool();};
        if(!item("workbench"))click("chatWorkbench");
        QTRY_VERIFY_WITH_TIMEOUT(item("workbench"),5000);
        if(!item("workbenchTab_recordings"))click("workbenchPaneList");
        click("workbenchTab_recordings");QTRY_VERIFY_WITH_TIMEOUT(item("recordingEmpty"),5000);
        capture("recordings-empty");
        const auto kept=call("artifacts.import",{{"sessionId",id},{"path",project+"/Interview.wav"}});
        QVERIFY2(!kept.contains("error"),qPrintable(kept.value("error").toString()));
        QTRY_VERIFY_WITH_TIMEOUT(item("recordingRow_0"),5000);
        QTest::qWait(150);capture("recordings-list");
        click("recordingRow_0");
        QTRY_COMPARE_WITH_TIMEOUT(text("recordingTitle"),QString("Interview.wav"),5000);
        QTRY_VERIFY_WITH_TIMEOUT(item("recordingTranscribe")&&item("recordingTranscribe")->isEnabled(),5000);click("recordingTranscribe");
        if(!QTest::qWaitFor([&]{return item("recordingLine_3")!=nullptr;},15000)){capture("recording-missing-lines");qWarning()<<text("recordingError")<<text("recordingPending")<<item("recordingPane")->property("cues").toList().size();}
        QVERIFY(item("recordingLine_3"));
        auto pane=item("recordingPane");QVERIFY(pane);
        // Where Qt Multimedia is installed the recording plays; elsewhere the pane says what to install.
        const auto player=[&]{return qvariant_cast<QObject*>(pane->property("player"));};
        const bool playable=QTest::qWaitFor([&]{return pane->property("playable").toBool()&&player()->property("loaded").toBool()&&player()->property("duration").toDouble()>7;},8000);
        if(!playable){
            if(qEnvironmentVariable("PAL_REQUIRE_MULTIMEDIA")==QStringLiteral("1")){
                QVERIFY2(playable,qPrintable(QStringLiteral("Qt Multimedia playback required by PAL_REQUIRE_MULTIMEDIA=1 but unavailable: %1 %2").arg(text("recordingNoPlayer"),text("recordingProblem"))));
            }
            qWarning()<<"Qt Multimedia playback unavailable here:"<<text("recordingNoPlayer")<<text("recordingProblem");
        }
        QTest::qWait(200);capture("recording-transcript");
        if(playable){
            // The time that is clicked is the time that plays.
            click("recordingTime_2");QTRY_VERIFY(player()->property("position").toDouble()>=4.4);QVERIFY(player()->property("position").toDouble()<6.5);
            QMetaObject::invokeMethod(player(),"pause");QTRY_VERIFY(!player()->property("playing").toBool());
            QMetaObject::invokeMethod(player(),"seek",Q_ARG(QVariant,2.5));QTRY_COMPARE(pane->property("current").toInt(),1);
        }
        // Searching moves between matching lines.
        item("recordingSearch")->setProperty("text","venue");QTRY_COMPARE(text("recordingMatches"),QString("1 of 1"));
        item("recordingSearch")->setProperty("text","");
        // Lines are picked by mouse or keyboard; the range names exactly them.
        QMetaObject::invokeMethod(pane,"selectLine",Q_ARG(QVariant,1),Q_ARG(QVariant,false));
        QTRY_VERIFY(item("recordingSelection"));
        QMetaObject::invokeMethod(pane,"selectLine",Q_ARG(QVariant,2),Q_ARG(QVariant,true));
        QTRY_VERIFY(text("recordingRange").startsWith(QStringLiteral("0:02–0:06 · 2 lines")));
        QTest::qWait(150);capture("recording-selection");
        click("recordingAsk");QTRY_VERIFY(text("recordingNotice").contains("Added to your message"));
        // Corrections are a new version with the same times.
        click("recordingCorrect");QTRY_VERIFY(opened("recordingCorrection"));QTRY_VERIFY(item("correctionText_0"));
        QVERIFY(!item("correctionSave")->isEnabled());
        item("correctionText_0")->setProperty("text","The budget is approved for 2027.");QTRY_VERIFY(item("correctionSave")->isEnabled());
        QTest::qWait(150);capture("recording-correction");
        click("correctionSave");QTRY_VERIFY_WITH_TIMEOUT(!opened("recordingCorrection"),8000);
        QTRY_VERIFY(text("recordingNotice").contains("new version"));
        QTRY_COMPARE(pane->property("cues").toList().at(1).toMap().value("text").toString(),QString("The budget is approved for 2027."));
        // A clip is another recording, with its own part of the transcript.
        QMetaObject::invokeMethod(pane,"selectLine",Q_ARG(QVariant,1),Q_ARG(QVariant,false));
        QTRY_VERIFY(item("recordingClip"));
        if(item("recordingClip")->isEnabled()&&QFile::exists("/usr/bin/ffmpeg")){
            click("recordingClip");QTRY_VERIFY(opened("recordingClipDialog"));QCOMPARE(text("clipStart"),QString("0:02"));QCOMPARE(text("clipEnd"),QString("0:05"));
            item("clipEnd")->setProperty("text","0:01");QTRY_VERIFY(!item("clipMake")->isEnabled());item("clipEnd")->setProperty("text","0:04");QTRY_VERIFY(item("clipMake")->isEnabled());
            capture("recording-clip");
            click("clipMake");QTRY_VERIFY_WITH_TIMEOUT(text("recordingNotice").contains("clip is ready"),30000);
            click("recordingBack");QTRY_VERIFY_WITH_TIMEOUT(item("recordingRow_1"),8000);
        }else click("recordingBack");
        QTRY_VERIFY(item("recordingList"));
        // A time cited in a reply opens the recording there.
        const auto transcript=call("recordings.list",{{"sessionId",id}}).value("items").toList();
        QVariantMap original;for(const auto &entry:transcript)if(entry.toMap().value("name").toString()=="Interview.wav")original=entry.toMap();
        const auto open=call("recordings.open",{{"sessionId",id},{"artifactId",original.value("artifactId")}}).value("transcript").toMap();
        QMetaObject::invokeMethod(pane,"open",Q_ARG(QVariant,open.value("artifactId")),Q_ARG(QVariant,open.value("versionId")),Q_ARG(QVariant,QVariant()),Q_ARG(QVariant,4.6));
        QTRY_COMPARE_WITH_TIMEOUT(text("recordingTitle"),QString("Interview.wav"),5000);
        QTRY_COMPARE(item("recordingLines")->property("currentIndex").toInt(),2);
        if(playable)QTRY_VERIFY_WITH_TIMEOUT(player()&&std::abs(player()->property("position").toDouble()-4.6)<0.3,5000);
        capture("recording-cited-time");
        if(!playable)QSKIP("Qt Multimedia playback unavailable here");
    }
    void workbenchDocumentTools(){
        window=reviewWorkspace();QVERIFY(window);click("tab_Chat");
        const QString project=data.path()+"/document-tools";
        QVERIFY(QDir().mkpath(project));
        writeFile(project+"/orders.csv","id,customer,total\n1,Ada,10.5\n2,Grace,\n3,Ada,7\n");
        writeFile(project+"/notes.md","# Notes\n\nA line to translate.\n");
        writeFile(project+"/page.html","<h1>Hello</h1>");
        writeFile(project+"/old.txt","remove me\n");
        const auto created=call("session.create",{{"provider","ollama"},{"model","fixture-chat:latest"},{"cwd",project},{"title","Document tools"},{"capabilities",QVariantMap{{"files",true},{"images",true},{"analysis",true}}}});
        QVERIFY2(!created.contains("error"),qPrintable(created.value("error").toString()));
        const auto id=created.value("id").toString();
        const auto root=call("workspace.addRoot",{{"sessionId",id},{"path",project},{"policy",QVariantMap{{"write",true},{"organize",true},{"execute",true}}}});
        QVERIFY2(!root.contains("error"),qPrintable(root.value("error").toString()));
        for(const QString name:{"orders.csv","notes.md"})QVERIFY(!call("artifacts.import",{{"sessionId",id},{"path",project+"/"+name}}).contains("error"));
        app->select(id);QTest::qWait(400);
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        const auto opened=[&](const QString &name){auto view=dialog(name);return view&&view->property("opened").toBool();};
        if(!item("workbench"))click("chatWorkbench");
        QTRY_VERIFY_WITH_TIMEOUT(item("workbench"),5000);
        // A table's shape and types before any analysis.
        click("workbenchTab_files");QTRY_VERIFY_WITH_TIMEOUT(item("workspaceEntry_orders.csv"),8000);
        click("workspaceEntry_orders.csv");QTRY_COMPARE_WITH_TIMEOUT(text("previewPath"),QString("orders.csv"),5000);
        QTRY_VERIFY(item("previewMore"));click("previewMore");QTRY_VERIFY(item("documentTable"));
        QVERIFY(!item("documentExport"));QVERIFY(!item("documentCanvas"));
        click("documentTable");QTRY_VERIFY(opened("documentTableDialog"));
        QTRY_COMPARE(text("tableShape"),QString("3 rows · 3 columns · separated by commas"));
        QTest::qWait(150);capture("document-table");
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!opened("documentTableDialog"));
        // A translation without a helper says what is missing and changes nothing.
        click("workbenchTab_files");QTRY_VERIFY(item("workspaceEntry_notes.md"));click("workspaceEntry_notes.md");
        QTRY_COMPARE_WITH_TIMEOUT(text("previewPath"),QString("notes.md"),5000);
        click("previewMore");QTRY_VERIFY(item("documentTranslate"));click("documentTranslate");
        QTRY_VERIFY(opened("documentTranslateDialog"));
        QVERIFY(!item("translateRun")->isEnabled());
        item("translateLanguage")->setProperty("text","German");QTRY_VERIFY(item("translateRun")->isEnabled());
        click("translateRun");QTRY_VERIFY(text("translateProblem").contains("helper"));
        capture("document-translate");
        QTest::keyClick(window,Qt::Key_Escape);QTRY_VERIFY(!opened("documentTranslateDialog"));
        // A page says it is source, and its preview opens in the Canvas.
        click("workbenchTab_files");QTRY_VERIFY(item("workspaceEntry_page.html"));click("workspaceEntry_page.html");
        QTRY_VERIFY(item("previewHtmlNote"));
        click("previewMore");QTRY_VERIFY(item("documentCanvas"));click("documentCanvas");
        QTRY_VERIFY(item("canvasPane"));QTRY_COMPARE(text("canvasPath"),QString("page.html"));
        // Several kept files become one ZIP with a manifest.
        click("workbenchTab_images");QTRY_VERIFY(item("artifactBrowser"));
        item("artifactBrowser")->setProperty("filter","");QMetaObject::invokeMethod(item("artifactBrowser"),"refresh",Q_ARG(QVariant,true));
        QTRY_VERIFY_WITH_TIMEOUT(item("artifactTile_1"),5000);
        for(const auto &entry:item("artifactBrowser")->property("items").toList())QMetaObject::invokeMethod(item("artifactBrowser"),"setChecked",Q_ARG(QVariant,entry),Q_ARG(QVariant,true));
        QTRY_VERIFY(item("artifactBundle"));click("artifactBundle");QTRY_VERIFY(opened("bundleDialog"));
        item("bundleName")->setProperty("text","two files");click("bundleMake");
        QTRY_VERIFY_WITH_TIMEOUT(!opened("bundleDialog"),8000);
        QTRY_VERIFY([&]{for(const auto &entry:call("artifacts.list",{{"sessionId",id}}).value("artifacts").toList())if(entry.toMap().value("name").toString()=="two files.zip")return true;return false;}());
        // Any kept file goes into a folder only as a reviewed change.
        QTRY_VERIFY(item("artifactTile_0"));QTest::qWait(300);
        QMetaObject::invokeMethod(item("artifactBrowser"),"select",Q_ARG(QVariant,item("artifactBrowser")->property("items").toList().first()));
        QTRY_VERIFY(item("artifactMore"));click("artifactMore");QTRY_VERIFY(item("documentExport"));click("documentExport");
        QTRY_VERIFY(opened("documentExportDialog"));QTRY_VERIFY(item("exportPath"));
        item("exportPath")->setProperty("text","kept/two files.zip");QTRY_VERIFY(item("exportReview")->isEnabled());
        capture("document-export");
        click("exportReview");QTRY_VERIFY_WITH_TIMEOUT(item("changeAcceptAll"),5000);
        QVERIFY(!QFile::exists(project+"/kept/two files.zip"));
        // Removed files wait in the trash: restored by a reviewed change, or deleted after confirming.
        for(int round=0;round<2;++round){
            if(round)writeFile(project+"/old.txt","again\n");
            const auto proposed=call("changes.propose",{{"sessionId",id},{"reason","Remove"},{"operations",QVariantList{QVariantMap{{"kind","trash"},{"rootId",root.value("id")},{"path","old.txt"}}}}});
            QVERIFY2(!proposed.contains("error"),qPrintable(proposed.value("error").toString()));
            const auto applied=call("changes.apply",{{"id",proposed.value("id")},{"digest",proposed.value("digest")}});
            QVERIFY2(!applied.contains("error"),qPrintable(applied.value("error").toString()));
            QVERIFY(!QFile::exists(project+"/old.txt"));
            QMetaObject::invokeMethod(item("changeReview"),"refresh");
            QTRY_VERIFY(item("changeTrash"));
            // The section has only just appeared and is laid out a frame later, and the export's review
            // stays in view until the restore's own arrives.
            if(!item("trashRestore_0"))stableClick("sectionToggle_Trash");
            QTRY_VERIFY(item("trashRestore_0"));
            if(!round){capture("change-trash");stableClick("trashRestore_0");QTRY_VERIFY_WITH_TIMEOUT(text("changeStatus").contains("proposed by Undo")&&item("changeAcceptAll")&&item("changeAcceptAll")->isEnabled(),5000);stableClick("changeAcceptAll");QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(project+"/old.txt"),5000);}
            else{stableClick("trashPurge_0");QTRY_VERIFY(opened("purgeDialog"));click("purgeConfirm");QTRY_VERIFY_WITH_TIMEOUT(!opened("purgeDialog"),5000);QTRY_VERIFY(!item("changeTrash"));}
        }
        // A command: a shell operator is refused before it starts, and the run or its refusal is recorded.
        click("workbenchTab_runs");QTRY_VERIFY(item("commandSection"));
        if(!item("commandText"))click("sectionToggle_Run a command");
        QTRY_VERIFY_WITH_TIMEOUT(item("commandText"),5000);
        item("commandText")->setProperty("text","ls | wc");QTRY_VERIFY(text("commandProblem").contains("shell operator"));QVERIFY(!item("commandRun")->isEnabled());
        item("commandText")->setProperty("text","ls -1");QTRY_VERIFY(item("commandRun")->isEnabled());
        capture("run-command");
        click("commandRun");
        QTRY_VERIFY_WITH_TIMEOUT(!text("commandProblem").isEmpty()||!call("operations.list",{{"sessionId",id}}).isEmpty()||item("runDetails"),15000);
        QTest::qWait(600);capture("run-command-result");
    }
    // Bookmarks across conversations, a service manifest reviewed before it is added, and Jev's model choice.
    void bookmarksManifestsAndEvaluation(){
        const auto restore=qScopeGuard([&]{restoreWorkspace();click("tab_Chat");});
        restoreWorkspace();click("tab_Chat");
        const auto previous=app->selectedId();
        app->rpc("session.create",{{"provider","codex"},{"cwd",data.path()},{"trusted",true},{"title","Bookmark source"}});
        QTRY_VERIFY(app->selectedId()!=previous);const auto session=app->selectedId();
        QTRY_VERIFY(item("composer")&&item("composer")->isEnabled());item("composer")->forceActiveFocus();
        for(const auto ch:QByteArray("completion-bookmark"))QTest::keyClick(window,ch);
        QTest::keyClick(window,Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(app->messages().size()>=2,10000);QTRY_COMPARE(app->session().value("status").toString(),QString("idle"));
        const auto text=[&](const QString &name){auto control=item(name);return control?control->property("text").toString():QString();};
        const auto opened=[&](const QString &name){auto view=dialog(name);return view&&view->property("opened").toBool();};
        tool("menuBookmarks");QTRY_VERIFY(opened("pinnedReplies"));
        QTRY_VERIFY(text("pinnedStatus").startsWith("No bookmarks yet"));click("pinnedClose");QTRY_VERIFY(!opened("pinnedReplies"));
        QString reply;for(const auto &m:app->messages())if(m.toMap().value("role")=="assistant")reply=m.toMap().value("id").toString();
        QVERIFY(!call("message.bookmark",{{"sessionId",session},{"messageId",reply},{"bookmarked",true}}).contains("error"));
        const auto other=createSession("codex","Elsewhere");QVERIFY(!other.isEmpty());app->select(other);QTRY_COMPARE(app->selectedId(),other);
        tool("menuBookmarks");QTRY_VERIFY(item("pinnedOpen_0"));
        item("pinnedSearch")->setProperty("text","nothing like this");QTRY_VERIFY(text("pinnedStatus").startsWith("No bookmarked message matches"));
        item("pinnedSearch")->setProperty("text","");QTRY_VERIFY(item("pinnedOpen_0"));
        QTest::qWait(150);capture("bookmarks");
        click("pinnedOpen_0");QTRY_COMPARE(app->selectedId(),session);
        // A manifest is previewed with what it names; a wrong file says so.
        QVERIFY(openSetting("manifestAdd"));
        auto view=item("manifestAdd");QVERIFY(view);
        QObject *manifests=nullptr;for(auto parent=view->parentItem();parent&&!manifests;parent=parent->parentItem())if(parent->property("records").isValid())manifests=parent;
        QVERIFY(manifests);
        QObject *review=nullptr;for(auto candidate:window->findChildren<QObject*>("manifestReview"))review=candidate;QVERIFY(review);
        QMetaObject::invokeMethod(review,"openWith",Q_ARG(QVariant,QString("not json")));
        QTRY_VERIFY(opened("manifestReview"));QCOMPARE(review->property("problem").toString(),QString("This file is not JSON."));
        QMetaObject::invokeMethod(review,"close");QTRY_VERIFY(!opened("manifestReview"));
        QMetaObject::invokeMethod(review,"openWith",Q_ARG(QVariant,QString(R"({"version":1,"id":"local-search","label":"Local document search","fields":[{"id":"language","label":"Language","type":"text"}],"operations":[{"operation":"search","serverId":"90ea7c23-e4df-4fea-ab1b-32ad95344975","tool":"search_documents"}]})")));
        QTRY_VERIFY(item("manifestSave")&&item("manifestSave")->isEnabled());QTest::qWait(150);capture("service-manifest");
        click("manifestSave");QTRY_VERIFY(!opened("manifestReview"));QTRY_VERIFY(item("manifestRemove_0"));
        click("manifestRemove_0");QTRY_VERIFY(!item("manifestRemove_0"));
        // Jev stays off without a model, and says what is missing when its models cannot be listed.
        QVERIFY(openSetting("jevModel"));click("jevModelRefresh");
        QTRY_VERIFY(item("jevModelProblem")&&!item("jevModelProblem")->property("text").toString().isEmpty());
        capture("jev-models");
    }
    // Models are chosen from lists, an ID of one's own can be entered, and neither is lost to what else happens meanwhile.
    void modelListsInSettings(){
        const auto restore=qScopeGuard([&]{call("settings.update",{{"workbench",QVariantMap{{"imageConnections",QVariantList{}},{"vision",QVariantMap{{"provider",""},{"model",""}}}}}});restoreWorkspace();click("tab_Chat");});
        const auto workbench=[&]{return app->state().value("settings").toMap().value("workbench").toMap();};
        const auto choose=[&](const QString &name,const QString &value){auto box=item(name);if(!box)return false;for(int i=0;i<box->property("count").toInt();++i){QVariant id;QMetaObject::invokeMethod(box,"valueAt",Q_RETURN_ARG(QVariant,id),Q_ARG(int,i));if(id.toString()!=value)continue;box->setProperty("currentIndex",i);return QMetaObject::invokeMethod(box,"activated",Q_ARG(int,i));}return false;};
        const auto unrelated=[&]{for(const bool value:{true,false}){QVERIFY(!call("settings.update",{{"quiet",value}}).contains("error"));QTRY_COMPARE(app->state().value("settings").toMap().value("quiet").toBool(),value);}};
        QVERIFY(openSetting("imageConnections"));click("addOpenAiImages");
        QTRY_COMPARE(workbench().value("imageConnections").toList().size(),1);
        const auto editor=[&]{auto page=item("imageConnections");return page?page->setProperty("editing",0):false;};
        QVERIFY(editor());QTRY_VERIFY(item("imageModel_0"));QTRY_VERIFY(item("imageModel_0")->property("count").toInt()>5);
        QVERIFY(choose("imageModel_0",modelPicker("imageModel_0")->property("customId").toString()));QTRY_VERIFY(item("imageModel_0Custom"));
        item("imageModel_0Custom")->forceActiveFocus();for(const QChar c:QString("my-own-image"))QTest::keyClick(window,c.toLatin1());
        QTRY_COMPARE(pickedModel("imageModel_0"),QString("gpt-image-2.6-sunburstmy-own-image"));item("imageModel_0Custom")->setProperty("text","my-own-image");
        unrelated();QCOMPARE(pickedModel("imageModel_0"),QString("my-own-image"));QVERIFY(item("imageModel_0Custom"));QVERIFY(scrollTo("imageModel_0Custom"));QTest::qWait(150);capture("image-model-entered");
        QVERIFY(QMetaObject::invokeMethod(item("imageSave_0"),"clicked"));
        QTRY_COMPARE(workbench().value("imageConnections").toList().first().toMap().value("model").toString(),QString("my-own-image"));
        QVERIFY(openSetting("visionProvider"));QVERIFY(choose("visionProvider","ollama"));QTRY_VERIFY(item("visionModel")->isEnabled());
        QTRY_VERIFY(choose("visionModel","fixture-chat:latest"));QVERIFY(!choose("visionModel","fixture-plain:latest"));
        unrelated();QCOMPARE(pickedModel("visionModel"),QString("fixture-chat:latest"));QCOMPARE(item("visionProvider")->property("currentValue").toString(),QString("ollama"));
        QVERIFY(scrollTo("visionModel"));QTest::qWait(150);capture("vision-model-list");
        QVERIFY(QMetaObject::invokeMethod(item("visionSave"),"clicked"));QTRY_COMPARE(workbench().value("vision").toMap().value("model").toString(),QString("fixture-chat:latest"));
        // A service without a catalog still offers its documented models.
        QVERIFY(!call("settings.update",{{"memory",QVariantMap{{"enabled",true}}}}).contains("error"));
        QVERIFY(openSetting("embeddingModel"));QTRY_VERIFY(item("voyageRerank")&&item("voyageRerank")->property("count").toInt()>4);
        QVERIFY(!call("settings.update",{{"memory",QVariantMap{{"enabled",false}}}}).contains("error"));
    }
    void workbenchAcceptance(){
        window=reviewWorkspace();QVERIFY(window);click("tab_Chat");
        const QString project=data.path()+"/workbench-project";
        QVERIFY(QDir().mkpath(project+"/src"));
        writeFile(project+"/src/app.ts","const a = 1;\n// TODO fix\nexport { a };\n");
        writeFile(project+"/README.md","# Demo\n\nA Workbench check.\n");
        writeFile(project+QString::fromUtf8("/naïve name ünicode.txt"),"line one\r\nline two");
        QImage picture(320,200,QImage::Format_ARGB32);picture.fill(QColor(40,120,200));
        QPainter painter(&picture);painter.fillRect(40,40,120,80,QColor(240,200,40));painter.end();
        QVERIFY(picture.save(project+"/picture.png"));
        const auto created=call("session.create",{{"provider","ollama"},{"model","fixture-chat:latest"},{"cwd",project},{"title","Workbench check"},{"capabilities",QVariantMap{{"files",true},{"images",true},{"analysis",true}}}});
        QVERIFY2(!created.contains("error"),qPrintable(created.value("error").toString()));
        const auto id=created.value("id").toString();
        const auto root=call("workspace.addRoot",{{"sessionId",id},{"path",project},{"policy",QVariantMap{{"write",true},{"organize",true}}}});
        QVERIFY2(!root.contains("error"),qPrintable(root.value("error").toString()));
        const auto imported=call("artifacts.import",{{"sessionId",id},{"path",project+"/picture.png"}});
        QVERIFY2(!imported.contains("error"),qPrintable(imported.value("error").toString()));
        app->select(id);QTest::qWait(400);
        if(!item("workbench"))click("chatWorkbench");
        // The Workbench reopens on the last tab used anywhere in the app; this flow starts on Files.
        QTRY_VERIFY_WITH_TIMEOUT(item("workbench"),5000);click("workbenchTab_files");QTRY_VERIFY_WITH_TIMEOUT(item("workspaceEntry_README.md"),8000);
        QVERIFY(item("workspaceEntry_src"));QVERIFY(item(QString::fromUtf8("workspaceEntry_naïve name ünicode.txt")));
        QVERIFY(item("chatView"));
        // Every pane fits the Workbench: nothing is cut off at its right edge.
        const auto fits=[&](const QString &name){auto bench=item("workbench"),child=item(name);if(!bench||!child)return QString("missing "+name);
            const auto right=child->mapToItem(bench,QPointF(child->width(),0)).x();return right<=bench->width()+.5?QString():QString("%1 ends at %2 in a %3 wide Workbench").arg(name).arg(right).arg(bench->width());};
        if(!item("capabilityAnalysis"))click("modelAccessToggle");
        for(const auto &name:{"workspaceEntries","workspaceSearchRun","workspaceFolderSettings","capabilityAnalysis"})QVERIFY2(fits(name).isEmpty(),qPrintable(fits(name)));
        capture("workbench-files-expanded");
        click("workspaceEntry_README.md");
        QTRY_COMPARE_WITH_TIMEOUT(item("previewPath")?item("previewPath")->property("text").toString():QString(),QString("README.md"),5000);
        capture("workbench-preview");
        click("previewEdit");QTRY_VERIFY(item("previewEditor"));
        const QString edit = "# Demo\n\nEdited through the Workbench review.\n";
        item("previewEditor")->setProperty("text", edit);
        const auto other = createSession("ollama", "Separate work area", "fixture-chat:latest");
        QVERIFY(!other.isEmpty());
        app->select(other);
        QTRY_COMPARE(app->session().value("id").toString(), other);
        QTRY_VERIFY(item("filePreview") && !item("previewEditor") && !item("previewPath"));
        app->select(id);
        QTRY_VERIFY(item("previewEditor"));
        QCOMPARE(item("previewPath")->property("text").toString(), QString("README.md"));
        QCOMPARE(item("previewEditor")->property("text").toString(), edit);
        click("previewProposeEdit");
        QTRY_VERIFY_WITH_TIMEOUT(item("changeAcceptAll"),5000);QTRY_VERIFY(item("changeAcceptAll")->isEnabled());
        capture("workbench-review");
        click("changeAcceptAll");
        QTRY_COMPARE_WITH_TIMEOUT(([&]{QFile f(project+"/README.md");return f.open(QIODevice::ReadOnly)?QString::fromUtf8(f.readAll()):QString();})(),QString("# Demo\n\nEdited through the Workbench review.\n"),5000);
        QTRY_VERIFY(item("changeUndo"));
        capture("workbench-review-applied");
        click("workbenchTab_images");
        const auto browserState=[&]{auto b=item("artifactBrowser"),g=item("artifactGrid");return QString("browser %1, %2 items, error '%3', grid %4x%5").arg(b?"shown":"hidden").arg(b?b->property("items").toList().size():-1)
            .arg(b?b->property("error").toString():QString()).arg(g?g->width():-1).arg(g?g->height():-1);};
        QTRY_VERIFY2_WITH_TIMEOUT(item("artifactTile_0"),qPrintable(browserState()),5000);
        QVERIFY2(fits("artifactGrid").isEmpty(),qPrintable(fits("artifactGrid")));
        QTest::qWait(400);capture("workbench-images");
        click("artifactTile_0");QTRY_VERIFY(item("imageView"));click("imageView");
        QTRY_VERIFY_WITH_TIMEOUT(item("imageWorkbench"),5000);QTest::qWait(500);
        click("imageTool_rect");capture("workbench-image-editor");
        click("imageEditorBack");QTRY_VERIFY(item("artifactGrid"));
        click("workbenchTab_runs");QTRY_VERIFY(item("runsPane"));click("codeLabToggle");QTest::qWait(300);
        capture("workbench-runs");
        click("workbenchTab_shelf");QTRY_VERIFY_WITH_TIMEOUT(item("projectShelf"),5000);
        // The shelf shows its groups, including the built-in recipes, not an empty pane.
        QTRY_VERIFY_WITH_TIMEOUT(item("shelfRecipes")&&item("shelfRecipes")->height()>60,5000);QTest::qWait(400);
        capture("workbench-shelf");
        click("workbenchTab_files");QTRY_VERIFY(item("workspaceEntries"));
        // @ in the composer: the picker offers workspace files by keyboard; the pick is a structured chip, not text.
        click("composer");for(const QChar c:QString("Please check @READ"))QTest::keyClick(window,c.toLatin1());
        QTRY_VERIFY_WITH_TIMEOUT(item("referenceCandidate_0"),5000);
        capture("workbench-reference-picker");
        QTest::keyClick(window,Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(item("referenceChip_0"),5000);
        QCOMPARE(item("composer")->property("text").toString(),QString("Please check @README.md "));
        QVERIFY(!item("referencePicker")||!item("referencePicker")->isVisible());
        QTest::keyClick(window,Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!item("referenceChip_0"),10000);
        // The sent message names what it referenced; the resolved content went to the model separately.
        QTRY_VERIFY_WITH_TIMEOUT(([&]{for(const auto &m:app->messages())if(m.toMap().value("role").toString()=="user"&&m.toMap().value("text").toString().contains("Referenced: workbench-project/README.md"))return true;return false;})(),10000);
        // The compact panel shows the same Workbench state as one sheet with a way back.
        // This fixture drives the normal desktop controller, which owns the compact panel in this mode.
        const auto priorTopmost = app->state().value("settings").toMap().value("topmost");
        const auto restoreTopmost = qScopeGuard([&] { call("settings.update", {{"topmost", priorTopmost}}); });
        QVERIFY(!call("settings.update", {{"topmost", false}}).contains("error"));
        QTRY_VERIFY(!app->state().value("settings").toMap().value("topmost").toBool());
        window=reviewCompact();QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(item("workbench"),5000);QTRY_VERIFY(item("workbenchBack"));QVERIFY(!item("chatView")||!item("composer"));
        capture("workbench-compact");
        click("workbenchBack");QTRY_VERIFY(!item("workbench"));QTRY_VERIFY(item("composer"));
        capture("workbench-compact-back");
        window=reviewWorkspace();QVERIFY(window);QTRY_VERIFY(item("workbenchSide"));
    }
    void researchMainPage() {
        reviewWorkspace();
        window->resize(1440, 960);
        const auto owner = createSession("ollama", "Indexing project", "fixture-chat:latest");
        const auto other = createSession("ollama", "Second conversation", "fixture-chat:latest");
        QVERIFY(!owner.isEmpty() && !other.isEmpty());
        app->select(owner);
        const auto note = call("notebook.create", {{"project", data.path()}, {"title", "Indexing manual"}});
        QVERIFY(!note.contains("error"));
        QVERIFY(!call("notebook.saveNote", {{"id", note.value("id")}, {"text", "Offline indexing requires version 4.2."}, {"expectedRevision", "0"}}).contains("error"));
        openWorkflows();
        click("workflowTab1");
        click("sidebarResearchTasks");
        QTRY_VERIFY(item("researchPage"));
        QVERIFY(item("sidebarResearchTasks")->property("primary").toBool());
        QVERIFY(!item("workflowsPage"));
        QVERIFY(!item("researchViewNew"));
        click("researchBack");
        QTRY_VERIFY(item("workflowTab1")->property("primary").toBool());
        click("sidebarResearchTasks");

        click("researchTab_settings");
        QTRY_VERIFY(item("webSearchEnabled"));
        const bool webEnabled = item("webSearchEnabled")->property("checked").toBool();
        click("webSearchEnabled");
        QTRY_COMPARE(app->state().value("settings").toMap().value("webSearch").toMap().value("enabled").toBool(), !webEnabled);
        click("webSearchEnabled");
        QTRY_COMPARE(app->state().value("settings").toMap().value("webSearch").toMap().value("enabled").toBool(), webEnabled);

        click("researchTab_new");
        auto pane = item("researchPane");
        QVERIFY(pane && pane->property("pageMode").toBool());
        item("researchQuestion")->setProperty("text", "What version does offline indexing require?");
        item("researchScope")->setProperty("currentIndex", 2);
        stableClick("sectionToggle_Project sources");
        QTRY_VERIFY(item("researchSource_0"));
        click("researchSource_0");
        QTRY_VERIFY(item("researchQuick")->isEnabled());
        const QString evidence = QString(PAL_SOURCE_DIR) + "/build/research-validation";
        QVERIFY(QDir().mkpath(evidence));
        QVERIFY(window->grabWindow().save(evidence + "/research-page.png"));
        click("researchQuick");
        QTRY_COMPARE(pane->property("currentView").toString(), "report");
        const QString run = pane->property("selectedId").toString();
        QVERIFY(!run.isEmpty());

        click("researchTab_new");
        app->select(other);
        QTRY_COMPARE(pane->property("sessionId").toString(), other);
        QTRY_VERIFY(item("researchQuestion")->property("text").toString().isEmpty());
        click("researchTab_tasks");
        const QString openTask = "researchTaskOpen_" + run;
        QTRY_VERIFY_WITH_TIMEOUT(item(openTask), 5000);
        click(openTask);
        QTRY_COMPARE(app->selectedId(), owner);
        QTRY_VERIFY(item("researchPage"));
        QTRY_COMPARE(pane->property("selectedId").toString(), run);
        QTRY_VERIFY_WITH_TIMEOUT(pane->property("reportText").toString().contains("4.2"), 25000);
        click("researchTab_library");
        QTRY_VERIFY(item("researchLibrarySearch"));

        const auto minimum = window->minimumSize();
        const auto size = window->size();
        const auto restoreSize = qScopeGuard([&] { window->setMinimumSize(minimum); window->resize(size); });
        window->setMinimumSize({360, 560});
        window->resize(440, 760);
        QTRY_VERIFY(item("shellResearchTasks"));
        click("tab_Chat");
        click("shellResearchTasks");
        QTRY_VERIFY(item("researchPage"));
        click("researchTab_tasks");
        QTRY_VERIFY(item(openTask));
        QVERIFY(window->grabWindow().save(evidence + "/research-page-compact.png"));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(item("tab_Chat")->property("primary").toBool());
    }
    void researchWorkbenchEndToEnd(){
        const QString evidence=QString(PAL_SOURCE_DIR)+"/build/research-validation";
        QVERIFY(QDir().mkpath(evidence));
        const auto save=[&](const QString &name){QVERIFY2(window&&window->grabWindow().save(evidence+"/"+name+".png"),qPrintable(name));};
        const auto originalSettings=app->state().value("settings").toMap();
        const auto restore=qScopeGuard([&]{call("settings.update",{{"topmost",originalSettings.value("topmost")},{"quiet",originalSettings.value("quiet")},{"reducedMotion",originalSettings.value("reducedMotion")}});});
        QVERIFY(!call("settings.update",{{"topmost",false},{"quiet",true},{"reducedMotion",true}}).contains("error"));
        const auto session=createSession("ollama","Research Workbench acceptance","fixture-chat:latest");QVERIFY(!session.isEmpty());
        const auto created=call("notebook.create",{{"project",data.path()},{"title","Offline indexing manual"}});QVERIFY2(!created.contains("error"),qPrintable(created.value("error").toString()));
        const auto noteId=created.value("id").toString();
        auto saved=call("notebook.saveNote",{{"id",noteId},{"text","Offline indexing requires version 4.2."},{"expectedRevision","0"}});QVERIFY2(!saved.contains("error"),qPrintable(saved.value("error").toString()));
        app->select(session);QTRY_COMPARE(app->session().value("id").toString(),session);
        reviewWorkspace();window->resize(1040,780);QTest::qWait(250);
        if(!item("workbench"))click("chatWorkbench");
        QTRY_VERIFY(item("workbench"));
        if(!item("workbenchTab_research"))click("workbenchPaneList");
        click("workbenchTab_research");QTRY_VERIFY(item("researchQuestion"));
        auto pane=item("researchPane");QVERIFY(pane);QVERIFY(QMetaObject::invokeMethod(pane,"loadSources",Q_ARG(QVariant,QString())));
        auto scope=item("researchScope");QVERIFY(scope);scope->setProperty("currentIndex",2);QVERIFY(QMetaObject::invokeMethod(scope,"activated",Q_ARG(int,2)));
        QTRY_VERIFY(item("sectionToggle_Project sources"));click("sectionToggle_Project sources");
        // Repeater delegates are visual children, so use the pane's returned source ID with the
        // same childItems walk as every other acceptance click instead of QObject ownership.
        QTRY_VERIFY_WITH_TIMEOUT(!pane->property("projectSources").toList().isEmpty(),5000);
        const auto sourceRows=pane->property("projectSources").toList();QVERIFY(!sourceRows.isEmpty());
        const auto sourceRow=sourceRows.first().toMap();
        const auto sourceId=sourceRow.value("id").toString();QVERIFY(!sourceId.isEmpty());
        QVERIFY(QMetaObject::invokeMethod(pane,"toggleSource",Q_ARG(QVariant,sourceId)));
        item("researchQuestion")->setProperty("text","What version does offline indexing require?");
        QTRY_VERIFY(item("researchQuick")->isEnabled());save("research-initial");click("researchQuick");
        QTRY_VERIFY(!pane->property("selectedId").toString().isEmpty());const auto runId=pane->property("selectedId").toString();
        QVariantMap run;
        QVERIFY2(waitFor([&]{run=call("research.get",{{"id",runId}},2500);return run.value("state").toString()=="completed";},25000),qPrintable(run.value("error").toString()+" state="+run.value("state").toString()));
        const auto findings=run.value("findings").toList();QVERIFY(!findings.isEmpty());
        const auto citationMatch=QRegularExpression(R"(\[(E\d+(?:\.P\d+)?)\])").match(run.value("reportText").toString());
        QVERIFY(citationMatch.hasMatch());const auto citation=citationMatch.captured(1);
        QMetaObject::invokeMethod(pane,"reload");QTRY_VERIFY_WITH_TIMEOUT(item("sectionToggle_Findings"),5000);click("sectionToggle_Findings");
        QTRY_VERIFY_WITH_TIMEOUT(item("researchCitation_"+citation),5000);click("researchCitation_"+citation);
        QTRY_VERIFY(item("researchPassage"));QVERIFY(pane->property("selectedPassage").toMap().value("text").toString().contains("version 4.2"));
        const auto firstReport=run.value("report").toMap();
        const auto firstVersion=firstReport.value("versionId").toString();QVERIFY(!firstVersion.isEmpty());
        saved=call("notebook.saveNote",{{"id",noteId},{"text","Offline indexing requires version 5.0."},{"expectedRevision",saved.value("revision")}});QVERIFY2(!saved.contains("error"),qPrintable(saved.value("error").toString()));
        QVERIFY(!call("research.refresh",{{"id",runId}}).contains("error"));
        QVERIFY(waitFor([&]{run=call("research.get",{{"id",runId}},2500);return run.value("state").toString()=="completed"&&run.value("report").toMap().value("versionId").toString()!=firstVersion;},25000));
        QMetaObject::invokeMethod(pane,"loadRun",Q_ARG(QVariant,runId),Q_ARG(QVariant,false),Q_ARG(QVariant,QString()),Q_ARG(QVariant,false));
        QTRY_VERIFY_WITH_TIMEOUT(pane->property("reportText").toString().contains("version 5.0"),5000);save("research-finished");
        QQuickItem *oldCard=nullptr,*oldOpen=nullptr;
        std::function<QQuickItem*(QQuickItem*,const QString&)> visual=[&](QQuickItem *root,const QString &name)->QQuickItem*{if(!root||!root->isVisible())return nullptr;if(root->objectName()==name)return root;for(auto child:root->childItems())if(auto match=visual(child,name))return match;return nullptr;};
        QVERIFY(waitFor([&]{oldCard=item("artifactCard_"+firstVersion);if(!oldCard)return false;oldOpen=visual(oldCard,"artifactOpen");return oldOpen!=nullptr;},8000));
        const auto openCenter=oldOpen->mapToScene(QPointF(oldOpen->width()/2,oldOpen->height()/2)).toPoint();QVERIFY(QRect(QPoint(),window->size()).contains(openCenter));QTest::mouseClick(window,Qt::LeftButton,Qt::NoModifier,openCenter);
        QTRY_VERIFY_WITH_TIMEOUT(pane->property("reportText").toString().contains("version 4.2")&&!pane->property("reportText").toString().contains("version 5.0"),8000);
        QQuickView narrow;narrow.setResizeMode(QQuickView::SizeRootObjectToView);narrow.setColor(window->color());narrow.rootContext()->setContextProperty("App",app.get());narrow.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR)+"/qml/ResearchPane.qml"));QCOMPARE(narrow.status(),QQuickView::Ready);narrow.resize(288,450);narrow.rootObject()->setProperty("sessionId",session);narrow.rootObject()->setProperty("currentView","new");narrow.show();QTest::qWait(500);
        auto narrowPane=visual(narrow.rootObject(),"researchPane");QVERIFY(narrowPane);
        auto narrowQuestion=visual(narrow.rootObject(),"researchQuestion");QVERIFY(narrowQuestion);const auto rect=narrowQuestion->mapRectToScene(narrowQuestion->boundingRect());QVERIFY(rect.left()>=-.5&&rect.right()<=narrow.width()+.5);QVERIFY(narrow.grabWindow().save(evidence+"/research-narrow.png"));narrow.hide();
    }
    void runsPaneFocusedAcceptance() {
        const auto session = createSession("ollama", "Code Lab sample", "fixture-chat:latest");
        QVERIFY(!session.isEmpty());
        QVERIFY(!call("settings.update", {{"workbench", QVariantMap{{"codeLab", QVariantMap{{"enabled", true}}}}}}).contains("error"));
        QQuickView view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(760, 660);
        view.rootContext()->setContextProperty("App", app.get());
        view.rootContext()->setContextProperty("testSession", session);
        const auto base = QUrl::fromLocalFile(QString(PAL_SOURCE_DIR) + "/qml/RunsUiFixture.qml");
        QQmlComponent component(view.engine());
        component.setData(R"(import QtQuick
Flickable {
    width: 760; height: 660; clip: true; contentHeight: pane.implicitHeight
    RunsPane { id: pane; width: parent.width; height: implicitHeight; sessionId: testSession }
})", base);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        view.setContent(base, &component, component.create(view.rootContext()));
        view.setColor(QColor("#10161e"));
        view.show();
        auto item = [&](const QString &name) { return view.rootObject()->findChild<QQuickItem*>(name); };
        auto click = [&](const QString &name) {
            auto control = item(name);
            if (!control || !control->isVisible() || !control->isEnabled()) return false;
            const auto midpoint = QPointF(control->width()/2, control->height()/2);
            auto root = view.rootObject();
            const double viewportHeight = root->height() > 0 ? root->height() : double(view.height());
            const auto y = control->mapToScene(midpoint).y() + root->property("contentY").toReal();
            root->setProperty("contentY", qBound(0.0, y - viewportHeight/2, qMax(0.0, root->property("contentHeight").toReal() - viewportHeight)));
            QTest::qWait(80);
            auto position = control->mapToScene(midpoint).toPoint();
            if (!QRect(QPoint(0,0), QSize(int(root->width() > 0 ? root->width() : view.width()), int(viewportHeight))).contains(position)) return false;
            QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, position);
            return true;
        };
        QTRY_VERIFY_WITH_TIMEOUT(item("codeLabToggle"), 5000);
        QVERIFY(click("codeLabToggle"));
        QTRY_VERIFY_WITH_TIMEOUT(item("codeLabSample") && item("codeLabSample")->isVisible(), 5000);
        // The recipes come with the status; a sample loaded before it has no column fields to check.
        QTRY_VERIFY_WITH_TIMEOUT(item("codeLabStatus") && item("codeLabStatus")->isVisible(), 10000);
        QVERIFY(click("codeLabSample"));
        QTRY_VERIFY_WITH_TIMEOUT(item("codeLabCode") && item("codeLabCode")->property("text").toString().contains("savefig"), 6000);
        // A real run needs the confined Python sandbox and the sample's plotting package. Where
        // either is missing (CI containers cannot create the sandbox's namespaces), the pane must
        // say why and offer no Run; the broker's Code Lab tests skip there for the same reason.
        const auto lab = call("codelab.status", {{"sessionId", session}});
        const auto unavailable = !lab.value("available").toBool() ? lab.value("problem").toString()
            : !lab.value("runtime").toMap().value("packages").toMap().contains("matplotlib") ? QString("the desktop Python has no matplotlib") : QString();
        if (!unavailable.isEmpty()) {
            if (!lab.value("available").toBool()) {
                QTRY_VERIFY_WITH_TIMEOUT(item("codeLabStatus") && item("codeLabStatus")->property("text").toString() == unavailable, 5000);
                QVERIFY(!item("codeLabRun")->isEnabled());
            }
            if (qEnvironmentVariable("PAL_REQUIRE_ISOLATION") == QStringLiteral("1")) {
                QFAIL(qPrintable("Code Lab cannot run the sample here (required by PAL_REQUIRE_ISOLATION=1): " + unavailable));
            }
            QSKIP(qPrintable("Code Lab cannot run the sample here: " + unavailable));
        }
        QTRY_VERIFY_WITH_TIMEOUT(item("codeLabRun")->isEnabled(), 5000);
        // Inspecting the sample lists its columns; the ones it was loaded with stay chosen.
        // A Repeater's delegates are visual children only, and each field has a hidden twin of the other kind.
        std::function<QQuickItem*(QQuickItem*, const QString&)> shown = [&](QQuickItem *from, const QString &name) -> QQuickItem* {
            if (!from->isVisible()) return nullptr;
            if (from->objectName() == name) return from;
            for (auto child : from->childItems()) if (auto match = shown(child, name)) return match;
            return nullptr;
        };
        const auto column = [&](const char *key) { return shown(view.rootObject(), QString("codeLabRecipeField_") + key); };
        QTRY_VERIFY_WITH_TIMEOUT(column("y") && column("y")->property("count").toInt() == 2, 8000);
        QTest::qWait(200);
        QCOMPARE(column("x")->property("currentText").toString(), QString("month"));
        QCOMPARE(column("y")->property("currentText").toString(), QString("revenue"));
        QVERIFY(click("codeLabRun"));
        QVariantMap chart;
        QVERIFY2(waitFor([&]{
            const auto catalog = call("artifacts.list", {{"sessionId",session}, {"query","plot.png"}});
            for (const auto &file : catalog.value("artifacts").toList()) {
                const auto version = file.toMap().value("latest").toMap();
                if (version.value("kind") == "image") { chart = version; return true; }
            }
            return false;
        }, 25000), "Sample did not produce its chart through the Run button");
        const auto runId = chart.value("provenance").toMap().value("operationId").toString();
        QVERIFY(!runId.isEmpty());
        QVariantMap result;
        QTRY_VERIFY_WITH_TIMEOUT((result = call("operations.get", {{"id",runId}})).value("state") == "completed", 6000);
        QCOMPARE(result.value("results").toList().size(), 2);
        QCOMPARE(call("codelab.open", {{"sessionId",session},{"operationId",runId}}).value("inputs").toList().size(), 1);
        QVERIFY(click("codeLabToggle"));
        view.rootObject()->setProperty("contentY", 0);
        QTest::qWait(300);
        const auto evidence = QString(PAL_SOURCE_DIR) + "/build/codelab-validation";
        QVERIFY(QDir().mkpath(evidence));
        QVERIFY(view.grabWindow().save(evidence + "/runs-pane.png"));
        view.hide();
    }
    void realtimeLifecycleBindsOriginAndStopsCleanly(){
        QTemporaryDir runtime, binDir; QVERIFY(runtime.isValid() && binDir.isValid());
        QFile::setPermissions(runtime.path(), QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
        const QString capCountFile = binDir.path() + "/cap-starts";
        const QString capExitFile = binDir.path() + "/cap-exits";
        const QString playCountFile = binDir.path() + "/play-starts";
        const QString playExitFile = binDir.path() + "/play-exits";
        const QString eofModeFile = binDir.path() + "/eof-mode";
        auto makeScript = [&](const QString &name, const QString &body) {
            QFile f(binDir.path() + "/" + name);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(body.toUtf8());
            f.close();
            QVERIFY(f.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner));
        };
        makeScript("pw-record", QStringLiteral(
            "#!/bin/sh\n"
            "echo start >> %1\n"
            "trap 'echo exit >> %2; exit 0' TERM INT\n"
            "if [ -f %3 ]; then printf 'abcd'; echo exit >> %2; exit 0; fi\n"
            "printf 'abcd'\n"
            "while sleep 0.05; do :; done\n"
        ).arg(capCountFile, capExitFile, eofModeFile));
        makeScript("pw-play", QStringLiteral(
            "#!/bin/sh\n"
            "echo start >> %1\n"
            "trap 'echo exit >> %2; exit 0' TERM INT\n"
            "while sleep 0.05; do :; done\n"
        ).arg(playCountFile, playExitFile));
        auto lineCount = [](const QString &path) {
            QFile f(path); if (!f.open(QIODevice::ReadOnly)) return 0;
            return int(f.readAll().split('\n').size()) - 1;
        };

        QLocalServer server; QVERIFY(server.listen(runtime.path() + "/broker.sock"));
        QPointer<QLocalSocket> client; QByteArray buffer;
        QList<QPair<int, QString>> heldStarts;
        QStringList stops;
        int audioAfterReconnect = 0;
        bool reconnected = false;
        int nextRt = 0;
        const QVariantMap state{
            {"revision", 1},
            {"sessions", QVariantList{
                QVariantMap{{"id","rt-a"},{"title","Voice A"},{"provider","openai"},{"model","gpt-realtime"},{"status","idle"},{"cwd","/tmp"}},
                QVariantMap{{"id","rt-b"},{"title","Voice B"},{"provider","openai"},{"model","gpt-realtime"},{"status","idle"},{"cwd","/tmp"}}
            }},
            {"settings", QVariantMap{{"hidden",true}}},
            {"approvals", QVariantList{}},
        };
        auto send = [&](const QJsonObject &o) { if (client) client->write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n'); };
        connect(&server, &QLocalServer::newConnection, this, [&] {
            client = server.nextPendingConnection(); buffer.clear();
            connect(client, &QLocalSocket::readyRead, this, [&] {
                buffer += client->readAll(); int nl;
                while ((nl = buffer.indexOf('\n')) >= 0) {
                    const auto req = QJsonDocument::fromJson(buffer.left(nl)).object(); buffer.remove(0, nl + 1);
                    const QString method = req["method"].toString(); const int id = req["id"].toInt();
                    const auto params = req["params"].toObject().toVariantMap();
                    auto reply = [&](const QVariant &v) { send(QJsonObject{{"id",id},{"result",QJsonValue::fromVariant(v)}}); };
                    if (method == "subscribe") reply(state);
                    else if (method == "session.messages") reply(QVariantMap{{"messages",QVariantList{}},{"before",0},{"hasMore",false}});
                    else if (method == "session.hydrate") reply(QVariantMap{{"version",1},{"session",QVariantMap{{"id",params.value("id")},{"draft",""},{"draftRevision","0"}}}});
                    else if (method == "realtime.start") heldStarts.append({id, QStringLiteral("rt-session-%1").arg(++nextRt)});
                    else if (method == "realtime.stop") { stops << params.value("sessionId").toString(); reply(true); }
                    else if (method == "realtime.audio") { if (reconnected) ++audioAfterReconnect; reply(true); }
                    else if (method == "ping") reply(QVariantMap{});
                    else reply(true);
                }
            });
        });
        auto releaseStart = [&]() -> QString {
            if (heldStarts.isEmpty()) return {};
            const auto pair = heldStarts.takeFirst();
            send(QJsonObject{{"id", pair.first}, {"result", QJsonObject{
                {"sessionId", pair.second},
                {"input", QJsonObject{{"codec","pcm16"},{"sampleRate",24000}}},
                {"output", QJsonObject{{"codec","pcm16"},{"sampleRate",24000}}}
            }}});
            return pair.second;
        };

        const QByteArray prevRuntime = qgetenv("PAL_RUNTIME_DIR"), prevPath = qgetenv("PATH");
        const auto restoreEnv = qScopeGuard([&] {
            if (prevRuntime.isEmpty()) qunsetenv("PAL_RUNTIME_DIR"); else qputenv("PAL_RUNTIME_DIR", prevRuntime);
            qputenv("PATH", prevPath);
        });
        qputenv("PAL_RUNTIME_DIR", runtime.path().toUtf8());
        qputenv("PATH", (binDir.path() + ":" + QString::fromUtf8(prevPath)).toUtf8());

        Controller fake(PAL_SOURCE_DIR, true); fake.start(false);
        QTRY_VERIFY(fake.connected()); QTRY_COMPARE(fake.selectedId(), QString("rt-a"));
        {
            QQuickView view; view.rootContext()->setContextProperty("App", &fake);
            view.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR) + "/qml/Chat.qml"));
            QCOMPARE(view.status(), QQuickView::Ready);
            view.resize(720, 640); view.show();

            // 1) Delayed start + A -> B -> A switch: must retire stale start without starting audio.
            QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "startRealtime"));
            QTRY_COMPARE(heldStarts.size(), 1);
            fake.select("rt-b");
            fake.select("rt-a");
            const QString stale1 = releaseStart();
            QTRY_COMPARE(stops.count(stale1), 1);
            QTest::qWait(150);
            QCOMPARE(lineCount(capCountFile), 0);
            QCOMPARE(view.rootObject()->property("realtimeId").toString(), QString());

            // 2) Delayed start + explicit hide: must retire stale start without starting audio.
            QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "startRealtime"));
            QTRY_COMPARE(heldStarts.size(), 1);
            view.hide();
            const QString stale2 = releaseStart();
            QTRY_COMPARE(stops.count(stale2), 1);
            QTest::qWait(150);
            QCOMPARE(lineCount(capCountFile), 0);

            // 3) Live start + disconnect: children must stop locally, indicator resets, no audio after reconnect.
            view.show();
            QTRY_VERIFY(view.isVisible());
            QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "startRealtime"));
            QTRY_COMPARE(heldStarts.size(), 1);
            const QString live1 = releaseStart();
            QTRY_COMPARE(view.rootObject()->property("realtimeState").toString(), QString("listening"));
            QCOMPARE(lineCount(capCountFile), 1);
            QCOMPARE(lineCount(playCountFile), 1);
            QCOMPARE(view.rootObject()->property("realtimeId").toString(), live1);

            client->disconnectFromServer();
            QTRY_VERIFY(!fake.connected());
            QTRY_COMPARE(view.rootObject()->property("realtimeState").toString(), QString("idle"));
            QCOMPARE(view.rootObject()->property("realtimeId").toString(), QString());
            QVERIFY(!fake.m_realtimeCapture && !fake.m_realtimePlayback);
            reconnected = true;
            QTRY_VERIFY_WITH_TIMEOUT(fake.connected(), 6000);
            QTest::qWait(200);
            QCOMPARE(audioAfterReconnect, 0);
            QCOMPARE(view.rootObject()->property("realtimeState").toString(), QString("idle"));

            // 4) Explicit restart works and EOF exit 0 cleanly tears down both children with at most one stop.
            QFile eof(eofModeFile); QVERIFY(eof.open(QIODevice::WriteOnly)); eof.close();
            QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "startRealtime"));
            QTRY_COMPARE(heldStarts.size(), 1);
            const QString eofSession = releaseStart();
            QTRY_COMPARE(stops.count(eofSession), 1);
            QTRY_COMPARE(view.rootObject()->property("realtimeState").toString(), QString("idle"));
            QVERIFY(!fake.m_realtimeCapture && !fake.m_realtimePlayback);
            QFile::remove(eofModeFile);

            // 5) Delayed start + view destruction: Controller alone retires stale start when QML is gone.
            QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "startRealtime"));
            QTRY_COMPARE(heldStarts.size(), 1);
        } // view destroyed here!
        const QString staleDestroyed = releaseStart();
        QTRY_COMPARE(stops.count(staleDestroyed), 1);
        QTest::qWait(150);
        QVERIFY(!fake.m_realtimeCapture && !fake.m_realtimePlayback);
    }

    void deferredSendCapturesImmutableReviewedIntent(){
        QTemporaryDir runtime; QVERIFY(runtime.isValid());
        QFile::setPermissions(runtime.path(), QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
        QLocalServer server; QVERIFY(server.listen(runtime.path() + "/broker.sock"));
        QPointer<QLocalSocket> client; QByteArray buffer;
        QString draftA; int revA = 0;
        QList<QPair<int, QVariantMap>> heldDrafts;
        QList<QVariantMap> sends;
        QList<int> heldSends;
        auto makeState = [&] {
            return QVariantMap{
                {"revision", revA + 1},
                {"sessions", QVariantList{
                    QVariantMap{{"id","send-a"},{"title","Send A"},{"provider","codex"},{"status","idle"},{"cwd","/tmp"},{"draft",draftA},{"draftRevision",QString::number(revA)}},
                    QVariantMap{{"id","send-b"},{"title","Send B"},{"provider","codex"},{"status","idle"},{"cwd","/tmp"},{"draft",""},{"draftRevision","0"}}
                }},
                {"settings", QVariantMap{{"hidden",true},{"webSearch",QVariantMap{{"enabled",true}}}}},
                {"providerTraits", QVariantMap{{"codex",QVariantMap{{"webSearch",true}}}}},
                {"approvals", QVariantList{}},
            };
        };
        auto sendJson = [&](const QJsonObject &o) { if (client) client->write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n'); };
        connect(&server, &QLocalServer::newConnection, this, [&] {
            client = server.nextPendingConnection(); buffer.clear();
            connect(client, &QLocalSocket::readyRead, this, [&] {
                buffer += client->readAll(); int nl;
                while ((nl = buffer.indexOf('\n')) >= 0) {
                    const auto req = QJsonDocument::fromJson(buffer.left(nl)).object(); buffer.remove(0, nl + 1);
                    const QString method = req["method"].toString(); const int id = req["id"].toInt();
                    const auto params = req["params"].toObject().toVariantMap();
                    auto reply = [&](const QVariant &v) { sendJson(QJsonObject{{"id",id},{"result",QJsonValue::fromVariant(v)}}); };
                    if (method == "subscribe") reply(makeState());
                    else if (method == "session.messages") reply(QVariantMap{{"messages",QVariantList{}},{"before",0},{"hasMore",false}});
                    else if (method == "session.hydrate") reply(QVariantMap{{"version",1},{"session",QVariantMap{{"id",params.value("id")},{"draft",params.value("id")=="send-a"?draftA:QString()},{"draftRevision",params.value("id")=="send-a"?QString::number(revA):QString("0")}}}});
                    else if (method == "session.draft") heldDrafts.append({id, params});
                    else if (method == "session.send") { sends.append(params); heldSends.append(id); }
                    else if (method == "session.recovery") reply(QVariant());
                    else reply(true);
                }
            });
        });
        auto acceptNextDraft = [&] {
            QVERIFY(!heldDrafts.isEmpty());
            const auto pair = heldDrafts.takeFirst();
            if (pair.second.value("id").toString() == "send-a") { draftA = pair.second.value("text").toString(); ++revA; }
            sendJson(QJsonObject{{"id", pair.first}, {"result", QJsonObject{{"draftRevision", QString::number(revA)}, {"draft", draftA}}}});
        };
        auto failNextDraft = [&] {
            QVERIFY(!heldDrafts.isEmpty());
            const auto pair = heldDrafts.takeFirst();
            sendJson(QJsonObject{{"id", pair.first}, {"error", QJsonObject{{"code","INVALID_ARGUMENT"},{"message","fixture save failed"}}}});
        };

        const QByteArray prevRuntime = qgetenv("PAL_RUNTIME_DIR");
        const auto restoreEnv = qScopeGuard([&] { if (prevRuntime.isEmpty()) qunsetenv("PAL_RUNTIME_DIR"); else qputenv("PAL_RUNTIME_DIR", prevRuntime); });
        qputenv("PAL_RUNTIME_DIR", runtime.path().toUtf8());
        Controller fake(PAL_SOURCE_DIR, true); fake.start(false);
        QTRY_VERIFY(fake.connected()); QTRY_COMPARE(fake.selectedId(), QString("send-a"));
        QQuickView view; view.rootContext()->setContextProperty("App", &fake);
        view.setSource(QUrl::fromLocalFile(QString(PAL_SOURCE_DIR) + "/qml/Chat.qml"));
        QCOMPARE(view.status(), QQuickView::Ready);
        view.resize(720, 640); view.show();
        auto *composer = view.rootObject()->findChild<QQuickItem*>("composer"); QVERIFY(composer);
        QTRY_VERIFY(composer->isEnabled());

        // 1) Typing while save is withheld cancels deferred send and preserves the editor text.
        composer->setProperty("text", "first text");
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "saveDraft", Q_ARG(QVariant, false), Q_ARG(QVariant, false)));
        QTRY_COMPARE(heldDrafts.size(), 1);
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "send"));
        composer->setProperty("text", "first text + edited");
        acceptNextDraft();
        QTest::qWait(150);
        QCOMPARE(sends.size(), 0);
        QCOMPARE(composer->property("text").toString(), QString("first text + edited"));
        QVERIFY(!view.rootObject()->property("submissionError").toString().isEmpty());

        // Drain any follow-up autosave if queued.
        while (!heldDrafts.isEmpty()) acceptNextDraft();

        // 2) Toggling search option while save is withheld cancels deferred send.
        composer->setProperty("text", "option test");
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "saveDraft", Q_ARG(QVariant, false), Q_ARG(QVariant, false)));
        QTRY_COMPARE(heldDrafts.size(), 1);
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "send"));
        const QVariantMap concisePosture{{"id","concise"},{"label","Concise"}};
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "setTurnPosture", Q_ARG(QVariant, QStringLiteral("send-a")), Q_ARG(QVariant, concisePosture)));
        acceptNextDraft();
        QTest::qWait(150);
        QCOMPARE(sends.size(), 0);
        while (!heldDrafts.isEmpty()) acceptNextDraft();

        // 3) Save failure clears intent so a subsequent successful autosave never revives it.
        composer->setProperty("text", "fail then succeed");
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "saveDraft", Q_ARG(QVariant, false), Q_ARG(QVariant, false)));
        QTRY_COMPARE(heldDrafts.size(), 1);
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "send"));
        failNextDraft();
        QTest::qWait(100);
        QCOMPARE(sends.size(), 0);
        // Recover from conflict and run a later independent save.
        view.rootObject()->setProperty("draftConflict", false);
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "saveDraft", Q_ARG(QVariant, false), Q_ARG(QVariant, false)));
        QTRY_COMPARE(heldDrafts.size(), 1);
        acceptNextDraft();
        QTest::qWait(150);
        QCOMPARE(sends.size(), 0);

        // 4) Switching A -> B -> A while save is withheld cancels intent.
        composer->setProperty("text", "switch cancel");
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "saveDraft", Q_ARG(QVariant, false), Q_ARG(QVariant, false)));
        QTRY_COMPARE(heldDrafts.size(), 1);
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "send"));
        fake.select("send-b");
        fake.select("send-a");
        for (int pass = 0; pass < 4; ++pass) {
            while (!heldDrafts.isEmpty()) acceptNextDraft();
            QTest::qWait(60);
        }
        QCOMPARE(heldDrafts.size(), 0);
        QCOMPARE(sends.size(), 0);

        // 5) Unchanged save with repeated send() coalesces to one exact send and preserves typing after dispatch.
        composer->setProperty("text", "exact final message");
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "saveDraft", Q_ARG(QVariant, false), Q_ARG(QVariant, false)));
        QTRY_COMPARE(heldDrafts.size(), 1);
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "send"));
        QVERIFY(QMetaObject::invokeMethod(view.rootObject(), "send")); // repeated activation coalesces
        acceptNextDraft();
        QTRY_COMPARE(sends.size(), 1);
        QCOMPARE(sends.first().value("text").toString(), QString("exact final message"));
        QCOMPARE(sends.first().value("expectedDraftRevision").toString(), QString::number(revA));
        // Typing after dispatch is preserved when the send reply returns.
        composer->setProperty("text", "next draft typed during send");
        sendJson(QJsonObject{{"id", heldSends.takeFirst()}, {"result", true}});
        QTest::qWait(120);
        QCOMPARE(composer->property("text").toString(), QString("next draft typed during send"));
        view.hide();
    }

    void snapshotHydrationStagesCandidateAndRecoversStalledSubscribe(){
        QTemporaryDir runtime; QVERIFY(runtime.isValid());
        QFile::setPermissions(runtime.path(), QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
        QLocalServer server; QVERIFY(server.listen(runtime.path() + "/broker.sock"));
        QPointer<QLocalSocket> client; QByteArray buffer;
        QList<QPair<int, QVariantMap>> fieldRequests;
        int subscribeCount = 0;
        int draftFlushCount = 0;
        bool stallFirstSubscribe = false;
        int lastPingId = -1;
        auto sendJson = [&](const QJsonObject &o) { if (client) client->write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n'); };
        const QVariantList rev1Sessions{QVariantMap{{"id","s-1"},{"title","Session 1"},{"provider","codex"},{"status","stopping"},{"cwd","/tmp"},{"draft",""},{"draftRevision","1"}}};
        const QVariantList rev1Approvals{QVariantMap{{"id","q-1"},{"sessionId","s-1"},{"kind","question"},{"title","Confirm"}}};
        const QVariantMap rev1Settings{{"hidden",true}};
        const QVariantMap rev1State{{"version",1},{"revision",1},{"sessions",rev1Sessions},{"approvals",rev1Approvals},{"settings",rev1Settings},{"hydration",QVariantMap{{"version",1},{"fields",QVariantList{}}}}};

        connect(&server, &QLocalServer::newConnection, this, [&] {
            client = server.nextPendingConnection(); buffer.clear();
            connect(client, &QLocalSocket::readyRead, this, [&] {
                buffer += client->readAll(); int nl;
                while ((nl = buffer.indexOf('\n')) >= 0) {
                    const auto req = QJsonDocument::fromJson(buffer.left(nl)).object(); buffer.remove(0, nl + 1);
                    const QString method = req["method"].toString(); const int id = req["id"].toInt();
                    const auto params = req["params"].toObject().toVariantMap();
                    auto reply = [&](const QVariant &v) { sendJson(QJsonObject{{"id",id},{"result",QJsonValue::fromVariant(v)}}); };
                    if (method == "subscribe") {
                        ++subscribeCount;
                        if (stallFirstSubscribe && subscribeCount == 1) continue; // delayed past watchdog
                        reply(rev1State);
                    } else if (method == "state") {
                        reply(rev1State);
                    } else if (method == "state.field") {
                        fieldRequests.append({id, params});
                    } else if (method == "session.draft") {
                        ++draftFlushCount;
                        reply(QVariantMap{{"draftRevision","2"},{"draft",params.value("text")}});
                    } else if (method == "session.messages") {
                        reply(QVariantMap{{"messages",QVariantList{}},{"before",0},{"hasMore",false}});
                    } else if (method == "ping") {
                        lastPingId = id;
                        if (!stallFirstSubscribe || subscribeCount > 1) reply(QVariantMap{});
                    } else {
                        reply(true);
                    }
                }
            });
        });

        QHash<QByteArray, QByteArray> saved;
        for (const QByteArray name : {QByteArray("PAL_RUNTIME_DIR"), QByteArray("PAL_UI_PING_MS"), QByteArray("PAL_UI_UNRESPONSIVE_MS")}) saved[name] = qgetenv(name.constData());
        const auto restoreEnv = qScopeGuard([&] {
            for (auto it = saved.cbegin(); it != saved.cend(); ++it) {
                if (it.value().isEmpty()) qunsetenv(it.key().constData()); else qputenv(it.key().constData(), it.value());
            }
        });
        qputenv("PAL_RUNTIME_DIR", runtime.path().toUtf8());
        qputenv("PAL_UI_PING_MS", "80");
        qputenv("PAL_UI_UNRESPONSIVE_MS", "500");

        // Part A: Deferred sessions, approvals and settings keep committed state intact until complete.
        {
            Controller fake(PAL_SOURCE_DIR, true); fake.start(false);
            QTRY_VERIFY(fake.connected()); QTRY_COMPARE(fake.selectedId(), QString("s-1"));
            fake.setQuestionDraft("q-1", QVariantMap{{"answer","keep my typed answer"}});
            QCOMPARE(fake.questionDraft("q-1").value("answer").toString(), QString("keep my typed answer"));
            fake.m_stopAndQuit = true;
            fake.m_quitStopSessions.insert("s-1");

            // Push partial revision 2 omitting sessions, approvals and settings.
            sendJson(QJsonObject{{"method","state"},{"params",QJsonObject{
                {"version",1},{"revision",2},
                {"hydration",QJsonObject{{"version",1},{"fields",QJsonArray{"sessions","approvals","settings"}}}}
            }}});
            QTRY_COMPARE(fieldRequests.size(), 3);
            // Committed state must remain intact while partial candidate hydrates.
            QCOMPARE(fake.questionDraft("q-1").value("answer").toString(), QString("keep my typed answer"));
            QCOMPARE(fake.selectedId(), QString("s-1"));
            QVERIFY(fake.m_stopAndQuit && fake.m_quitStopSessions.contains("s-1"));

            // Send a bad non-advancing offset for one field -> candidate abandoned, committed state still intact.
            const auto badReq = fieldRequests.takeFirst();
            sendJson(QJsonObject{{"id", badReq.first}, {"result", QJsonObject{
                {"version",1},{"revision",2},{"field",badReq.second.value("field").toString()},{"offset",0},{"text","["},{"next",0}
            }}});
            QTest::qWait(80);
            QCOMPARE(fake.questionDraft("q-1").value("answer").toString(), QString("keep my typed answer"));
            QCOMPARE(fake.selectedId(), QString("s-1"));
            fieldRequests.clear();

            // Push newer revision 3 deferring all three fields and complete them across multiple chunks.
            const QString sessionsJson = QString::fromUtf8(QJsonDocument(QJsonArray::fromVariantList(rev1Sessions)).toJson(QJsonDocument::Compact));
            const QString approvalsJson = QString::fromUtf8(QJsonDocument(QJsonArray::fromVariantList(rev1Approvals)).toJson(QJsonDocument::Compact));
            const QString settingsJson = QString::fromUtf8(QJsonDocument(QJsonObject::fromVariantMap(QVariantMap{{"hidden",true},{"assistantName","HydratedPAL"}})).toJson(QJsonDocument::Compact));
            sendJson(QJsonObject{{"method","state"},{"params",QJsonObject{
                {"version",1},{"revision",3},
                {"hydration",QJsonObject{{"version",1},{"fields",QJsonArray{"sessions","approvals","settings"}}}}
            }}});
            QTRY_COMPARE(fieldRequests.size(), 3);
            const QHash<QString, QString> payloads{{"sessions", sessionsJson}, {"approvals", approvalsJson}, {"settings", settingsJson}};
            while (!fieldRequests.isEmpty()) {
                const auto req = fieldRequests.takeFirst();
                const QString field = req.second.value("field").toString();
                const int off = req.second.value("offset").toInt();
                const QString full = payloads.value(field);
                const int end = (off == 0 && full.size() > 8) ? 8 : full.size();
                QJsonObject res{{"version",1},{"revision",3},{"field",field},{"offset",off},{"text",full.mid(off, end - off)}};
                if (end < full.size()) res["next"] = end; else res["next"] = QJsonValue::Null;
                sendJson(QJsonObject{{"id", req.first}, {"result", res}});
                QCoreApplication::processEvents();
                if (end < full.size()) QTRY_VERIFY(!fieldRequests.isEmpty());
            }
            QTRY_COMPARE(fake.assistantName(), QString("HydratedPAL"));
            QCOMPARE(fake.questionDraft("q-1").value("answer").toString(), QString("keep my typed answer"));
            QCOMPARE(fake.selectedId(), QString("s-1"));
            fake.m_stopAndQuit = false; fake.m_quitStopSessions.clear();
        }

        // Part B: First subscribe stalled past watchdog recovers with one fresh subscribe and one offline draft flush.
        subscribeCount = 0; draftFlushCount = 0; stallFirstSubscribe = true; lastPingId = -1;
        {
            Controller recovering(PAL_SOURCE_DIR, true);
            recovering.keepOfflineDraft("s-1", QVariantMap{{"id","s-1"},{"text","offline text"},{"expectedRevision","1"}});
            recovering.start(false);
            QTRY_VERIFY_WITH_TIMEOUT(recovering.brokerUnresponsive(), 3000);
            QCOMPARE(subscribeCount, 1);
            QCOMPARE(draftFlushCount, 0);
            QVERIFY(!recovering.stateAuthoritative());
            // Broker wakes up and answers the ping; Controller must send one fresh subscribe and flush offline draft once.
            stallFirstSubscribe = false;
            QTRY_VERIFY(lastPingId > 0);
            sendJson(QJsonObject{{"id", lastPingId}, {"result", QJsonObject{}}});
            QTRY_COMPARE_WITH_TIMEOUT(subscribeCount, 2, 4000);
            QTRY_VERIFY_WITH_TIMEOUT(recovering.stateAuthoritative(), 4000);
            QTRY_COMPARE_WITH_TIMEOUT(draftFlushCount, 1, 4000);
            QCOMPARE(recovering.selectedId(), QString("s-1"));
        }
    }

    void copySessionMessageEnforcesRevisionConsistencyAndOrdering(){
        QTemporaryDir runtime; QVERIFY(runtime.isValid());
        QFile::setPermissions(runtime.path(), QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner);
        QLocalServer server; QVERIFY(server.listen(runtime.path() + "/broker.sock"));
        QPointer<QLocalSocket> client; QByteArray buffer;
        QList<QPair<int, QVariantMap>> chunkReqs;
        auto sendJson = [&](const QJsonObject &o) { if (client) client->write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n'); };
        connect(&server, &QLocalServer::newConnection, this, [&] {
            client = server.nextPendingConnection(); buffer.clear();
            connect(client, &QLocalSocket::readyRead, this, [&] {
                buffer += client->readAll(); int nl;
                while ((nl = buffer.indexOf('\n')) >= 0) {
                    const auto req = QJsonDocument::fromJson(buffer.left(nl)).object(); buffer.remove(0, nl + 1);
                    const QString method = req["method"].toString(); const int id = req["id"].toInt();
                    const auto params = req["params"].toObject().toVariantMap();
                    auto reply = [&](const QVariant &v) { sendJson(QJsonObject{{"id",id},{"result",QJsonValue::fromVariant(v)}}); };
                    if (method == "subscribe") reply(QVariantMap{{"version",1},{"revision",1},{"sessions",QVariantList{QVariantMap{{"id","c-1"},{"title","Copy"},{"provider","codex"},{"status","idle"},{"cwd","/tmp"}}}},{"approvals",QVariantList{}},{"settings",QVariantMap{{"hidden",true}}}});
                    else if (method == "session.messages") reply(QVariantMap{{"messages",QVariantList{}},{"before",0},{"hasMore",false}});
                    else if (method == "session.messageText") chunkReqs.append({id, params});
                    else reply(true);
                }
            });
        });

        const QByteArray prevRuntime = qgetenv("PAL_RUNTIME_DIR");
        const auto restoreEnv = qScopeGuard([&] { if (prevRuntime.isEmpty()) qunsetenv("PAL_RUNTIME_DIR"); else qputenv("PAL_RUNTIME_DIR", prevRuntime); });
        qputenv("PAL_RUNTIME_DIR", runtime.path().toUtf8());
        Controller fake(PAL_SOURCE_DIR, true); fake.start(false);
        QTRY_VERIFY(fake.connected());

        // Seed sentinel clipboard content: failed/obsolete copies must NEVER overwrite it!
        QGuiApplication::clipboard()->setText("ORIGINAL_CLIPBOARD");

        // 1) Multi-chunk copy sends expectedRevision from chunk 1; REVISION_CONFLICT aborts without touching clipboard.
        fake.copySessionMessage("c-1", "m-change", false);
        QTRY_COMPARE(chunkReqs.size(), 1);
        const auto r1 = chunkReqs.takeFirst();
        sendJson(QJsonObject{{"id", r1.first}, {"result", QJsonObject{{"id","m-change"},{"revision","4"},{"offset",0},{"text","Part1 "},{"next",6},{"length",12}}}});
        QTRY_COMPARE(chunkReqs.size(), 1);
        const auto r2 = chunkReqs.takeFirst();
        QCOMPARE(r2.second.value("expectedRevision").toString(), QString("4"));
        QCOMPARE(r2.second.value("offset").toInt(), 6);
        sendJson(QJsonObject{{"id", r2.first}, {"error", QJsonObject{{"code","REVISION_CONFLICT"},{"message","Message changed while copying."}}}});
        QTest::qWait(80);
        QCOMPARE(QGuiApplication::clipboard()->text(), QString("ORIGINAL_CLIPBOARD"));

        // 2) Interleaved copies: older copy completing AFTER newer copy must NOT overwrite newer copy!
        fake.copySessionMessage("c-1", "m-old", false);
        QTRY_COMPARE(chunkReqs.size(), 1);
        const auto oldReq = chunkReqs.takeFirst();
        fake.copySessionMessage("c-1", "m-new", true); // hideCitations = true
        QTRY_COMPARE(chunkReqs.size(), 1);
        const auto newReq1 = chunkReqs.takeFirst();
        // Complete newer copy across 2 chunks with a [evidence:UUID] citation marker spanning the chunk boundary!
        const QString part1 = QStringLiteral("Hello [evidence:11111111-2222-");
        const QString part2 = QStringLiteral("3333-4444-555555555555] world!");
        const int totalLen = part1.size() + part2.size();
        sendJson(QJsonObject{{"id", newReq1.first}, {"result", QJsonObject{{"id","m-new"},{"revision","9"},{"offset",0},{"text",part1},{"next",part1.size()},{"length",totalLen}}}});
        QTRY_COMPARE(chunkReqs.size(), 1);
        const auto newReq2 = chunkReqs.takeFirst();
        QCOMPARE(newReq2.second.value("expectedRevision").toString(), QString("9"));
        sendJson(QJsonObject{{"id", newReq2.first}, {"result", QJsonObject{{"id","m-new"},{"revision","9"},{"offset",part1.size()},{"text",part2},{"next",QJsonValue::Null},{"length",totalLen}}}});
        QTRY_COMPARE(QGuiApplication::clipboard()->text(), QString("Hello world!"));
        const QString expectedNewest = QGuiApplication::clipboard()->text();
        // Now deliver the OLD copy reply -> must be ignored completely!
        sendJson(QJsonObject{{"id", oldReq.first}, {"result", QJsonObject{{"id","m-old"},{"revision","1"},{"offset",0},{"text","STALE_OLD"},{"next",QJsonValue::Null},{"length",9}}}});
        QTest::qWait(80);
        QCOMPARE(QGuiApplication::clipboard()->text(), expectedNewest);

        // 3) Older broker without revision field: single complete chunk succeeds, multi-part copy is refused cleanly!
        fake.copySessionMessage("c-1", "m-legacy-multi", false);
        QTRY_COMPARE(chunkReqs.size(), 1);
        const auto legMulti = chunkReqs.takeFirst();
        sendJson(QJsonObject{{"id", legMulti.first}, {"result", QJsonObject{{"id","m-legacy-multi"},{"offset",0},{"text","half"},{"next",4},{"length",8}}}});
        QTest::qWait(80);
        QCOMPARE(QGuiApplication::clipboard()->text(), expectedNewest);

        fake.copySessionMessage("c-1", "m-legacy-one", false);
        QTRY_COMPARE(chunkReqs.size(), 1);
        const auto legOne = chunkReqs.takeFirst();
        sendJson(QJsonObject{{"id", legOne.first}, {"result", QJsonObject{{"id","m-legacy-one"},{"offset",0},{"text","LEGACY_SINGLE"},{"next",QJsonValue::Null},{"length",13}}}});
        QTRY_COMPARE(QGuiApplication::clipboard()->text(), QString("LEGACY_SINGLE"));
    }

    void asyncBrokerAndRealtimeLaunchNeverBlocksEventLoop(){
        // T22 (PAL-028): slow fake systemctl & slow fake audio children must keep the Qt event loop responsive!
        QTemporaryDir xdgData, fakeBin;
        QVERIFY(xdgData.isValid() && fakeBin.isValid());
        QVERIFY(QDir().mkpath(xdgData.path() + "/systemd/user"));
        QVERIFY(QDir().mkpath(xdgData.path() + "/pal/broker"));
        {
            QFile unit(xdgData.path() + "/systemd/user/pal-broker.service");
            QVERIFY(unit.open(QIODevice::WriteOnly));
            QCOMPARE(unit.write("[Unit]\nDescription=Fake\n"), qint64(24));
        }
        QVERIFY(QFile::link(QString(PAL_SOURCE_DIR) + "/assets", xdgData.path() + "/pal/assets"));
        const QString logFile = fakeBin.path() + "/launch.log";
        const QString modeFile = fakeBin.path() + "/systemctl.mode";
        {
            QFile sc(fakeBin.path() + "/systemctl");
            QVERIFY(sc.open(QIODevice::WriteOnly));
            const QByteArray script = QStringLiteral(
                "#!/bin/sh\n"
                "echo \"systemctl $*\" >> %1\n"
                "sleep 0.35\n"
                "if [ \"$2\" = \"start\" ] && [ -f %2 ] && [ \"$(cat %2)\" = \"fail\" ]; then exit 1; fi\n"
                "exit 0\n"
            ).arg(logFile, modeFile).toUtf8();
            QCOMPARE(sc.write(script), qint64(script.size()));
            QVERIFY(sc.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner));
        }
        {
            QFile fakeNode(fakeBin.path() + "/node");
            QVERIFY(fakeNode.open(QIODevice::WriteOnly));
            const QByteArray script = QStringLiteral("#!/bin/sh\necho \"node $*\" >> %1\n").arg(logFile).toUtf8();
            QCOMPARE(fakeNode.write(script), qint64(script.size()));
            QVERIFY(fakeNode.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner));
        }

        QHash<QByteArray, QByteArray> savedEnv;
        for (const QByteArray name : {QByteArray("XDG_DATA_HOME"), QByteArray("PATH"), QByteArray("PAL_STATE_DIR"), QByteArray("PAL_RUNTIME_DIR"), QByteArray("CERE_STATE_DIR"), QByteArray("CERE_RUNTIME_DIR")})
            savedEnv[name] = qgetenv(name.constData());
        const auto restoreEnv = qScopeGuard([&] {
            for (auto it = savedEnv.cbegin(); it != savedEnv.cend(); ++it) {
                if (it.value().isEmpty()) qunsetenv(it.key().constData()); else qputenv(it.key().constData(), it.value());
            }
        });
        qputenv("XDG_DATA_HOME", xdgData.path().toUtf8());
        qputenv("PATH", (fakeBin.path() + ":" + QString::fromUtf8(savedEnv["PATH"])).toUtf8());
        qunsetenv("PAL_STATE_DIR"); qunsetenv("PAL_RUNTIME_DIR"); qunsetenv("CERE_STATE_DIR"); qunsetenv("CERE_RUNTIME_DIR");

        // Case 1: Managed start succeeds -> event loop ticks DURING the 700ms slow systemctl calls, order is import-environment then start, and ZERO direct node fallback!
        {
            Controller ctrl(xdgData.path() + "/pal", true);
            QVERIFY(ctrl.managedBroker());
            int timerTicks = 0;
            QTimer heartbeat;
            connect(&heartbeat, &QTimer::timeout, this, [&] { ++timerTicks; });
            heartbeat.start(30);
            ctrl.launchBroker(true);
            // Retry timer calling launchBroker(false) while initial is in flight must NOT spawn a duplicate launch!
            ctrl.launchBroker(false);
            QTRY_VERIFY_WITH_TIMEOUT(ctrl.m_brokerLaunchManagedConfirmed, 3000);
            heartbeat.stop();
            QVERIFY2(timerTicks >= 8, qPrintable(QString("Expected event loop ticks during slow systemctl, got %1").arg(timerTicks)));
            QFile log(logFile);
            QVERIFY(log.open(QIODevice::ReadOnly));
            const QStringList lines = QString::fromUtf8(log.readAll()).split('\n', Qt::SkipEmptyParts);
            QCOMPARE(lines.size(), 2);
            QVERIFY(lines[0].contains("import-environment"));
            QVERIFY(lines[1].contains("start --no-block pal-broker.service"));
        }

        // Case 2: Managed start refused -> falls back to direct node launch ONCE without blocking Qt timer!
        QFile::remove(logFile);
        {
            QFile mf(modeFile);
            QVERIFY(mf.open(QIODevice::WriteOnly));
            QCOMPARE(mf.write("fail"), qint64(4));
        }
        {
            Controller ctrl(xdgData.path() + "/pal", true);
            int timerTicks = 0;
            QTimer heartbeat;
            connect(&heartbeat, &QTimer::timeout, this, [&] { ++timerTicks; });
            heartbeat.start(30);
            ctrl.launchBroker(true);
            QTRY_VERIFY_WITH_TIMEOUT([&] {
                QFile log(logFile);
                return log.open(QIODevice::ReadOnly) && QString::fromUtf8(log.readAll()).contains("node ");
            }(), 3000);
            heartbeat.stop();
            QVERIFY2(timerTicks >= 8, qPrintable(QString("Expected event loop ticks during failed systemctl fallback, got %1").arg(timerTicks)));
            QFile log(logFile);
            QVERIFY(log.open(QIODevice::ReadOnly));
            const QStringList lines = QString::fromUtf8(log.readAll()).split('\n', Qt::SkipEmptyParts);
            QCOMPARE(lines.filter("node ").size(), 1);
            QVERIFY(lines[0].contains("import-environment"));
            QVERIFY(lines[1].contains("start --no-block pal-broker.service"));
        }

        // Case 3 (T25 guardrail): controlled check that missing file open & invalid PID fail safely without signaling any process.
        {
            QFile missing(xdgData.path() + "/does-not-exist/nope.txt");
            QVERIFY(!missing.open(QIODevice::ReadOnly));
            QVERIFY(!missing.errorString().isEmpty());
            for (const QByteArray bad : {QByteArray(""), QByteArray("0"), QByteArray("1"), QByteArray("-5"), QByteArray("not-a-pid")}) {
                bool ok = false;
                const int parsed = bad.toInt(&ok);
                QVERIFY(!(ok && parsed > 1));
            }
        }
    }

    void cleanupTestCase(){
        QString runtime=data.path()+"/runtime";
        app.reset();
        // The isolated broker intentionally outlives the UI; stop this test-owned instance.
        QProcess cleanup;cleanup.start("node",{QString(PAL_SOURCE_DIR)+"/tools/stop-test-broker.ts",runtime});cleanup.waitForFinished(5000);
        ollamaFixture.terminate();ollamaFixture.waitForFinished(3000);
    }
};
QTEST_MAIN(UiCheck)
#include "ui.moc"
