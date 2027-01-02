#include "ThemeFile.h"
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <array>
#include <cmath>
#include <numbers>

using Values = QHash<QString, QString>;
constexpr int PREFIX = 8;                  // "--theme-"
constexpr int CHROME_MODEL = 2;            // chromeMigration.ts: files stamped lower are brought up to date

static const QJsonObject &generated()
{
    static const QJsonObject json = [] {
        QFile file(":/theme/tokens.json");
        if (!file.open(QIODevice::ReadOnly)) qFatal("the list of theme tokens is missing");
        return QJsonDocument::fromJson(file.readAll()).object();
    }();
    return json;
}

const QList<Token> &themeTokens()
{
    static const QList<Token> tokens = [] {
        QList<Token> list;
        for (const QJsonValue &row : generated()["tokens"].toArray()) {
            const auto cell = [&](int i) { return row[i].toString(); };
            list += {cell(0), cell(1), cell(2), cell(3), cell(4)};
        }
        return list;
    }();
    return tokens;
}

static const Token *tokenCalled(const QString &name)
{
    static const QHash<QString, const Token *> byName = [] {
        QHash<QString, const Token *> map;
        for (const Token &token : themeTokens()) map[token.name] = &token;
        return map;
    }();
    return byName.value(name);
}

static QRegularExpression whole(const char *pattern) { return QRegularExpression(QRegularExpression::anchoredPattern(pattern)); }
static bool fits(const QRegularExpression &pattern, const QString &text) { return pattern.match(text).hasMatch(); }

// ── Colour maths: tokens/derivation.ts and ui-kit/colorMath.ts ──────────────
// The same steps in the same order, because a different rounding would be a different colour.

struct Rgb { double r, g, b; };                    // 0 to 255
struct Hsl { double h, s, l; };                    // degrees, 0 to 100
struct Oklch { double l, c, h; };

static int byte(double value) { return int(std::clamp(std::floor(value + 0.5), 0.0, 255.0)); }
static QString hexOf(const Rgb &c) { return QString::asprintf("#%02X%02X%02X", byte(c.r), byte(c.g), byte(c.b)); }

static Rgb rgbOf(const QString &hex)               // #RGB, #RRGGBB, #RRGGBBAA
{
    QString h = hex.trimmed().mid(1);
    if (h.size() == 3) h = QStringLiteral("%1%1%2%2%3%3").arg(h[0]).arg(h[1]).arg(h[2]);
    const int n = h.left(6).toInt(nullptr, 16);
    return {double(n >> 16), double(n >> 8 & 255), double(n & 255)};
}

static Hsl hslOf(const QString &hex)
{
    const Rgb c = rgbOf(hex);
    const double r = c.r / 255, g = c.g / 255, b = c.b / 255;
    const double max = std::max({r, g, b}), min = std::min({r, g, b}), d = max - min, l = (max + min) / 2;
    double h = 0, s = 0;
    if (d != 0) {
        s = d / (1 - std::abs(2 * l - 1));
        h = 60 * (max == r ? std::fmod((g - b) / d, 6) : max == g ? (b - r) / d + 2 : (r - g) / d + 4);
        if (h < 0) h += 360;
    }
    return {h, s * 100, l * 100};
}

static Rgb rgbOf(const Hsl &c)
{
    const double h = std::fmod(std::fmod(c.h, 360) + 360, 360), s = std::clamp(c.s, 0.0, 100.0) / 100, l = std::clamp(c.l, 0.0, 100.0) / 100;
    const double top = (1 - std::abs(2 * l - 1)) * s, x = top * (1 - std::abs(std::fmod(h / 60, 2) - 1)), m = l - top / 2;
    const std::array<std::array<double, 3>, 6> sixths{{{top, x, 0}, {x, top, 0}, {0, top, x}, {0, x, top}, {x, 0, top}, {top, 0, x}}};
    const auto &p = sixths[std::min(5, int(h / 60))];
    return {(p[0] + m) * 255, (p[1] + m) * 255, (p[2] + m) * 255};
}

static QString shift(const QString &hex, double lightness, double saturation = 0, double hue = 0)
{
    const Hsl c = hslOf(hex);
    return hexOf(rgbOf(Hsl{c.h + hue, std::clamp(c.s + saturation, 0.0, 100.0), std::clamp(c.l + lightness, 0.0, 100.0)}));
}

