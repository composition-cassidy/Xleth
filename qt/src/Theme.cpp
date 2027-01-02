#include "Theme.h"
#include "Settings.h"
#include <QDir>
#include <QJSEngine>
#include <QRegularExpression>

static const QStringList SHIPPED{"xleth-default", "xleth-light", "xleth-warm", "xleth-cool", "xleth-high-contrast"};

static QString camelCase(const QString &name)
{
    QString out;
    for (const QString &word : name.split('-')) out += out.isEmpty() ? word : word.left(1).toUpper() + word.mid(1);
    return out;
}

static bool isSlug(const QString &name)                  // it becomes part of a path
{
    static const QRegularExpression safe("\\A[A-Za-z0-9_-]{1,64}\\z");
    return safe.match(name).hasMatch();
}

static QByteArray contents(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

Theme::Theme() : QQmlPropertyMap(this, nullptr) { use(SHIPPED.first(), {}); }

Theme &Theme::get()
{
    static Theme *theme = new Theme;                     // never deleted: windows may outlive everything else
    return *theme;
}

Theme *Theme::create(QQmlEngine *, QJSEngine *)
{
    QJSEngine::setObjectOwnership(&get(), QJSEngine::CppOwnership);
    return &get();
}

QStringList Theme::themes(const QStringList &folders)
{
    QStringList list = SHIPPED;
    for (const QString &folder : folders)
        for (const QString &file : QDir(folder).entryList({"*.json"}, QDir::Files))
            if (const QString slug = file.chopped(5); isSlug(slug) && !list.contains(slug)) list += slug;
    return list;
}

QString Theme::useFromSettings(const Settings &settings, const QStringList &folders)
{
    return use(settings.value("activeTheme", SHIPPED.first()).toString(), folders);
}

QString Theme::use(const QString &slug, const QStringList &folders)
{
    QByteArray json;
    const bool shipped = SHIPPED.contains(slug);
    if (shipped) json = contents(":/theme/" + slug + ".json");
    else if (isSlug(slug)) for (const QString &folder : folders) if (!(json = contents(folder + '/' + slug + ".json")).isEmpty()) break;

    ThemeFile theme = readTheme(json, shipped);
    if (!theme.problem.isEmpty()) {
        if (slug == SHIPPED.first()) qFatal("the default theme is broken: %s", qUtf8Printable(theme.problem));
        use(SHIPPED.first(), {});
        return json.isEmpty() ? QString("The theme \"%1\" is missing. Using the default theme.").arg(slug)
                              : QString("The theme \"%1\" cannot be used: %2. Using the default theme.").arg(theme.name.isEmpty() ? slug : theme.name, theme.problem);
    }

    m_slug = slug;
    m_theme = std::move(theme);
    m_colours.clear();
    for (const Token &token : themeTokens()) {
        if (token.kind == "color") {
            // shortcut: a gradient, or a name without a value, is see-through. Gradients come with the first panel that draws one.
            const QColor colour = colourOf(m_theme.values, token.name).value_or(QColor(Qt::transparent));
            m_colours[token.name] = colour;
            insert(camelCase(token.name), colour);
        } else if (token.kind == "dimension" || token.kind == "opacity") {
            const QString text = followReferences(m_theme.values, token.name).value_or(QString());
            bool isNumber;
            const double number = QString(text).remove("px").toDouble(&isNumber);
            insert(camelCase(token.name), isNumber ? QVariant(number) : QVariant(text));
        }
    }
    emit changed();
    return {};
}

QColor Theme::colour(const QString &name) const
{
    const auto it = m_colours.find(name);
    if (it == m_colours.end()) qCritical("there is no theme colour \"%s\"", qUtf8Printable(name));
    return it == m_colours.end() ? QColor(Qt::magenta) : *it;
}

QList<Shadow> Theme::shadow(const QString &name) const
{
    if (const auto shadows = shadowsOf(m_theme.values, name)) return *shadows;
    qWarning("the theme's shadow \"%s\" is not understood. Using the default one", qUtf8Printable(name));
    static const ThemeFile standard = readTheme(contents(":/theme/xleth-default.json"), true);
    return shadowsOf(standard.values, name).value_or(QList<Shadow>());
}
