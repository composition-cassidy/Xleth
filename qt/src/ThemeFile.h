#pragma once
#include <QByteArray>
#include <QColor>
#include <QHash>
#include <QList>
#include <QString>
#include <optional>

// A theme file, as the Electron app reads it (ui/src/theming): checked, brought up to date in memory, and worked out to one
// value for each of the 643 names. Names are without "--theme-". tests/themes.json has the Electron app's own results.
struct ThemeFile {
    QString problem;                       // why it cannot be used. Empty: fine
    QString name, ramp;
    QHash<QString, QString> values;        // as in CSS: "#1A1A1A", "var(--theme-accent)", "8px"
};
ThemeFile readTheme(const QByteArray &json, bool shipped);

struct Shadow {
    QColor colour;
    double x = 0, y = 0, blur = 0, spread = 0;
    bool inset = false;
};

// The value with every var() replaced. Nothing: the name has no value, or refers to itself.
std::optional<QString> followReferences(const QHash<QString, QString> &values, const QString &name);
std::optional<QColor> colourOf(const QHash<QString, QString> &values, const QString &name);
std::optional<QList<Shadow>> shadowsOf(const QHash<QString, QString> &values, const QString &name);

// What a token is, from the generated list.
struct Token {
    QString name, kind, accepts, derivation, value;
};
const QList<Token> &themeTokens();