static QString withAlpha(const QString &hex, double alpha)
{
    const Rgb c = rgbOf(hex);
    return QString("rgba(%1, %2, %3, %4)").arg(c.r).arg(c.g).arg(c.b).arg(alpha);
}

static double linear(double value) { return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4); }

static Oklch oklchOf(const QString &hex)
{
    const Rgb c = rgbOf(hex);
    const double r = linear(c.r / 255), g = linear(c.g / 255), b = linear(c.b / 255);
    const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    const double A = 1.9779984951 * l - 2.428592205 * m + 0.4505937099 * s, B = 0.0259040371 * l + 0.7827717662 * m - 0.808675766 * s;
    return {0.2104542553 * l + 0.793617785 * m - 0.0040720468 * s, std::hypot(A, B), std::fmod(std::atan2(B, A) * 180 / std::numbers::pi + 360, 360)};
}

static QString hexOf(const Oklch &colour)
{
    std::array<double, 3> rgb;
    for (double c = colour.c;; c = std::max(0.0, c - 0.001)) {
        const double a = c * std::cos(colour.h * std::numbers::pi / 180), b = c * std::sin(colour.h * std::numbers::pi / 180);
        const double l = std::pow(colour.l + 0.3963377774 * a + 0.2158037573 * b, 3);
        const double m = std::pow(colour.l - 0.1055613458 * a - 0.0638541728 * b, 3);
        const double s = std::pow(colour.l - 0.0894841775 * a - 1.291485548 * b, 3);
        rgb = {4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s, -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
               -0.0041960863 * l - 0.7034186147 * m + 1.707614701 * s};
        if (c <= 0 || std::ranges::all_of(rgb, [](double v) { return v >= -0.0005 && v <= 1.0005; })) break;
    }
    const auto channel = [](double v) { v = std::clamp(v, 0.0, 1.0); return 255 * (v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055); };
    return hexOf(Rgb{channel(rgb[0]), channel(rgb[1]), channel(rgb[2])});
}

static QString capChroma(const QString &hex, double most)
{
    Oklch colour = oklchOf(hex);
    if (colour.c <= most) return hex;
    colour.c = most;
    QString out = hexOf(colour);
    for (int i = 0; i < 12 && oklchOf(out).c > most; ++i) { colour.c *= 0.85; out = hexOf(colour); }
    return out;
}

// ── Checking: schema/themeSchema.ts ─────────────────────────────────────────

static bool isColour(const QString &v)
{
    static const QRegularExpression hex = whole("#([0-9a-fA-F]{3}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})"),
        rgb = whole(R"(rgba?\(\s*\d+\s*,\s*\d+\s*,\s*\d+\s*(?:,\s*(?:\d*\.?\d+)\s*)?\))"),
        hsl = whole(R"(hsla?\(\s*\d+(?:\.\d+)?\s*,\s*\d+(?:\.\d+)?%\s*,\s*\d+(?:\.\d+)?%\s*(?:,\s*(?:\d*\.?\d+)\s*)?\))");
    return fits(hex, v) || fits(rgb, v) || fits(hsl, v);
}

static bool isReference(const QString &v)
{
    static const QRegularExpression reference = whole(R"(var\(\s*--[a-zA-Z0-9-]+\s*(?:,[^)]*)?\))");
    return fits(reference, v);
}

static bool isGradient(const QJsonValue &v)
{
    const QString type = v["type"].toString();
    return v.isObject() && (type == "linear-gradient" || type == "radial-gradient" || type == "conic-gradient");
}

