#pragma once
#include <QString>
#include <QStringList>
#include <optional>

// What a value control calculates: where a value sits on its way from minimum to maximum, how far a drag or a step takes it,
// and how it is written and read. No window, no mouse. Same rules as ui/src/ui-kit (valueScale, valueDragCore, format, parse).

struct Scale {
    enum Curve { Linear, Skew, Log, Decibels };  // Decibels is the mixer's fader: nothing at the bottom, 0 dB at 3/4, +12 on top
    Curve curve = Linear;
    double from = 0, to = 1, skew = 1;

    double toNorm(double value) const;           // 0 to 1
    double fromNorm(double norm) const;
    double clamp(double value) const;
    double step(double value, double count, double inValue, double inNorm) const;  // inValue wins if it is over 0
};

// Rounds to a multiple of `grid`, halves upwards. 0: not at all.
double onGrid(double value, double grid);

// The distance counts, not the place: taking hold of a control never moves it. Shift is ten times finer, for as long as it is
// held, or for the whole drag if it was held at the start. Changing it half way continues from where the value is.
struct Drag {
    Drag(const Scale &scale, double value, double at, bool shift);
    double move(const Scale &scale, double pixelsForAll, double grid, double at, bool shift);  // `at` grows with the value
    double start;

private:
    double m_at, m_norm;
    bool m_startedFine, m_fine;
};

struct ValueFormat {
    int decimals = -1;                           // -1: what is usual for the unit
    bool plus = false;                           // +3.0 dB
    bool bare = false;                           // without the unit
};
QString formatValue(double value, const QString &unit, const ValueFormat &format = {});
std::optional<double> parseValue(const QString &text, const QString &unit);

// Note lengths and other lists: the value is a place in the list. "1/8 dotted" and "1/8d" are "1/8D".
std::optional<double> parseLabel(const QString &text, const QStringList &labels);
