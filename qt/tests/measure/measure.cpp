// xleth-qt-measure <project copy> <out.json> <settings.json> [--busy]
// Opens the project in the real window, plays 25 s with the picture at 960x540, and writes how evenly frames and pictures came.
// The ruler beside it watches the screen from outside meanwhile. electron-page.js does the same in the Electron app.
#include "App.h"
#include "Engine.h"
#include "Keys.h"
#include "Preview.h"
#include <QEventLoop>
#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QScreen>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <rhi/qrhi.h>

struct AppTest { static Engine &engine(Project &p) { return *p.m_engine; } };

static void wait(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
}

static bool waitFor(int limitMs, const std::function<bool()> &done)
{
    QElapsedTimer t;
    for (t.start(); !done(); wait(5)) if (t.elapsed() > limitMs) return false;
    return true;
}

static QJsonObject spread(const std::vector<qint64> &at)
{
    std::vector<double> gaps;
    for (size_t i = 1; i < at.size(); ++i) gaps.push_back(double(at[i] - at[i - 1]) / 1e6);
    std::sort(gaps.begin(), gaps.end());
    auto q = [&](double part) { return gaps.empty() ? 0 : std::round(gaps[std::min(gaps.size() - 1, size_t(part * double(gaps.size())))] * 100) / 100; };
    return {{"n", int(gaps.size())}, {"p50", q(0.5)}, {"p99", q(0.99)}, {"max", q(1)}};
}

static int fail(const char *what) { qCritical("%s", what); return 1; }

int main(int argc, char *argv[])
{
    qputenv("QT_D3D_MAX_FRAME_LATENCY", "1");  // as main.cpp does
    QGuiApplication application(argc, argv);
    application.setQuitOnLastWindowClosed(false);
    const QStringList args = application.arguments();
    if (args.size() < 4 || !QFile::exists(args[1] + "/XLETH-TEST-COPY")) return fail("needs a marked test copy, an output file and a settings file");
    const bool busy = args.contains("--busy");
    for (const char *weight : {"Medium", "SemiBold"}) QFontDatabase::addApplicationFont(QString(":/fonts/Barlow-%1.ttf").arg(weight));
    const QString beside = application.applicationDirPath() + "/engine/xleth-engine.exe";
    QTemporaryDir data;
    App app(QFile::exists(beside) ? beside : QStringLiteral(XLETH_DEV_ENGINE), data.path(), args[3]);
    Keys keys(app);
    Project &project = *app.project();
    QQmlApplicationEngine qml;
    qml.setInitialProperties({{"app", QVariant::fromValue(&app)}});
    qml.loadFromModule("Xleth", "Main");
    auto *window = qml.rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow *>(qml.rootObjects().first());
    if (!window) return fail("no window");
    auto *preview = window->findChild<Preview *>("preview");
    window->showMaximized();
    project.start();
    app.openFolder(args[1]);
    if (!waitFor(90000, [&] { return project.state() == Project::Open && project.frames() && project.length() > 1; })) return fail("the project did not open");
    window->setProperty("previewHeight", 540 / window->effectiveDevicePixelRatio());

    Engine &engine = AppTest::engine(project);
    auto ask = [&](const QString &method) {
        QJsonValue answer;
        bool done = false;
        engine.call(method, {}, [&](const QJsonValue &r, const QString &) { answer = r; done = true; });
        waitFor(30000, [&] { return done; });
        return answer;
    };
    // Proxies, posters and stretch renders may still be building: wait for 5 quiet seconds.
    auto building = [&] {
        const QJsonObject proxy = ask("proxy_getStatus").toObject();
        return proxy["pending"].toInt() || proxy["inFlight"].toInt() || proxy["migration"]["active"].toBool() || proxy["rebuild"]["active"].toBool()
            || ask("posterPrepass_getStatus")["active"].toBool() || !ask("cache_getWorldActiveJobs").toArray().isEmpty();
    };
    engine.call("audio_setMasterVolume", {0});  // never saved
    for (int quiet = 0; quiet < 10 && !busy; ++quiet) { if (building()) quiet = -1; wait(500); }

    constexpr int SECONDS = 25;
    const double start = std::max(0.0, (project.length() - SECONDS * project.bpm() / 60) / 2);
    project.seek(start);
    wait(2000);
    project.play();
    if (!waitFor(3000, [&] { return project.playing(); })) return fail("play did nothing");
    wait(1000);

    QMutex mutex;
    std::vector<qint64> frames;
    auto now = [] { return qint64(std::chrono::steady_clock::now().time_since_epoch().count()); };
    QObject::connect(window, &QQuickWindow::frameSwapped, window, [&] { const QMutexLocker lock(&mutex); frames.push_back(now()); }, Qt::DirectConnection);
    { const QMutexLocker lock(&preview->probe->mutex); preview->probe->on = true; }
    const double dpr = window->effectiveDevicePixelRatio();
    if ((preview->size() * dpr).toSize() != QSize(960, 540)) return fail("the picture is not 960x540");
    const QPoint corner = window->screen()->geometry().topLeft(), at = ((preview->mapToScene({0, 0}) + QPointF(window->position() - corner)) * dpr).toPoint() + corner;
    QProcess ruler;
    ruler.start(application.applicationDirPath() + "/ruler.exe", {QString::number(engine.pid()), QString::number(at.x()), QString::number(at.y()), QString::number(SECONDS + 2), args[2] + ".play.ruler.json"});
    wait(1000);  // the ruler starts before and stops after: taking hold of the screen costs the window a frame or more
    { const QMutexLocker lock(&mutex); frames.clear(); }
    { const QMutexLocker lock(&preview->probe->mutex); preview->probe->pickedUp.clear(); }
    wait(SECONDS * 1000);
    QJsonObject play;
    { const QMutexLocker lock(&mutex); play["uiGapMs"] = spread(frames); }
    { const QMutexLocker lock(&preview->probe->mutex); play["previewGapMs"] = spread(preview->probe->pickedUp); }
    play["buildingAtTheEnd"] = building();
    waitFor(10000, [&] { return ruler.state() == QProcess::NotRunning; });
    if (ruler.exitCode() || ruler.error() == QProcess::FailedToStart) return fail(("ruler: " + ruler.readAllStandardError()).constData());
    project.pause();

    const QJsonObject out{{"app", "qt"}, {"window", QString("%1x%2 at %3%").arg(window->width()).arg(window->height()).arg(dpr * 100)}, {"hz", window->screen()->refreshRate()},
                          {"graphics", QString("%1 on %2").arg(window->rhi()->backendName(), window->rhi()->driverInfo().deviceName)}, {"startBeat", start}, {"play", play}};
    window->grabWindow().save(args[2] + ".png");
    QFile file(args[2]);
    const bool saved = file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(out).toJson()) > 0;
    window->hide();
    project.stop();
    return saved ? 0 : 1;
}