static QString problemWith(const Token *token, const QJsonValue &v)
{
    if (!v.isString() && !isGradient(v)) return "is neither text nor a gradient";
    if (!token) return {};                     // from a newer XLETH: ignored
    if (isGradient(v)) {
        if (token->accepts == "solid") return "cannot be a gradient";
        if (token->accepts == "linear" && v["type"] != "linear-gradient") return "can only be a straight gradient";
        const QJsonArray stops = v["stops"].toArray();
        if (stops.size() < 2) return "is a gradient with fewer than two colours";
        for (const QJsonValue &stop : stops) {
            if (!isColour(stop["color"].toString()) && !isReference(stop["color"].toString())) return "is a gradient with an invalid colour";
            if (!stop["position"].isDouble()) return "is a gradient with an invalid position";
        }
        return {};
    }
    static const QRegularExpression size = whole(R"(-?\d+(?:\.\d+)?(px|em|rem|%|vh|vw|ch|fr|s|ms)?)"),
        time = whole(R"(-?\d+(?:\.\d+)?(s|ms)(?:\s+[a-z-]+)?)"), opacity = whole(R"(0|1|0?\.\d+)");
    const QString text = v.toString();
    const bool right = token->kind == "color" ? isColour(text) || isReference(text)
        : token->kind == "shadow" ? !text.trimmed().isEmpty()
        : isReference(text) || fits(token->kind == "dimension" ? size : token->kind == "duration" ? time : opacity, text);
    return right ? QString() : QString("has the invalid value \"%1\"").arg(text.left(60));
}

static QString problemWith(const QJsonObject &theme)
{
    if (!theme["schemaVersion"].isDouble()) return "it has no version number";
    if (theme["name"].toString().isEmpty()) return "it has no name";
    const QJsonValue tokens = theme["tokens"], detached = theme["derivationDetached"];
    if (!tokens.isUndefined() && !tokens.isObject() && !(tokens.isArray() && tokens.toArray().isEmpty())) return "its list of colours is broken";
    if (!detached.isUndefined() && !detached.isArray()) return "its list of detached colours is broken";
    const QJsonObject values = tokens.toObject();
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (!it.key().startsWith("--theme-")) return QString("the name \"%1\" is not a theme colour").arg(it.key().left(60));
        const QString problem = problemWith(tokenCalled(it.key().mid(PREFIX)), it.value());
        if (!problem.isEmpty()) return QString("\"%1\" %2").arg(it.key().mid(PREFIX), problem);
    }
    for (const QJsonValue &name : detached.toArray()) {
        const Token *token = tokenCalled(name.toString().mid(PREFIX));
        if (!name.isString() || (token && token->derivation == "base")) return "its list of detached colours is broken";
    }
    return {};
}

// ── Working it out: runtime/applyTheme.ts ───────────────────────────────────

static QString number(double v)                // as JavaScript writes it
{
    const bool plain = v == 0 || (std::abs(v) >= 1e-6 && std::abs(v) < 1e21);
    return QString::number(v, plain ? 'f' : 'e', QLocale::FloatingPointShortest).replace("e-0", "e-").replace("e+0", "e+");
}

static QString gradientText(const QJsonValue &v)
{
    QStringList parts;
    for (const QJsonValue &stop : v["stops"].toArray())
        parts += QString("%1 %2%").arg(stop["color"].toString(), number(std::clamp(stop["position"].toDouble(), 0.0, 100.0)));
    const QString type = v["type"].toString(), at = v["position"].toString().isEmpty() ? QString() : "at " + v["position"].toString();
    QStringList head;
    if (type == "linear-gradient") head = {number(v["angle"].toDouble(180)) + "deg"};
    else if (type == "radial-gradient") head = {v["shape"].toString("ellipse"), v["size"].toString(), at};
    else head = {v["angle"].isDouble() ? QString("from %1deg").arg(number(v["angle"].toDouble())) : QString(), at};
    head.removeAll(QString());
    if (!head.isEmpty()) parts.prepend(head.join(' '));
    return QString("%1(%2)").arg(type, parts.join(", "));
}

static QString rampFor(const QJsonValue &named, const QString &surface)
{
    if (const QString ramp = named.toString(); ramp == "dark" || ramp == "light" || ramp == "hc") return ramp;
    static const QRegularExpression hex("^#([0-9a-fA-F]{6}|[0-9a-fA-F]{3})(?![0-9a-fA-F])");
    const QRegularExpressionMatch match = hex.match(surface.trimmed());
    if (!match.hasMatch()) return "dark";
    const Rgb c = rgbOf(match.captured());
    return 0.2126 * linear(c.r / 255) + 0.7152 * linear(c.g / 255) + 0.0722 * linear(c.b / 255) > 0.4 ? "light" : "dark";
}

