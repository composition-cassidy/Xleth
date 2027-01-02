#include "App.h"
#include "Keys.h"
#include <QCommandLineParser>
#include <QDir>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QStandardPaths>

int main(int argc, char *argv[])
{
    // One frame waits for the screen instead of several, so the picture is on screen about 7 ms (at 144 Hz) sooner.
    if (!qEnvironmentVariableIsSet("QT_D3D_MAX_FRAME_LATENCY")) qputenv("QT_D3D_MAX_FRAME_LATENCY", "1");
    QGuiApplication application(argc, argv);
    application.setApplicationName("xleth-qt");
    application.setWindowIcon(QIcon(":/icon.ico"));
    application.setQuitOnLastWindowClosed(false);  // App decides
    for (const char *weight : {"Regular", "Medium", "SemiBold"}) QFontDatabase::addApplicationFont(QString(":/fonts/Barlow-%1.ttf").arg(weight));

    QCommandLineParser args;
    args.addHelpOption();
    args.addPositionalArgument("project", "Project folder to open.");
    const QString beside = application.applicationDirPath() + "/engine/xleth-engine.exe";
    args.addOption({"engine", "xleth-engine.exe to use.", "file", QFile::exists(beside) ? beside : QStringLiteral(XLETH_DEV_ENGINE)});
    args.process(application);

    const QString data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(data);
    App app(args.value("engine"), data, qEnvironmentVariable("APPDATA") + "/xleth-ui/xleth-settings.json");
    Keys keys(app);
    QObject::connect(&app, &App::quit, &application, [] { QCoreApplication::exit(0); }, Qt::QueuedConnection);

    QQmlApplicationEngine qml;
    qml.setInitialProperties({{"app", QVariant::fromValue(&app)}});
    qml.loadFromModule("Xleth", "Main");
    if (qml.rootObjects().isEmpty()) return 1;
    app.project()->start();
    if (!args.positionalArguments().isEmpty()) app.openFolder(args.positionalArguments().first());
    const int code = application.exec();
    for (QWindow *window : application.topLevelWindows()) window->hide();
    app.project()->stop();
    return code;
}
