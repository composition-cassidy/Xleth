#include "Value.h"
#include <QLocale>
#include <QRegularExpression>
#include <cmath>
#include <limits>

constexpr double INF = std::numeric_limits<double>::infinity();
constexpr double QUIETEST = -96, LOUDEST = 12;   // dB, the ends of the fader
constexpr double FINE = 0.1;

static double unit(double x) { return std::clamp(x, 0.0, 1.0); }

double Scale::toNorm(double v) const
{
    const double span = to - from == 0 ? 1 : to - from;
    switch (curve) {
    case Skew: return unit(std::pow(unit((v - from) / span), skew > 0 ? skew : 1));
    case Log: return v <= from ? 0 : unit(std::log(v / from) / std::log(to / from));
    case Decibels: return v <= QUIETEST ? 0 : v >= LOUDEST ? 1 : v >= 0 ? 0.75 + v / LOUDEST * 0.25 : 0.75 * (1 - std::cbrt(v / QUIETEST));
    default: return unit((v - from) / span);
    }
}

double Scale::fromNorm(double norm) const
{
    const double n = unit(norm);
    switch (curve) {
    case Skew: return from + (to - from) * std::pow(n, 1 / (skew > 0 ? skew : 1));
    case Log: return from * std::pow(to / from, n);
    case Decibels: {
        if (n > 0.75) return (n - 0.75) / 0.25 * LOUDEST;
        const double dB = QUIETEST * std::pow(1 - n / 0.75, 3);
        return dB <= QUIETEST ? -INF : dB;
    }
    default: return from + n * (to - from);
    }
}

double Scale::clamp(double v) const
{
    const double low = fromNorm(0), high = fromNorm(1);
    if (std::isnan(v) || (curve == Decibels && v <= QUIETEST)) return low;
    return std::min(std::max(v, low), high);
}

double Scale::step(double value, double count, double inValue, double inNorm) const
{
    if (inValue <= 0) return clamp(fromNorm(toNorm(value) + count * inNorm));
    const double start = std::isfinite(value) ? value : std::isfinite(fromNorm(0)) ? fromNorm(0) : fromNorm(0.0001);
    return clamp(start + count * inValue);
}

double onGrid(double value, double grid)
{
    if (grid <= 0 || !std::isfinite(value)) return value;
    const double steps = std::floor(value / grid + 0.5);
    return grid < 1 ? steps / std::round(1 / grid) : steps * grid;  // 3 / 10 is 0.3, 3 * 0.1 is not
}

Drag::Drag(const Scale &scale, double value, double at, bool shift)
    : start(value), m_at(at), m_norm(scale.toNorm(value)), m_startedFine(shift), m_fine(shift) {}

double Drag::move(const Scale &scale, double pixelsForAll, double grid, double at, bool shift)
{
    const auto norm = [&] { return m_norm + (at - m_at) / std::max(pixelsForAll, 1.0) * (m_fine ? FINE : 1); };
    if (const bool fine = shift || m_startedFine; fine != m_fine) {
        m_norm = unit(norm());
        m_at = at;
        m_fine = fine;
    }
    return scale.clamp(onGrid(scale.fromNorm(norm()), grid));
}

// ── Writing ─────────────────────────────────────────────────────────────────

// Halves away from zero, as written: 1.005 becomes 1.01, though the computer's 1.005 is a little less.
static double rounded(double positive, int decimals)
{
    const auto shifted = [](double v, int by) { return (QByteArray::number(v, 'f', QLocale::FloatingPointShortest) + 'e' + QByteArray::number(by)).toDouble(); };
    return shifted(std::floor(shifted(positive, decimals) + 0.5), -decimals);
}