static Values derive(const Values &base, const QJsonObject &ramp)
{
    // The base colours as written, and as plain hex to calculate with.
    const auto hex = [&](const QString &name) {
        const QString written = base[name];
        if (written.startsWith('#')) return written;
        if (const auto colour = colourOf(base, name)) return colour->name().toUpper();  // the Electron app stays blank on these
        return ramp["base"]["--theme-" + name].toString();
    };
    const QString ground = hex("bg-primary"), surface = hex("bg-surface"), accent = hex("accent"), text = hex("text");
    Values out{
        {"bg-secondary", shift(ground, 3.137, -2.927)}, {"bg-tertiary", shift(ground, 4.8)},
        {"bg-hover", shift(surface, 4)}, {"bg-active", shift(surface, 8)}, {"bg-elevated", shift(surface, 3.921, 0.944)},
        {"text-muted", shift(text, -33.922, -0.980)}, {"text-subtle", shift(text, -55.294, -3.104)},
        {"text-placeholder", shift(text, -55.294, -3.104)}, {"text-inverse", base["bg-primary"]},
        {"border-subtle", shift(text, -72.745, 2.091)}, {"border-strong", withAlpha(text, 0.25)}, {"border-focus", base["accent"]},
        {"info", base["accent"]}, {"accent-hover", shift(accent, -6.079, -3.284)}, {"accent-active", shift(accent, 10)},
        {"syllable-accent-light", shift(accent, 18)},
        {"panel-mixer", base["accent"]}, {"panel-timeline", shift(accent, 0, 0, 60)}, {"panel-pianoroll", shift(accent, 0, 0, 120)},
        {"panel-preview", shift(accent, 0, 0, 180)}, {"panel-grid", shift(accent, 0, 0, 240)}, {"panel-node", shift(accent, 0, 0, 300)},
        {"sampler-mod-color-volume", base["accent"]}, {"eq-band-1", base["accent"]},
        {"ui-g0", base["bg-primary"]}, {"ui-g1", base["bg-surface"]}, {"ui-ink", base["text"]},
    };
    const std::pair<const char *, double> accentFills[] = {
        {"focus-ring", 0.15}, {"accent-bg-subtle", 0.08}, {"accent-bg-medium", 0.1}, {"snap-ghost-fill", 0.18}, {"snap-ghost-border", 0.4},
        {"pianoroll-note-slide-stroke", 0.12}, {"pianoroll-loop-region", 0.08}, {"pianoroll-selection-rect", 0.18},
        {"timeline-selection-rect", 0.18}, {"grid-chorus-overlay", 0.18}, {"projectmedia-dropzone", 0.14}, {"eq-response-fill", 0.12},
        {"dyn-transfer-fill", 0.12}, {"dyn-transient-sustain-fill", 0.3}, {"filter-response-fill", 0.12}, {"dist-waveshape-fill", 0.12},
        {"syllable-section-alt", 0.06}, {"lipsync-selection-fill", 0.15}, {"waveform-envelope-fill", 0.35}, {"waveform-rms-body", 0.55}};
    for (const auto &[name, alpha] : accentFills) out[name] = withAlpha(accent, alpha);

    // A step keeps the saturation, which makes a faint cast stronger. So it may not get more colourful than where it started.
    const auto step = [&](const QString &from, const char *name) { return capChroma(shift(from, ramp["steps"][QLatin1String(name)].toDouble()), oklchOf(from).c); };
    for (const char *name : {"g2", "g3", "g4"}) out[QString("ui-") + name] = step(surface, name);
    out["ui-ink-2"] = step(text, "ink2");
    out["ui-ink-3"] = step(text, "ink3");
    out["ui-boundary"] = step(text, "boundary");
    out["timeline-bar-group-shade"] = step(ground, "barGroup");

    const std::pair<const char *, const char *> fixed[] = {
        {"ui-rec", "rec"}, {"ui-rec-text", "recText"}, {"ui-solo", "solo"}, {"ui-signal-audio", "signalAudio"}, {"ui-signal-events", "signalEvents"},
        {"ui-signal-parameter", "signalParameter"}, {"ui-signal-video", "signalVideo"}, {"ui-band-1", "band1"}, {"ui-band-2", "band2"},
        {"ui-band-3", "band3"}, {"ui-band-4", "band4"}, {"plugin-gold", "pluginGold"}, {"plugin-gold-muted", "pluginGoldMuted"},
        {"plugin-gold-wash", "pluginGoldWash"}};
    for (const auto &[name, key] : fixed) out[name] = ramp["semantic"][QLatin1String(key)].toString();
    return out;
}

