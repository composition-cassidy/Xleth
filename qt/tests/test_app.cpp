// The whole app with the real engine, on a marked copy of a project (run.ps1). One engine serves several tests, in order.
#include "ValueControl.h"
#include "App.h"
#include "Engine.h"
#include "Frames.h"
#include "Keys.h"
#include "Preview.h"
#include <QDirIterator>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <windows.h>

struct AppTest { static Engine &engine(App &app) { return *app.project()->m_engine; } };

// Every file in the Electron app's folder, with its time and size.
static QStringList electronFiles()
{
    QStringList all;
    QDirIterator files(qEnvironmentVariable("APPDATA") + "/xleth-ui", QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (files.hasNext()) { const QFileInfo f = files.nextFileInfo(); all += QString("%1 %2 %3").arg(f.filePath()).arg(f.size()).arg(f.lastModified().toMSecsSinceEpoch()); }
    return all;
}

static void holdEngine(qint64 pid, bool hold)  // as if it hung
{
    using Call = LONG(NTAPI *)(HANDLE);
    const HMODULE nt = GetModuleHandleW(L"ntdll");
    const HANDLE process = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, DWORD(pid));
    reinterpret_cast<Call>(reinterpret_cast<void *>(GetProcAddress(nt, hold ? "NtSuspendProcess" : "NtResumeProcess")))(process);
    CloseHandle(process);
}

class AppRun : public QObject {
    Q_OBJECT
    const QString folder = QDir::cleanPath(qEnvironmentVariable("XLETH_TEST_PROJECT")), other = QDir::cleanPath(qEnvironmentVariable("XLETH_TEST_OTHER"));
    QStringList electronBefore;
    std::unique_ptr<QTemporaryDir> data;
    std::unique_ptr<App> app;
    std::unique_ptr<QQmlApplicationEngine> qml;
    QQuickWindow *window = nullptr;
    Preview *preview = nullptr;
    Project *project = nullptr;

    QString electronSettings() const { return data->filePath("electron.json"); }
    Engine &engine() { return AppTest::engine(*app); }
    // Waits for everything sent so far.
    QJsonValue ask(const QString &method, const QJsonArray &args = {})
    {
        QJsonValue result;
        bool done = false;
        engine().call(method, args, [&](const QJsonValue &r, const QString &) { result = r; done = true; });
        return QTest::qWaitFor([&] { return done; }, 30000) ? result : QJsonValue("no answer");
    }
    QByteArray picture() { const QMutexLocker lock(&preview->probe->mutex); return preview->probe->shown; }
    void still()
    {
        qint64 last = -1;
        QElapsedTimer timer; timer.start();
        for (int same = 0; same < 6 && timer.elapsed() < 20000; QTest::qWait(50)) {
            const qint64 now = project->frames()->newest();
            same = now == last ? same + 1 : 0;
            last = now;
        }
        if (timer.elapsed() >= 20000) qWarning("the engine keeps making pictures while nothing plays");
    }
    void key(Qt::Key k, Qt::KeyboardModifiers m = {}) { QTest::keyClick(window, k, m); }
    QJsonObject saved(const QString &dir) { QFile f(dir + "/project.json"); return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject(); }
    double bpm() { return ask("timeline_getBPM").toDouble(); }

