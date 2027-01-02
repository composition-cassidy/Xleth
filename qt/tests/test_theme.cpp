#include "Settings.h"
#include "Theme.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

static QByteArray contents(const QString &name)
{
    QFile file(name);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

static QByteArray withAccent(const char *name, const char *accent, bool locked = false)
{
    return QJsonDocument(QJsonObject{{"schemaVersion", 1}, {"name", name}, {"locked", locked}, {"tokens", QJsonObject{{"--theme-accent", accent}}}}).toJson();
}

// "rgba(1, 2, 3, 0.5)", as the Electron app's browser writes it
static QString browserText(const QColor &c)
{
    const QString rgb = QString("%1, %2, %3").arg(c.red()).arg(c.green()).arg(c.blue());
    const double short_ = std::round(c.alphaF() * 100) / 100;     // two decimals, if they still mean the same of 255 steps
    return c.alpha() == 255 ? QString("rgb(%1)").arg(rgb) : QString("rgba(%1, %2)").arg(rgb).arg(std::round(short_ * 255) == c.alpha() ? short_ : std::round(c.alphaF() * 1000) / 1000);
}
static QString browserText(const QList<Shadow> &shadows)
{
    QStringList list;
    for (const Shadow &s : shadows) list += QString("%1 %2px %3px %4px %5px%6").arg(browserText(s.colour)).arg(s.x).arg(s.y).arg(s.blur).arg(s.spread).arg(s.inset ? " inset" : "");
    return list.isEmpty() ? "none" : list.join(", ");
}

class ThemeTest : public QObject {
    Q_OBJECT
private slots:
    void init() { QTest::failOnWarning(); }

    // Every name of every theme against what the Electron app makes of the same file (tools/from-electron.cjs).
    void sameAsElectron_data()
    {
        QTest::addColumn<QJsonObject>("theme");
        QTest::addColumn<QJsonObject>("standard");
        int count = 0;                                   // every file begins with the default theme, to save only what differs
        // The last two are only on a computer where the script has made them: the user's own themes, and some made by chance.
        for (const char *name : {XLETH_QT_DIR "/tests/themes.json", XLETH_QT_DIR "/build/themes-own.json", XLETH_QT_DIR "/build/themes-fuzz.json"}) {
            const QJsonObject themes = QJsonDocument::fromJson(contents(name)).object();
            for (auto it = themes.begin(); it != themes.end(); ++it, ++count)
                if (count == 0 || it.key() != "xleth-default") QTest::newRow(qPrintable(it.key())) << it->toObject() << themes["xleth-default"].toObject();
        }
        QVERIFY(count > 50);
    }
    void sameAsElectron()
    {
        QFETCH(QJsonObject, theme);
        QFETCH(QJsonObject, standard);
        const QByteArray json = theme.contains("path") ? contents(QString(XLETH_QT_DIR "/../") + theme["path"].toString()) : theme["text"].toString().toUtf8();
        QVERIFY(!json.isEmpty());
        const ThemeFile file = readTheme(json, theme["shipped"].toBool());
        QCOMPARE(file.problem.isEmpty(), theme["valid"].toBool());
        if (!theme["valid"].toBool()) return;
        QCOMPARE(file.values.size(), 643);
        if (theme["throws"].toBool()) return;            // the Electron app stays blank. See ownBaseColour
        QCOMPARE(file.ramp, theme["ramp"].toString());
        const auto expected = [&](const char *list, const QString &name) { return theme[list].toObject().contains(name) ? theme[list][name] : standard[list][name]; };
        QStringList wrong;
        const auto check = [&](const QString &name, const QString &is, const QJsonValue &should) { if (is != should.toString("nothing")) wrong += QString("%1 is %2, not %3").arg(name, is, should.toString("nothing")); };
        for (const Token &token : themeTokens()) {
            check(token.name, file.values[token.name], expected("values", "--theme-" + token.name));
            if (token.kind == "color") {
                const auto colour = colourOf(file.values, token.name);
                check(token.name, colour ? browserText(*colour) : "nothing", expected("on", "--theme-" + token.name));
            } else if (token.kind == "shadow" && token.name != "depth-control-hard-shadow-filter") {  // that one is not a box-shadow
                const auto shadows = shadowsOf(file.values, token.name);
                check(token.name, shadows ? browserText(*shadows) : "nothing", expected("on", "--theme-" + token.name));
            }
        }
        // The kit's own names, which are the theme's with a few renamed.
        const QHash<QString, QString> renamed{{"ui-on", "ui-on-bg"}, {"ui-plugin-gold", "plugin-gold"}, {"ui-plugin-gold-muted", "plugin-gold-muted"}, {"ui-plugin-gold-wash", "plugin-gold-wash"}};
        const QJsonObject all = standard["on"].toObject();
        for (const QString &key : all.keys()) {
            if (!key.startsWith("--ui-")) continue;
            const auto colour = colourOf(file.values, renamed.value(key.mid(2), key.mid(2)));
            if (colour) check(key, browserText(*colour), expected("on", key));
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join('\n')));
    }

    // Base colours the Electron app accepts but then cannot calculate with.
    void ownBaseColour()
    {
        const ThemeFile rgb = readTheme(withAccent("x", "rgb(51, 206, 214)", true), false);
        QCOMPARE(rgb.values["accent-hover"], readTheme(contents(":/theme/xleth-default.json"), true).values["accent-hover"]);
        QCOMPARE(*colourOf(rgb.values, "ui-value"), QColor(51, 206, 214));
        const ThemeFile reference = readTheme(withAccent("x", "var(--theme-text)", true), false);
        QCOMPARE(*colourOf(reference.values, "ui-value"), QColor("#E6E6E6"));
    }

    void referencesThatMultiply()
    {
        QHash<QString, QString> values{{"a0", "0 0 red"}};
        for (int i = 1; i < 60; ++i) values[QString("a%1").arg(i)] = QString("var(--theme-a%1) var(--theme-a%1)").arg(i - 1);
        QVERIFY(!followReferences(values, "a59"));
    }

    void switchesLive()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport Xleth\nRectangle { color: Theme.uiG1; border.color: Theme.uiInk2; radius: Theme.chromeRadiusLg; opacity: Theme.chromeUnfocusedOpacity }", {});
        const std::unique_ptr<QObject> box(component.create());
        QVERIFY2(box, qPrintable(component.errorString()));
        QCOMPARE(box->property("color"), QColor("#1A1A1A"));
        QCOMPARE(box->property("radius"), 8);
        QCOMPARE(box->property("opacity"), 0.4);
        QSignalSpy changed(&Theme::get(), &Theme::changed);
        QCOMPARE(Theme::get().use("xleth-light", {}), QString());
        QCOMPARE(changed.size(), 1);
        QCOMPARE(box->property("color"), QColor("#E9E9E9"));
        QCOMPARE(Theme::get().colour("ui-g1"), QColor("#E9E9E9"));
        QCOMPARE(Theme::get().use("xleth-default", {}), QString());
        QCOMPARE(box->property("color"), QColor("#1A1A1A"));
    }

    void usersOwnFiles()
    {
        QTemporaryDir own, electron;
        const auto save = [](const QTemporaryDir &folder, const char *name, const QByteArray &text) {
            QFile file(folder.filePath(name));
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(text) == text.size());
        };
        save(electron, "user-a.json", withAccent("Old", "#FF0000"));
        save(electron, "user-b.json", withAccent("B", "#00FF00"));
        save(electron, "broken.json", withAccent("My theme", "reddish"));
        save(electron, "not a slug.json", "{}");
        save(own, "user-a.json", withAccent("New", "#0000FF"));
        const QStringList folders{own.path(), electron.path()};
        QCOMPARE(Theme::themes(folders), QStringList({"xleth-default", "xleth-light", "xleth-warm", "xleth-cool", "xleth-high-contrast", "user-a", "broken", "user-b"}));
        QCOMPARE(Theme::get().use("user-a", folders), QString());
        QCOMPARE(Theme::get().colour("accent"), QColor(Qt::blue));
        QCOMPARE(Theme::get().use("user-b", folders), QString());
        QCOMPARE(Theme::get().colour("accent"), QColor(Qt::green));
        QCOMPARE(Theme::get().use("broken", folders), QString("The theme \"My theme\" cannot be used: \"accent\" has the invalid value \"reddish\". Using the default theme."));
        QCOMPARE(Theme::get().slug(), "xleth-default");
        QCOMPARE(Theme::get().colour("accent"), QColor("#33CED6"));
        QCOMPARE(Theme::get().use("../settings", folders), QString("The theme \"../settings\" is missing. Using the default theme."));

        save(electron, "settings.json", R"({"activeTheme":"user-b"})");
        QCOMPARE(Theme::get().useFromSettings(Settings(own.filePath("settings.json"), electron.filePath("settings.json")), folders), QString());
        QCOMPARE(Theme::get().slug(), "user-b");
        QVERIFY(Theme::get().use("xleth-default", {}).isEmpty());
    }

    void unknownName()
    {
        QTest::ignoreMessage(QtCriticalMsg, "there is no theme colour \"ui-g9\"");
        QCOMPARE(Theme::get().colour("ui-g9"), QColor(Qt::magenta));
    }

    void shadows()
    {
        const QList<Shadow> hard = Theme::get().shadow("depth-hard-shadow");
        QCOMPARE(hard.size(), 1);
        QCOMPARE(QPointF(hard[0].x, hard[0].y), QPointF(4, 5));
        QCOMPARE(Theme::get().shadow("depth-control-hard-shadow-filter").size(), 1);
        QVERIFY(!shadowsOf({{"s", "1em 2em red"}}, "s"));
        QVERIFY(!shadowsOf({{"s", "calc(1px + 2px) 0 red"}}, "s"));
    }
};

QTEST_MAIN(ThemeTest)
#include "test_theme.moc"