// ── Old files: runtime/chromeMigration.ts ───────────────────────────────────

static QString plainHex(const QJsonValue &v)   // #RRGGBB, or nothing
{
    static const QRegularExpression hex = whole("#([0-9a-fA-F]{3}|[0-9a-fA-F]{6})");
    const QString text = v.toString().trimmed();
    return fits(hex, text) ? hexOf(rgbOf(text)) : QString();
}

// Panels and text lose their tint, the grey tiers follow the ramp, and the old cyan fills go when the accent is not cyan.
static void bringUpToDate(QJsonObject &values, QSet<QString> &detached, const QJsonValue &ramp)
{
    const auto cap = [&](std::initializer_list<const char *> names, double most) {
        for (const char *name : names)
            if (const QString hex = plainHex(values.value(QLatin1String(name))); !hex.isEmpty() && oklchOf(hex).c > most) values[QLatin1String(name)] = capChroma(hex, most);
    };
    cap({"ui-g0", "ui-g1", "ui-g2", "ui-g3", "bg-primary", "bg-surface", "bg-inset", "preview-loaded-bg", "bg-secondary", "bg-tertiary", "bg-hover",
         "bg-active", "bg-elevated"}, 0.01);
    cap({"text", "text-muted", "text-subtle", "text-placeholder", "border-subtle", "ui-ink", "ui-ink-2", "ui-ink-3", "ui-boundary", "ui-g4", "text-inverse"}, 0.008);

    const std::pair<const char *, const char *> tiers[] = {{"text-muted", "ui-ink-2"}, {"text-subtle", "ui-ink-3"}, {"text-placeholder", "ui-ink-3"}, {"border-subtle", "ui-g4"}};
    for (const auto &[name, tier] : tiers) {
        if (values.contains(QLatin1String(name)) || detached.contains(name)) continue;
        values[QLatin1String(name)] = QString("var(--theme-%1)").arg(tier);
        detached += name;
    }

    QString accent = plainHex(values.value("accent"));
    if (accent.isEmpty()) accent = generated()["ramps"][rampFor(ramp, plainHex(values.value("bg-surface")))]["base"]["--theme-accent"].toString();
    if (accent == "#33CED6") return;
    static const QRegularExpression oldCyan(R"(^rgba\(\s*51\s*,\s*206\s*,\s*214\b)", QRegularExpression::CaseInsensitiveOption);
    for (const char *name : {"accent-bg-subtle", "accent-bg-medium"}) {
        if (!fits(oldCyan, values.value(QLatin1String(name)).toString().trimmed())) continue;
        values.remove(QLatin1String(name));
        detached -= name;
    }
}

ThemeFile readTheme(const QByteArray &json, bool shipped)
{
    const QJsonDocument document = QJsonDocument::fromJson(json);
    const QJsonObject theme = document.object();
    ThemeFile file;
    file.problem = document.isObject() ? problemWith(theme) : "it is not a theme file";
    file.name = theme["name"].toString();
    if (!file.problem.isEmpty()) return file;

    QJsonObject own;                           // the theme's own values, without "--theme-"
    const QJsonObject tokens = theme["tokens"].toObject();
    for (auto it = tokens.begin(); it != tokens.end(); ++it) own[it.key().mid(PREFIX)] = it.value();
    QSet<QString> detached;
    for (const QJsonValue &name : theme["derivationDetached"].toArray()) detached += name.toString().mid(PREFIX);
    const QJsonValue locked = theme["locked"];
    if (!shipped && !locked.toBool() && locked.toString().isEmpty() && locked.toDouble() == 0 && theme["chromeModel"].toDouble() < CHROME_MODEL)
        bringUpToDate(own, detached, theme["ramp"]);

    file.ramp = rampFor(theme["ramp"], own.value("bg-surface").toString());
    const QJsonObject ramp = generated()["ramps"][file.ramp].toObject();
    Values base;
    for (const char *name : {"bg-primary", "bg-surface", "text", "accent", "danger"})
        base[name] = own.value(QLatin1String(name)).toString(ramp["base"][QString("--theme-") + name].toString());
    const Values derived = derive(base, ramp);

    for (const Token &token : themeTokens()) {
        file.values[token.name] = token.derivation == "base" ? base[token.name]
            : token.derivation == "derived-formula" ? (detached.contains(token.name) ? QString() : derived[token.name])
            : token.derivation == "derived-var" ? QString("var(%1)").arg(token.value) : token.value;
        if (const QJsonValue v = own.value(token.name); !v.isUndefined()) file.values[token.name] = v.isString() ? v.toString() : gradientText(v);
    }
    return file;
}