    // The picture in the window is the engine's, every pixel. Only while nothing plays.
    void comparePicture()
    {
        QVERIFY2(window->isExposed(), "the window was minimized or hidden: leave it alone while the tests run");
        still();
        window->setProperty("previewHeight", 540 / window->effectiveDevicePixelRatio());
        const double dpr = window->effectiveDevicePixelRatio();
        QTRY_COMPARE((preview->size() * dpr).toSize(), QSize(960, 540));
        QTest::qWait(100);
        const QImage grab = window->grabWindow().convertToFormat(QImage::Format_RGB32);
        const QPointF exact = preview->mapToScene({0, 0}) * dpr;
        const QPoint at = exact.toPoint();
        QVERIFY(QLineF(exact, at).length() < 0.02);  // on whole screen pixels
        QByteArray from;
        xleth::preview::Picture details;
        QVERIFY(project->frames()->read(from, details) > 0);
        QCOMPARE(QSize(int(details.width), int(details.height)), QSize(960, 540));
        int wrong = 0, lit = 0;
        for (int y = 0; y < 540; ++y) {
            const auto *a = reinterpret_cast<const quint32 *>(grab.constScanLine(at.y() + y)) + at.x();
            const auto *b = reinterpret_cast<const quint32 *>(from.constData() + qsizetype(y) * details.stride);
            for (int x = 0; x < 960; ++x) { wrong += (a[x] ^ b[x]) & 0xFFFFFF ? 1 : 0; lit += b[x] & 0xFFFFFF ? 1 : 0; }
        }
        QCOMPARE(wrong, 0);
        QVERIFY(lit > 10000);
    }
    void restartAndCompare(double beat, const QByteArray &before)
    {
        const qint64 old = engine().pid();
        QVERIFY(window->findChild<QQuickItem *>("restart")->isVisible());
        QTest::mouseClick(window, Qt::LeftButton, {}, window->findChild<QQuickItem *>("restart")->mapToScene({10, 10}).toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(project->state(), Project::Open, 90000);
        QVERIFY(engine().pid() != old);
        QCOMPARE(project->folder(), folder);
        ask("transport_getState");
        QVERIFY2(std::abs(project->beat() - beat) < 0.01, qPrintable(QString("%1 for %2").arg(project->beat()).arg(beat)));
        // Fails now and then, and rightly: the engine sometimes draws each video's stand-in still after opening and never
        // the real picture (QT_PARITY.md, Part 4). Not QTRY_VERIFY: that counts its tries, not the time, and this one took 7 minutes to say no.
        if (!before.isEmpty()) QVERIFY2(QTest::qWaitFor([&] { return picture() == before; }, 20000), "another picture than before the engine stopped, and it stays");
        comparePicture();
    }
    void killEngine()
    {
        QProcess::execute("taskkill", {"/f", "/pid", QString::number(engine().pid())});
        QTRY_COMPARE_WITH_TIMEOUT(project->state(), Project::Stopped, 5000);
        QVERIFY(window->findChild<QQuickItem *>("cover")->isVisible());
    }

private slots:
    void initTestCase()
    {
        for (const QString &f : {folder, other}) QVERIFY2(QFile::exists(f + "/XLETH-TEST-COPY"), "not a marked test copy: use run.ps1");
        electronBefore = electronFiles();
        data = std::make_unique<QTemporaryDir>();
        QFile settings(electronSettings());
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write(R"({"spacebarMode":"play-stop","autosaveInterval":0,"previewResolutionScale":1,"previewResolutionAutoMode":false})");
        settings.close();
        for (const char *weight : {"Medium", "SemiBold"}) QFontDatabase::addApplicationFont(QString(":/fonts/Barlow-%1.ttf").arg(weight));
        openApp();
        engine().call("audio_setMasterVolume", {0});
        QCOMPARE(ask("project_save"), true);  // stays silent after a restart too
        QTRY_VERIFY(!project->dirty());
        app->openFolder(folder);              // opened again there is no undo history, so undoing cannot bring the sound back
        QTRY_COMPARE(project->state(), Project::Opening);
        QTRY_COMPARE_WITH_TIMEOUT(project->state(), Project::Open, 90000);
        QTRY_VERIFY(!project->canUndo());
    }

    void opened()
    {
        QTRY_VERIFY(project->length() > 50);
        QVERIFY(window->title().startsWith(QDir(folder).dirName()));
        project->seek(project->length() / 2);
        comparePicture();
        window->grabWindow().save(QString("%1/build/results/app at %2%.png").arg(XLETH_QT_DIR).arg(window->effectiveDevicePixelRatio() * 100));
    }

    void playSeekStop()
    {
        const double from = project->beat();
        key(Qt::Key_Space);
        QVERIFY(project->playing());
        { const QMutexLocker lock(&preview->probe->mutex); preview->probe->pickedUp.clear(); }
        QTest::qWait(1500);
        QVERIFY(project->playing());
        QVERIFY(std::abs((project->beat() - from) * 60 / project->bpm() - 1.5) < 0.2);
        { const QMutexLocker lock(&preview->probe->mutex); QVERIFY(preview->probe->pickedUp.size() > 20); }
        key(Qt::Key_Space);                        // play-stop: back to where it began
        QVERIFY(!project->playing());
        QCOMPARE(project->beat(), from);
        ask("transport_getState");
        QCOMPARE(project->beat(), from);

        project->togglePlaying();
        QTest::qWait(500);
        project->togglePlaying();                  // pause stays
        ask("transport_getState");
        const double held = project->beat();
        QVERIFY(!project->playing() && held > from);
        QTest::qWait(300);
        QCOMPARE(project->beat(), held);
        comparePicture();

        project->togglePlaying();
        for (int i = 0; i < 30; ++i) { project->seek(10 + i); QTest::qWait(3); }  // as the strip does in a drag
        ask("transport_getState");
        ask("transport_getState");
        QVERIFY(project->playing());
        QVERIFY2(project->beat() >= 38.5 && project->beat() < 41, qPrintable(QString::number(project->beat())));
        key(Qt::Key_Home);
        ask("transport_getState");
        QVERIFY(!project->playing());
        QCOMPARE(project->beat(), 0);
        QCOMPARE(ask("transport_getState")["rawPositionBeats"].toDouble(), 0);
    }

    void clickOnTheStrip()
    {
        QQuickItem *strip = window->findChild<QQuickItem *>("strip");
        QTest::mouseClick(window, Qt::LeftButton, {}, strip->mapToScene({strip->width() / 2, strip->height() / 2}).toPoint());
        QVERIFY(std::abs(project->beat() / project->length() - 0.5) < 0.01);
        ask("transport_getState");
        QVERIFY(std::abs(project->beat() / project->length() - 0.5) < 0.01);
    }

    void undoRightAfterAnEdit()
    {
        const double before = bpm();
        engine().call("timeline_setBPM", {before + 10});
        key(Qt::Key_Z, Qt::ControlModifier);
        QTRY_VERIFY(app->note().startsWith("Undo: "));
        qInfo("%s", qPrintable(app->note()));
        QCOMPARE(bpm(), before);
        QTRY_VERIFY(project->canRedo());
        key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(app->note().startsWith("Redo: "));
        QCOMPARE(bpm(), before + 10);
        QTRY_VERIFY(project->dirty() && window->title().contains('*'));
        for (int i = 0; i < 12; ++i) key(Qt::Key_Z, Qt::ControlModifier);  // held down
        QTRY_COMPARE(app->note(), "Nothing to undo");
        QTRY_VERIFY(!project->canUndo());
        QTRY_VERIFY(!project->dirty());
    }

    void oneDragIsOneStep()
    {
        const QJsonObject track = ask("timeline_getTracks").toArray()[0].toObject();
        const auto volume = [&] { return ask("timeline_getTracks").toArray()[0].toObject()["volume"].toDouble(); };
        const double before = track["volume"].toDouble();
        Slider slider(window->contentItem());
        slider.setZ(1);
        slider.setSize({212, 24});               // 200 pixels from 0 to 2
        slider.setProperty("to", 2.0);
        slider.setPosition({40, window->height() - 80.0});
        slider.setValue(before);
        const auto send = [&](double v) { slider.setValue(v); engine().call("audio_setTrackVolume", {track["id"], v}); };
        connect(&slider, &ValueControl::change, this, send);
        connect(&slider, &ValueControl::commit, this, send);
        const QPoint at = slider.mapToScene({100, 12}).toPoint();
        const auto move = [&](int x) {
            QMouseEvent event(QEvent::MouseMove, QPointF(at + QPoint(x, 0)), window->mapToGlobal(QPointF(at + QPoint(x, 0))), Qt::NoButton, Qt::LeftButton, {});
            QCoreApplication::sendEvent(window, &event);
        };
        QTest::mousePress(window, Qt::LeftButton, {}, at);
        for (const int x : {-20, -40}) {
            move(x);
            QTest::qWait(1200);  // held still for longer than the engine waits without a drag
        }
        move(-60);
        QTest::mouseRelease(window, Qt::LeftButton, {}, at - QPoint(60, 0));
        QTest::qWait(50);
        QVERIFY2(std::abs(volume() - (before - 0.6)) < 1e-6, qPrintable(QString::number(volume())));
        project->undo();
        QCOMPARE(volume(), before);
        QTRY_VERIFY(!project->dirty());

        slider.setValue(before);                 // Escape half way puts the old value back
        QTest::mousePress(window, Qt::LeftButton, {}, at);
        move(-50);
        QTRY_VERIFY(std::abs(volume() - before) > 0.1);
        key(Qt::Key_Escape);
        QTest::mouseRelease(window, Qt::LeftButton, {}, at);
        QTest::qWait(50);
        QCOMPARE(volume(), before);
    }

    void save()
    {
        const double before = bpm();
        engine().call("timeline_setBPM", {before + 1});
        QTRY_VERIFY(project->dirty());
        key(Qt::Key_S, Qt::ControlModifier);
        QTRY_COMPARE(app->note(), "Saved");
        QTRY_VERIFY(!project->dirty());
        QCOMPARE(saved(folder)["bpm"].toDouble(), before + 1);
    }

    void saveThatFails()
    {
        engine().call("timeline_setBPM", {bpm() + 1});
        const HANDLE lock = CreateFileW(reinterpret_cast<LPCWSTR>((folder + "/project.json").utf16()), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        app->save();
        QTRY_VERIFY(app->note().contains("was not saved"));
        QVERIFY(app->noteIsError() && ask("project_isDirty").toBool());
        CloseHandle(lock);
        window->grabWindow().save(QString("%1/build/results/not saved at %2%.png").arg(XLETH_QT_DIR).arg(window->effectiveDevicePixelRatio() * 100));
        app->dismissNote();
        app->save();
        QTRY_VERIFY(!project->dirty());
    }

    void unsavedChanges()
    {
        QSignalSpy quit(app.get(), &App::quit);
        const auto edit = [&] { engine().call("timeline_setBPM", {bpm() + 1}); };
        edit();
        window->close();  // right after the edit, before the engine has said "unsaved"
        QVERIFY(window->isVisible());
        QTRY_VERIFY(app->asking());
        QCOMPARE(app->answers(), (QStringList{"Save", "Discard", "Cancel"}));
        QTest::qWait(300);
        window->grabWindow().save(QString("%1/build/results/question at %2%.png").arg(XLETH_QT_DIR).arg(window->effectiveDevicePixelRatio() * 100));
        QCOMPARE(window->activeFocusItem()->property("text").toString(), "Save");

        project->seek(20);
        key(Qt::Key_Space);                        // also with a question open
        QVERIFY(project->playing() && app->asking());
        key(Qt::Key_Space);
        QVERIFY(!project->playing());
        key(Qt::Key_Z, Qt::ControlModifier);       // nothing behind it reacts
        QVERIFY(ask("project_isDirty").toBool());
        key(Qt::Key_Escape);
        QVERIFY(!app->asking() && window->isVisible() && quit.isEmpty());

        // Opening another: Cancel, then Save with Enter.
        app->openFolder(other);
        QTRY_VERIFY(app->asking());
        app->answer(2);
        QCOMPARE(project->folder(), folder);
        const double tempo = bpm();
        app->openFolder(other);
        QTRY_VERIFY(app->asking());
        QTest::qWait(300);
        key(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(project->folder() == other && project->state() == Project::Open, 60000);
        QCOMPARE(saved(folder)["bpm"].toDouble(), tempo);
        QCOMPARE(project->beat(), 0);

        // And back, with Discard.
        edit();
        const double unsaved = bpm();
        app->openFolder(folder);
        QTRY_VERIFY(app->asking());
        app->answer(1);
        QTRY_VERIFY_WITH_TIMEOUT(project->folder() == folder && project->state() == Project::Open, 60000);
        QVERIFY(saved(other)["bpm"].toDouble() != unsaved);

        // Closing: Save, and nothing to save.
        edit();
        app->close();
        QTRY_VERIFY(app->asking());
        app->answer(1);
        QCOMPARE(quit.size(), 1);
        QVERIFY(app->close());
    }

    void windowsShutsDown()
    {
        project->stop();  // the close was agreed to, so that app has ended
        qml.reset();
        openApp();
        const HWND handle = reinterpret_cast<HWND>(window->winId());
        QCOMPARE(SendMessageW(handle, WM_QUERYENDSESSION, 0, 0), 1);  // nothing unsaved: go ahead
        SendMessageW(handle, WM_ENDSESSION, FALSE, 0);
        engine().call("timeline_setBPM", {150});
        QCOMPARE(SendMessageW(handle, WM_QUERYENDSESSION, 0, 0), 0);
        SendMessageW(handle, WM_ENDSESSION, FALSE, 0);
        QTRY_VERIFY(app->asking());
        QCOMPARE(app->question(), "You have unsaved changes.");
        app->answer(2);
        project->undo();
        QTRY_VERIFY(!project->dirty());
    }

    void notAProject()
    {
        QTemporaryDir empty;
        app->openFolder(empty.path());
        QVERIFY(app->question().endsWith("cannot be opened."));
        app->answer(0);
        QFile file(empty.filePath("project.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"({"sources":[{"path":"\\\\somebody\\clips\\a.mp4"}]})");
        file.close();
        app->openFolder(empty.path());
        QVERIFY(app->question().contains("somebody"));
        QTest::qWait(300);
        key(Qt::Key_Return);                       // Cancel is the answer that Enter gives
        QVERIFY(!app->asking());
        QTest::qWait(200);
        QCOMPARE(project->folder(), folder);
        QCOMPARE(project->state(), Project::Open);
    }

    void engineKilledWhileStopped()
    {
        project->seek(project->length() / 3);
        ask("transport_getState");
        still();
        const QByteArray before = picture();
        const double at = project->beat();
        killEngine();
        QTest::qWait(200);
        QCOMPARE(picture(), before);               // the last one stays
        window->grabWindow().save(QString("%1/build/results/stopped at %2%.png").arg(XLETH_QT_DIR).arg(window->effectiveDevicePixelRatio() * 100));
        restartAndCompare(at, before);
    }

    void engineKilledWhilePlaying()
    {
        project->play();
        QTest::qWait(1000);
        QVERIFY(project->playing());
        killEngine();
        QVERIFY(!project->playing());
        restartAndCompare(project->beat(), {});
        project->play();
        QTest::qWait(700);
        ask("transport_getState");
        QVERIFY(project->playing());
        project->stopPlaying();
    }

    void engineDoesNotAnswer()
    {
        engine().answerMs = 1000;
        const qint64 pid = engine().pid();
        holdEngine(pid, true);
        project->seek(8);
        QTRY_VERIFY_WITH_TIMEOUT(app->asking(), 3000);
        QCOMPARE(app->answers(), (QStringList{"Wait", "Restart the engine"}));
        app->answer(0);
        QVERIFY(!app->asking());
        QTRY_VERIFY_WITH_TIMEOUT(app->asking(), 3000);  // still nothing
        holdEngine(pid, false);
        QTRY_VERIFY(!app->asking());                    // it came back by itself
        QCOMPARE(project->state(), Project::Open);

        engine().answerMs = 30000;
        holdEngine(pid, true);
        app->close();                                   // closing must work all the same
        QTRY_VERIFY_WITH_TIMEOUT(app->asking(), 5000);
        QVERIFY(app->detail().contains("lost"));
        app->answer(1);
        engine().answerMs = 1000;
        engine().waitMore();
        QTRY_VERIFY_WITH_TIMEOUT(app->asking(), 3000);
        app->answer(1);
        QTRY_COMPARE_WITH_TIMEOUT(project->state(), Project::Stopped, 5000);
        engine().answerMs = 30000;
        restartAndCompare(8, {});
    }

    void minimized()
    {
        window->showMinimized();
        QTRY_VERIFY(!project->property("pictureVisible").toBool());
        window->showMaximized();
        QTRY_VERIFY(project->property("pictureVisible").toBool());
        project->seek(30);
        ask("transport_getState");
        comparePicture();
    }

    void init() { if (project && project->playing()) project->stopPlaying(); }  // after a test that failed

    void noEngine()
    {
        App broken(data->filePath("nothing.exe"), data->filePath("broken"), {});
        QDir().mkpath(data->filePath("broken"));
        broken.project()->start();
        QTRY_COMPARE(broken.project()->state(), Project::Stopped);
        QVERIFY(broken.project()->status().contains("could not be started"));
        QVERIFY(broken.close());
    }

    void cleanupTestCase()
    {
        QElapsedTimer t;
        t.start();
        const qint64 pid = app ? engine().pid() : 0;
        if (project) project->stop();
        qInfo("the engine ended in %lld ms", t.elapsed());
        QVERIFY(t.elapsed() < 8000);
        const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
        DWORD code = STILL_ACTIVE;
        if (process) { GetExitCodeProcess(process, &code); CloseHandle(process); QVERIFY(code != STILL_ACTIVE); }
        QCOMPARE(electronFiles(), electronBefore);
    }

private:
    void openApp()
    {
        app = std::make_unique<App>(XLETH_DEV_ENGINE, data->path(), electronSettings());
        new Keys(*app);
        project = app->project();
        qml = std::make_unique<QQmlApplicationEngine>();
        qml->setInitialProperties({{"app", QVariant::fromValue(app.get())}});
        qml->loadFromModule("Xleth", "Main");
        window = qobject_cast<QQuickWindow *>(qml->rootObjects().first());
        preview = window->findChild<Preview *>("preview");
        preview->probe->on = true;
        window->showMaximized();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        project->start();
        app->openFolder(folder);
        QTRY_COMPARE_WITH_TIMEOUT(project->state(), Project::Open, 90000);
        QTRY_VERIFY(project->length() > 50);
    }
};
QTEST_MAIN(AppRun)
#include "test_app.moc"