QString formatValue(double value, const QString &unit, const ValueFormat &format)
{
    if (std::isnan(value)) return QStringLiteral("—");
    const double size = std::abs(value);
    const auto sign = [&](bool zero) { return zero ? QString() : value < 0 ? QStringLiteral("−") : format.plus ? QStringLiteral("+") : QString(); };
    const auto with = [&](const QString &number, const QString &name) {
        return format.bare || name.isEmpty() ? number : name == "ratio" ? number + " : 1" : number + QChar(0x2009) + name;  // a thin space
    };
    const auto text = [&](double positive, int decimals, const QString &name) {
        const double r = rounded(positive, decimals);
        return with(sign(r == 0) + QString::number(r, 'f', decimals), name);
    };
    if (std::isinf(value)) return with(sign(false) + "inf", unit);
    const auto decimals = [&](int usual) { return format.decimals < 0 ? usual : format.decimals; };

    if (unit.isEmpty()) return format.decimals < 0 ? sign(size == 0) + QString::number(size, 'g', QLocale::FloatingPointShortest) : text(size, format.decimals, {});
    if (unit == "Hz") return rounded(size, decimals(0)) >= 1000 ? text(size / 1000, 2, "kHz") : text(size, decimals(0), unit);
    if (unit == "ms") return text(size, decimals(rounded(size, 1) < 100 ? 1 : 0), unit);
    if (unit == "s" && size >= 59.95) {
        const int all = int(size + 0.5);
        return QString("%1%2:%3").arg(sign(false)).arg(all / 60).arg(all % 60, 2, 10, QChar('0'));
    }
    if (unit == "s") return text(size, decimals(rounded(size, 1) == std::floor(rounded(size, 1)) ? 0 : 1), unit);
    return text(size, decimals(unit == "%" || unit == "kbps" || unit == "dBFS" ? 0 : 1), unit);
}

// ── Reading ─────────────────────────────────────────────────────────────────

static QString plain(QString text)
{
    static const QRegularExpression dashes("[\\x{2212}\\x{2012}-\\x{2014}]"), spaces("[\\x{2009}\\x{202f}\\x{a0}]");
    return text.replace(dashes, "-").replace(spaces, " ").replace(QChar(0x221e), "inf").trimmed().toLower();
}

std::optional<double> parseValue(const QString &typed, const QString &unit)
{
    static const QRegularExpression pattern(R"(\A([+-]?(?:\d+\.?\d*|\.\d+)|[+-]?\s*inf(?:inity)?)\s*(?::\s*([+-]?(?:\d+\.?\d*|\.\d+)))?\s*([a-z%]*)\z)");
    static const QRegularExpression minutes(R"(\A([+-]?)(\d+):([0-5]?\d(?:\.\d+)?)\z)");
    const QString text = plain(typed);
    if (unit == "s") if (const auto m = minutes.match(text); m.hasMatch()) return (m.captured(1) == "-" ? -1 : 1) * (m.captured(2).toDouble() * 60 + m.captured(3).toDouble());
    const QRegularExpressionMatch m = pattern.match(text);
    if (!m.hasMatch()) return {};
    const QString number = m.captured(1), name = m.captured(3);
    const double value = number.contains("inf") ? (number.startsWith('-') ? -INF : INF) : number.toDouble();
    if (std::isinf(value) && !(unit == "ratio" ? true : unit.startsWith("dB") && value < 0)) return {};  // louder than everything is not a level
    if (m.hasCaptured(2)) {
        const double by = m.captured(2).toDouble();
        return unit == "ratio" && by != 0 && name.isEmpty() ? std::optional(value / by) : std::nullopt;
    }
    if (name.isEmpty() || (name == unit.toLower() && unit != "ratio")) return value;
    if (unit == "Hz" && (name == "k" || name == "khz")) return value * 1000;
    if (unit == "ms" && (name == "s" || name == "sec")) return value * 1000;
    return {};
}

static QString noteLength(const QString &typed)
{
    static const QRegularExpression pattern(R"(\A0*([1-9]\d*)/0*([1-9]\d*)(d|dotted|\.|t|triplet|trip)?\z)");
    const QRegularExpressionMatch m = pattern.match(plain(typed).remove(' '));
    if (!m.hasMatch()) return {};
    const QString more = m.captured(3);
    return QString("%1/%2%3").arg(m.captured(1), m.captured(2), more.isEmpty() ? "" : more.startsWith('t') ? "T" : "D");
}

std::optional<double> parseLabel(const QString &typed, const QStringList &labels)
{
    const QString note = noteLength(typed);
    for (int i = 0; i < labels.size(); ++i)
        if (note.isEmpty() ? plain(labels[i]) == plain(typed) : noteLength(labels[i]) == note) return i;
    return {};
}