// ── From CSS text to something to draw with ─────────────────────────────────

static std::optional<QString> follow(const Values &values, const QString &name, QStringList &from)
{
    if (from.contains(name) || values.value(name).isEmpty()) return {};
    from += name;
    QString text = values[name];
    static const QRegularExpression reference(R"(var\(\s*--(?:theme-)?([\w-]+)\s*(?:,((?:[^()]|\([^()]*\))*))?\))");
    for (QRegularExpressionMatch match; (match = reference.match(text)).hasMatch();) {
        const std::optional<QString> value = follow(values, match.captured(1), from);
        if (!value && !match.hasCaptured(2)) { from.removeLast(); return {}; }
        text.replace(match.capturedStart(), match.capturedLength(), value.value_or(match.captured(2).trimmed()));
        if (text.size() > 10000) { from.removeLast(); return {}; }   // references that multiply
    }
    from.removeLast();
    return text;
}

std::optional<QString> followReferences(const Values &values, const QString &name)
{
    QStringList from;
    return follow(values, name, from);
}

static std::optional<QColor> colourFrom(const QString &written)
{
    const QString text = written.trimmed();
    if (!isColour(text)) {
        const QColor named = text.startsWith('#') ? QColor() : QColor::fromString(text);
        return named.isValid() ? std::optional(named) : std::nullopt;
    }
    if (text.startsWith('#')) {
        const Rgb c = rgbOf(text);
        return QColor(int(c.r), int(c.g), int(c.b), text.size() == 9 ? text.last(2).toInt(nullptr, 16) : 255);
    }
    static const QRegularExpression numbers(R"(\d*\.?\d+)");
    QList<double> n;
    for (const QRegularExpressionMatch &match : numbers.globalMatch(text)) n += match.captured().toDouble();
    const Rgb c = text.startsWith("rgb") ? Rgb{n[0], n[1], n[2]} : rgbOf(Hsl{n[0], n[1], n[2]});
    QColor colour(byte(c.r), byte(c.g), byte(c.b));
    if (n.size() > 3) colour.setAlphaF(float(std::min(n[3], 1.0)));
    return colour;
}

std::optional<QColor> colourOf(const Values &values, const QString &name)
{
    const std::optional<QString> text = followReferences(values, name);
    return text ? colourFrom(*text) : std::nullopt;
}

std::optional<QList<Shadow>> shadowsOf(const Values &values, const QString &name)
{
    std::optional<QString> text = followReferences(values, name);
    if (!text) return {};
    if (text->startsWith("drop-shadow(")) text = text->mid(12).chopped(1);
    QList<Shadow> shadows;
    if (text->trimmed() == "none") return shadows;
    static const QRegularExpression between(R"(,(?![^(]*\)))"), space(R"(\s+(?![^(]*\)))"), length = whole(R"(-?(?:\d*\.?\d+px|0))");
    for (const QString &one : text->split(between)) {
        Shadow shadow;
        QList<double> lengths;
        for (const QString &word : one.trimmed().split(space)) {
            if (word == "inset") shadow.inset = true;
            else if (fits(length, word)) lengths += QString(word).remove("px").toDouble();
            else if (const auto colour = colourFrom(word)) shadow.colour = *colour;
            else return {};
        }
        if (lengths.size() < 2 || lengths.size() > 4 || !shadow.colour.isValid()) return {};
        lengths.resize(4);
        shadow.x = lengths[0], shadow.y = lengths[1], shadow.blur = lengths[2], shadow.spread = lengths[3];
        shadows += shadow;
    }
    return shadows;
}
