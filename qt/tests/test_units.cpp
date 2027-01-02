#include "Engine.h"
#include "Project.h"
#include "ProjectFile.h"
#include "Settings.h"
#include "ThemeFile.h"
#include <QDirIterator>
#include <QJsonDocument>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

static void write(const QString &name, const QByteArray &text)
{
    QFile file(name);
    QVERIFY(file.open(QIODevice::WriteOnly) && file.write(text) == text.size());
}
static QByteArray read(const QString &name)
{
    QFile file(name);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

class Units : public QObject {
    Q_OBJECT
private slots:
    void hosts_data()
    {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QStringList>("expected");
        QTest::newRow("share") << R"(\\NAS\clips\a.mp4)" << QStringList{"nas"};
        QTest::newRow("slashes") << "//nas/clips/a.mp4" << QStringList{"nas"};
        QTest::newRow("mixed") << R"(/\nas/clips)" << QStringList{"nas"};
        QTest::newRow("long share") << R"(\\?\UNC\nas\clips\a.mp4)" << QStringList{"nas"};
        QTest::newRow("nt share") << R"(\??\UNC\nas\clips\a.mp4)" << QStringList{"nas"};
        QTest::newRow("file url") << "file://nas/clips/a.mp4" << QStringList{"nas"};
        QTest::newRow("local") << R"(C:\clips\a.mp4)" << QStringList{};
        QTest::newRow("long local") << R"(\\?\C:\clips\a.mp4)" << QStringList{};
        QTest::newRow("local file url") << "file:///C:/clips/a.mp4" << QStringList{};
        QTest::newRow("in the project") << "media/a.mp4" << QStringList{};
        QTest::newRow("user") << R"(\\e@80\dav\a)" << QStringList{"e@80"};
        QTest::newRow("globalroot") << R"(\\?\GLOBALROOT\Device\Mup\g\s\a)" << QStringList{"globalroot"};
        QTest::newRow("not a path") << "AC//DC" << QStringList{};
        QTest::newRow("slashes only") << "//" << QStringList{};
        QTest::newRow("text") << "// not a path" << QStringList{};
    }
    void hosts()
    {
        QFETCH(QString, path);
        QFETCH(QStringList, expected);
        QCOMPARE(networkHosts(QJsonObject{{"sources", QJsonArray{QJsonObject{{"path", path}}}}}), expected);
        QCOMPARE(networkHosts(QJsonObject{{"state", path}}), QStringList{});  // a plugin's own data
    }

    void projectFile()
    {
        QTemporaryDir dir;
        QVERIFY(lookAtProject(dir.path()).problem.contains("no XLETH project"));
        write(dir.filePath("project.json"), "\xEF\xBB\xBF{\"a\":\"\\\\\\\\nas\\\\x\\\\y\"}");
        QCOMPARE(lookAtProject(dir.path()).problem, "");
        QCOMPARE(lookAtProject(dir.path()).hosts, QStringList{"nas"});
        write(dir.filePath("project.json"), "{} junk");
        QVERIFY(lookAtProject(dir.path()).problem.contains("damaged"));
        QVERIFY(!lookAtProject(dir.path()).problem.contains("backup"));
        write(dir.filePath("project.json.bak"), "{}");
        QVERIFY(lookAtProject(dir.path()).problem.contains("backup"));
    }

    void settings()
    {
        QTemporaryDir dir;
        const QString own = dir.filePath("new/settings.json"), electron = dir.filePath("electron.json");
        const QByteArray theirs = R"({"uiScale":110,"audioBufferSize":441,"proxyCodec":null})";
        write(electron, theirs);
        {
            Settings s(own, electron);
            QCOMPARE(s.value("uiScale"), 110);
            QCOMPARE(s.value("proxyCodec", "h264"), "h264");
            QVERIFY(s.value("nothing").isUndefined() || s.value("nothing").isNull());
            QVERIFY(!QFile::exists(own));
            QVERIFY(s.set("uiScale", 150));
        }
        Settings again(own, electron);
        QCOMPARE(again.value("uiScale"), 150);
        QCOMPARE(again.value("audioBufferSize"), 441);
        QCOMPARE(read(electron), theirs);
        QCOMPARE(QJsonDocument::fromJson(read(own)).object().keys(), QStringList{"uiScale"});
        write(own, "{ broken");
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("could not be read"));
        QCOMPARE(Settings(own, electron).value("uiScale"), 110);
        QCOMPARE(read(own + ".damaged"), "{ broken");
    }

    void undoLabels()
    {
        QCOMPARE(undoLabel("Move Clip id=12 to 4"), "Move Clip");
        QCOMPARE(undoLabel("Add Clip (track 3, region 2)"), "Add Clip");
        QCOMPARE(undoLabel("Rename Track 4"), "Rename Track");
        QCOMPARE(undoLabel("Volume of Kick 2"), "Volume of Kick 2");
        QCOMPARE(undoLabel("Slip (3 edits)"), "Slip (3 edits)");
    }

    void crashedPlugin()
    {
        QTemporaryDir dir;
        const QString note = dir.filePath("note.json");
        const auto loadingFor = [&](int seconds) {
            write(note, QJsonDocument(QJsonObject{{"name", "Foo"}, {"vendor", "Bar"}, {"pid", 7}, {"ts", QDateTime::currentDateTimeUtc().addSecs(-seconds).toString(Qt::ISODateWithMs)}}).toJson());
        };
        QVERIFY(!loadingPlugin(note, 7, false));
        loadingFor(1);
        QVERIFY(!loadingPlugin(note, 8, false));            // another engine's
        QCOMPARE(loadingPlugin(note, 7, false)->name, "Foo by Bar");
        QVERIFY(loadingPlugin(note, 7, false)->blamed);     // it crashed
        QVERIFY(QFile::exists(note));
        QVERIFY(!loadingPlugin(note, 7, true)->blamed);     // stopped from outside
        QVERIFY(!QFile::exists(note));                      // so the next engine does not leave it out
        loadingFor(40);
        QVERIFY(loadingPlugin(note, 7, true)->blamed);      // it was hanging
    }

    // QT_APP.md, sections 1: what no code in src and ui may have.
    void rules()
    {
        int files = 0;
        QSet<QString> tokens;
        for (const Token &token : themeTokens()) tokens += token.name;
        for (const char *folder : {"/src", "/ui", "/gallery"}) {
            QDirIterator all(QString(XLETH_QT_DIR) + folder, QDir::Files, QDirIterator::Subdirectories);
            while (all.hasNext()) {
                const QString path = all.next(), name = all.fileName();
                const QString text = read(path);
                ++files;
                QVERIFY2(!name.endsWith(".js") && !name.endsWith(".mjs"), qPrintable(path));
                if (name.endsWith(".qml")) QVERIFY2(!text.contains(QRegularExpression(R"(\bfunction\b|\bif\s*\(|\bfor\s*\(|\bwhile\s*\()")), qPrintable(path));
                QVERIFY2(!text.contains(QRegularExpression(R"(#include\s*<(d3d|dxgi|d2d|GL/|vulkan))")), qPrintable(path));
                QVERIFY2(!text.contains("WebEngine"), qPrintable(path));
                // Every colour comes from the theme, by a name that exists.
                static const QRegularExpression used(R"rx(\bTheme\.(ui[A-Z]\w*)|colour\("([a-z0-9-]+)"\))rx"), capital("([A-Z]|(?<=[a-z])\\d)");
                for (const QRegularExpressionMatch &match : used.globalMatch(text)) {
                    const QString token = match.captured(1).isEmpty() ? match.captured(2) : match.captured(1).replace(capital, "-\\1").toLower();
                    QVERIFY2(tokens.contains(token) || tokens.contains(QString(token).replace("-g-", "-g")), qPrintable(path + ": " + token));
                }
                if (name.endsWith(".qml")) QVERIFY2(!text.contains(QRegularExpression(R"("#[0-9a-fA-F]{3,8}")")), qPrintable(path));
                if (text.contains("#include \"Engine.h\"")) QVERIFY2(name == "Engine.cpp" || name == "Project.cpp", qPrintable(path));
            }
        }
        QVERIFY(files > 10);
    }
};
QTEST_GUILESS_MAIN(Units)
#include "test_units.moc"
