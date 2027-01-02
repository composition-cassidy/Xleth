#include "ValueControl.h"
#include "Theme.h"
#include <QGuiApplication>
#include <QPainterPath>
#include <QQuickWindow>
#include <QtQuick/private/qaccessiblequickitem_p.h>
#include <QtQuick/private/qquickaccessibleattached_p.h>
#include <cmath>

static QPointer<ValueControl> s_dragged;

// ── For screen readers ──────────────────────────────────────────────────────

static double finite(double v) { return std::isfinite(v) ? v : v < 0 ? -96 : 0; }

// "Cutoff, slider, 455 Hz". Qt alone would read the bare number.
class ValueReader : public QAccessibleQuickItem {
public:
    explicit ValueReader(ValueControl *control) : QAccessibleQuickItem(control), m_control(control) {}
    QString text(QAccessible::Text what) const override { return what == QAccessible::Value ? m_control->valueText() : QAccessibleQuickItem::text(what); }
    QVariant currentValue() const override { return finite(m_control->shown()); }
    QVariant minimumValue() const override { return finite(m_control->scale().fromNorm(0)); }
    QVariant maximumValue() const override { return finite(m_control->scale().fromNorm(1)); }
    QVariant minimumStepSize() const override { return 0.0; }
    void setCurrentValue(const QVariant &value) override { if (m_control->isEnabled()) m_control->set(value.toDouble()); }

private:
    ValueControl *m_control;
};

static QAccessibleInterface *readerFor(const QString &className, QObject *object)
{
    return className == "ValueControl" ? new ValueReader(static_cast<ValueControl *>(object)) : nullptr;
}

// ── The value ───────────────────────────────────────────────────────────────

ValueControl::ValueControl(QQuickItem *parent) : Control(parent)
{
    static const bool once = [] { QAccessible::installFactory(readerFor); return true; }();
    Q_UNUSED(once)
    qobject_cast<QQuickAccessibleAttached *>(qmlAttachedPropertiesObject<QQuickAccessibleAttached>(this))->setRole(QAccessible::Slider);
    setKeepMouseGrab(true);                      // a list that it sits in does not take a drag over
    connect(this, &Control::changed, this, &ValueControl::refresh);
}

ValueControl::~ValueControl()
{
    letGo();
    delete std::exchange(m_field, nullptr);      // or it tells half a control that typing ended
}

Scale ValueControl::scale() const
{
    if (!m_labels.isEmpty()) return {Scale::Linear, 0, double(m_labels.size() - 1)};
    return {Scale::Curve(m_curve), m_from, m_to, m_skew};
}

void ValueControl::setValue(double value)
{
    if (value == m_value || (std::isnan(value) && std::isnan(m_value))) return;
    m_value = value;
    emit valueChanged();
    refresh();
}

QString ValueControl::textOf(double value) const
{
    if (m_format.isCallable()) return m_format.call({value}).toString();
    if (!m_labels.isEmpty()) return std::isnan(value) ? formatValue(value, {}) : m_labels[int(scale().clamp(onGrid(value, 1)))];
    return formatValue(value, m_unit, {m_decimals, m_plus});
}

std::optional<double> ValueControl::read(const QString &text) const
{
    if (m_parse.isCallable()) {
        const QJSValue value = m_parse.call({text});
        return value.isNumber() && !std::isnan(value.toNumber()) ? std::optional(value.toNumber()) : std::nullopt;
    }
    return m_labels.isEmpty() ? parseValue(text, m_unit) : parseLabel(text, m_labels);
}

// Everything that is drawn or read out follows from the value, and is worked out here, not while drawing.
void ValueControl::refresh()
{
    if (!isComponentComplete()) return;
    const QString before = m_text;
    m_text = textOf(shown());
    m_untouched = !std::isnan(m_default) && m_text == textOf(m_default);
    update();
    emit shownChanged();
    if (m_text != before && QAccessible::isActive()) {
        QAccessibleValueChangeEvent event(this, finite(shown()));
        QAccessible::updateAccessibility(&event);
    }
}

void ValueControl::componentComplete() { Control::componentComplete(); refresh(); }

double ValueControl::centreNorm() const
{
    const Scale s = scale();
    const double low = s.fromNorm(0), high = s.fromNorm(1);
    return s.toNorm(!std::isnan(m_centre) ? m_centre : low < 0 && high > 0 ? 0 : (low + high) / 2);
}

void ValueControl::set(double wanted)
{
    const double next = scale().clamp(onGrid(scale().clamp(wanted), m_labels.isEmpty() ? m_grid : 1));
    if (next == m_value) return;
    emit change(next);
    emit commit(next);
}

void ValueControl::step(double count, double times)
{
    set(scale().step(m_value, count * times, m_labels.isEmpty() ? m_step : 1, 0.01));
}

QString ValueControl::hintMods() const
{
    if (!m_hintMods.isEmpty()) return m_hintMods;
    const QString all = "Drag: change · Shift: fine · Ctrl+click: reset · Double-click: type";
    return m_wheel ? all + " · Wheel: step" : all;
}

// ── Dragging ────────────────────────────────────────────────────────────────

double ValueControl::position(const QMouseEvent &event) const { return horizontal() ? event.scenePosition().x() : -event.scenePosition().y(); }

void ValueControl::mousePressEvent(QMouseEvent *event)
{
    Control::mousePressEvent(event);             // and with it, typing ends
    if (!(event->modifiers() & (Qt::ControlModifier | Qt::MetaModifier))) {
        if (!m_drag) QGuiApplication::setOverrideCursor(cursor());   // also where the mouse leaves the control
        m_drag.emplace(scale(), m_value, position(*event), event->modifiers() & Qt::ShiftModifier);
        s_dragged = this;
        return refresh();
    }
    if (isSignalConnected(QMetaMethod::fromSignal(&ValueControl::reset))) return emit reset();
    const double start = std::isnan(m_default) ? scale().fromNorm(0) : m_default;
    emit change(start);
    emit commit(start);
}

void ValueControl::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_drag) return;
    m_live = m_drag->move(scale(), m_sweep > 0 ? m_sweep : pixelsForAll(), m_labels.isEmpty() ? m_grid : 1, position(*event), event->modifiers() & Qt::ShiftModifier);
    m_changeDue = true;
    polish();
    refresh();
}

// Once before the next picture, however often the mouse moved.
void ValueControl::updatePolish()
{
    if (!std::exchange(m_changeDue, false) || !m_live) return;
    emit change(*m_live);
}

void ValueControl::mouseReleaseEvent(QMouseEvent *)
{
    if (!m_drag) return;
    const std::optional<double> last = m_live;   // nothing, after a click
    letGo();
    m_changeDue = false;
    if (last) emit commit(*last);                // first, so that it does not jump back for a moment
    m_live.reset();
    refresh();
}

void ValueControl::letGo()
{
    if (!m_drag) return;
    m_drag.reset();
    QGuiApplication::restoreOverrideCursor();
}

void ValueControl::stop()
{
    if (!m_drag) return;
    const double start = m_drag->start;
    const bool moved = m_live.has_value();
    letGo();
    m_live.reset();
    m_changeDue = false;
    if (moved) { emit change(start); emit cancel(start); }
    refresh();
}

bool ValueControl::cancelDrag()
{
    if (!s_dragged || !s_dragged->dragging()) return false;
    s_dragged->stop();
    return true;
}

void ValueControl::focusOutEvent(QFocusEvent *event)
{
    stop();
    Control::focusOutEvent(event);
}

void ValueControl::itemChange(ItemChange change, const ItemChangeData &data)
{
    if ((change == ItemEnabledHasChanged || change == ItemVisibleHasChanged) && !data.boolValue) { stop(); stopTyping(false, false); }
    Control::itemChange(change, data);
}

// ── Keys and wheel ──────────────────────────────────────────────────────────

void ValueControl::keyPressEvent(QKeyEvent *event)
{
    if (typing()) {                              // what the text has no use for. Nobody else gets it either
        if (event->key() == Qt::Key_Escape) stopTyping(false, true);
        else if (event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab) event->ignore();
        return;
    }
    if (dragging()) return event->key() == Qt::Key_Escape ? stop() : event->ignore();
    if (event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) return event->ignore();
    const double times = event->modifiers() & Qt::ShiftModifier ? 10 : 1;
    switch (event->key()) {
    case Qt::Key_Up: case Qt::Key_Right: step(1, times); break;
    case Qt::Key_Down: case Qt::Key_Left: step(-1, times); break;
    case Qt::Key_PageUp: step(1, 10); break;
    case Qt::Key_PageDown: step(-1, 10); break;
    case Qt::Key_Return: case Qt::Key_Enter: case Qt::Key_F2: startTyping(); break;
    default: return event->ignore();
    }
    showFocus();
}

void ValueControl::wheelEvent(QWheelEvent *event)
{
    const int turned = event->angleDelta().y() ? event->angleDelta().y() : event->angleDelta().x();
    if (!m_wheel || typing() || dragging() || !turned || event->modifiers() & Qt::ControlModifier || !takeWheel()) return event->ignore();
    step(turned > 0 ? 1 : -1, event->modifiers() & Qt::ShiftModifier ? 0.1 : 1);
}

// ── Typing ──────────────────────────────────────────────────────────────────

void ValueControl::mouseDoubleClickEvent(QMouseEvent *event)
{
    mousePressEvent(event);
    stop();
    startTyping();
}

void ValueControl::startTyping()
{
    if (typing() || !isEnabled()) return;
    m_field = new TextField(this);
    m_field->makeSmall(typingAlign());
    m_field->setLabel(label());
    m_field->setPosition(typingPlace().topLeft());
    m_field->setSize(typingPlace().size());
    m_field->setText(m_typedFrom = m_text);
    m_field->selectAll();
    m_field->forceActiveFocus(Qt::OtherFocusReason);
    setZ(z() + 1);                               // shortcut: above its neighbours only, fine until a fader is typed into inside a mixer strip
    connect(m_field, &TextField::edited, this, [this] { if (m_field->invalid()) m_field->setInvalid(false); });
    connect(m_field, &TextField::accepted, this, [this] { stopTyping(true, true); });
    connect(m_field, &QQuickItem::activeFocusChanged, this, [this](bool active) { if (!active) stopTyping(true, false); });
    refresh();
}

void ValueControl::stopTyping(bool take, bool backHere)
{
    if (!typing()) return;
    TextField *field = m_field;
    const QString text = field->text();
    // Left as it was: not rounded to what it says.
    const std::optional<double> typed = text == m_typedFrom ? std::optional(m_value) : read(text);
    if (take && !typed && backHere) return field->setInvalid(true);
    m_field = nullptr;
    disconnect(field, nullptr, this, nullptr);
    field->setVisible(false);
    field->deleteLater();
    setZ(z() - 1);
    if (backHere) { forceActiveFocus(Qt::OtherFocusReason); showFocus(); }
    refresh();
    if (!take || !typed) return;
    if (m_inherited && backHere && text == m_typedFrom) { emit change(m_value); emit commit(m_value); }
    else set(*typed);
}

// ── Looks ───────────────────────────────────────────────────────────────────

Knob::Knob(QQuickItem *parent) : ValueControl(parent)
{
    setCursor(Qt::SizeVerCursor);
    setImplicitWidth(56);
    const auto arrange = [this] {
        setImplicitHeight(std::max(24.0, 8 + m_size + (m_hideLabel ? 0 : 16) + (m_hideValue ? 0 : 18)));
    };
    connect(this, &Control::changed, this, arrange);
    arrange();
}

double Knob::dialTop() const { return m_hideValue ? (height() - m_size - (m_hideLabel ? 0 : 16)) / 2 + (m_hideLabel ? 0 : 16) : m_hideLabel ? 4 : 20; }

QRectF Knob::typingPlace() const
{
    return m_hideValue ? QRectF(1, (height() - 18) / 2, width() - 2, 18) : QRectF(2, dialTop() + m_size + 2, width() - 4, 18);
}

void Knob::paint(Brush &brush) const
{
    const Theme &theme = Theme::get();
    const QColor ink = theme.colour("ui-ink"), quiet = theme.colour("ui-ink-2"), value = theme.colour("ui-value");
    const QRectF dial(brush.sharp({(width() - m_size) / 2, dialTop(), m_size, m_size}).topLeft(), QSizeF(m_size, m_size));
    const QPointF middle = dial.center();
    const double n = norm(), r = m_size / 2 - 4;
    const auto degrees = [](double norm) { return 135 + 270 * norm; };   // clockwise, from three o'clock
    const auto at = [&](double degrees, double radius) { return middle + radius * QPointF(std::cos(qDegreesToRadians(degrees)), std::sin(qDegreesToRadians(degrees))); };
    const auto arc = [&](double from, double to, const QColor &colour, double width) {
        if (std::abs(to - from) < 0.05) return;
        const QRectF ring(middle.x() - r, middle.y() - r, 2 * r, 2 * r);
        QPainterPath path;
        path.arcMoveTo(ring, -from);
        path.arcTo(ring, -from, from - to);
        brush.painter.strokePath(path, QPen(colour, width, Qt::SolidLine, Qt::FlatCap));
    };
    const auto spoke = [&](double angle, double from, double to, const QColor &colour, double width) {
        brush.painter.setPen(QPen(colour, width, Qt::SolidLine, Qt::FlatCap));
        brush.painter.drawLine(at(angle, from), at(angle, to));
    };
    if (m_minimal) {
        const double disc = m_size / 2 - 1;
        brush.painter.setPen(QPen(theme.colour("ui-boundary"), 1));
        brush.painter.setBrush(theme.colour("ui-g3"));
        brush.painter.drawEllipse(middle, disc, disc);
        spoke(degrees(n), disc * 0.2, disc - 0.5, looksActive() ? value : ink, 2);
    } else {
        const double zero = m_bipolar ? centreNorm() : 0;
        arc(degrees(0), degrees(1), theme.colour("ui-boundary"), 1.5);
        arc(degrees(std::min(zero, n)), degrees(std::max(zero, n)), value, 2.5);
        if (m_bipolar) spoke(degrees(zero), r + 1.5, r + 3.5, quiet, 1.5);
        spoke(degrees(n), r - 6, r + 2, ink, 2);
    }
    if (!m_hideLabel) brush.text({0, dialTop() - 16, width(), 14}, Brush::Middle, m_label, 11, 400, hovered() ? ink : quiet);
    if (!m_hideValue && !typing()) brush.text({0, dialTop() + m_size + 2, width(), 16}, Brush::Middle, valueText(), 12, 500, looksActive() ? value : untouched() ? quiet : ink);
    if (focusShown()) brush.outline({0, 0, width(), height()}, theme.colour("ui-select"), 0);
}

NumberBox::NumberBox(QQuickItem *parent) : ValueControl(parent)
{
    setCursor(Qt::SizeHorCursor);
    const auto arrange = [this] { setImplicitHeight(heightOf(m_size)); };
    setImplicitWidth(72);
    connect(this, &Control::changed, this, arrange);
    arrange();
}

double NumberBox::captionWidth(double room) const
{
    return m_hideLabel ? 0 : std::min(std::max(room, 0.0), Brush::width(m_caption.isEmpty() ? m_label : m_caption, 11, 400));
}

QRectF NumberBox::typingPlace() const
{
    const double left = 5 + (captionWidth(40) > 0 ? captionWidth(40) + 4 : 0);
    return {left, (height() - 3 - 18) / 2, width() - 5 - left, 18};
}

void NumberBox::paint(Brush &brush) const
{
    const Theme &theme = Theme::get();
    const QColor ink = theme.colour("ui-ink"), quiet = theme.colour("ui-ink-2"), value = theme.colour("ui-value");
    const QRectF all(0, 0, width(), height());
    brush.box(all, theme.colour(hovered() ? "ui-g2" : "ui-g3"), theme.colour(looksActive() ? "ui-value" : "ui-boundary"));
    if (m_fill) {
        const double n = norm(), zero = m_bipolar ? centreNorm() : 0, edge = brush.line(1), room = width() - 2 * edge;
        const double a = std::min(zero, n), b = std::max(zero, n);
        if (b > a) brush.fill({edge + a * room, height() - edge - 3, (b - a) * room, 3}, value);
    }
    const double words = Brush::width(valueText(), 12, 500), caption = captionWidth(typing() ? 40 : width() - 10 - words - 4);
    const QRectF line(5, 1, width() - 10, height() - 5);
    if (caption > 0) brush.text({line.left(), line.top(), caption + 0.1, line.height()}, Brush::Left, m_caption.isEmpty() ? m_label : m_caption, 11, 400, quiet);
    if (!typing()) brush.text(line, m_hideLabel ? Brush::Middle : Brush::Right, valueText(), 12, 500, untouched() && !hovered() ? quiet : ink);
    if (focusShown()) brush.outline(all, theme.colour("ui-select"), 1);
}

Slider::Slider(QQuickItem *parent) : ValueControl(parent)
{
    setCursor(Qt::SizeHorCursor);
    setImplicitSize(120, 24);
}

void Slider::paint(Brush &brush) const
{
    const Theme &theme = Theme::get();
    const double middle = height() / 2, travel = width() - 12;
    brush.fill({3, middle - 1, width() - 6, 2}, theme.colour("ui-boundary"));
    if (m_bipolar) brush.fill({3 + centreNorm() * travel + 2, middle - 4, 2, 8}, theme.colour("ui-ink-3"));
    const QRectF cap(3 + norm() * travel, middle - 6, 6, 12);
    brush.box(cap, theme.colour(hovered() ? "ui-g4" : "ui-g3"), theme.colour(looksActive() ? "ui-value" : "ui-boundary"));
    brush.fill({cap.center().x() - 1, cap.top() + 3, 2, 6}, theme.colour("ui-ink"));
    if (focusShown()) brush.outline({0, 0, width(), height()}, theme.colour("ui-select"), 0);
}

Fader::Fader(QQuickItem *parent) : ValueControl(parent)
{
    m_curve = Decibels;
    m_unit = "dB";
    m_default = 0;
    setCursor(Qt::SizeVerCursor);
    setImplicitSize(28, 64);
}

void Fader::paint(Brush &brush) const
{
    const Theme &theme = Theme::get();
    brush.fill({width() / 2 - 1, 0, 2, height()}, theme.colour("ui-boundary"));
    const QRectF cap(3, (1 - norm()) * (height() - 12), width() - 6, 12);
    brush.box(cap, theme.colour(hovered() ? "ui-g4" : "ui-g3"), theme.colour(looksActive() ? "ui-value" : "ui-boundary"));
    brush.fill({cap.left() + 3, cap.center().y() - 1, cap.width() - 6, 2}, theme.colour("ui-ink"));
    if (focusShown()) brush.outline({0, 0, width(), height()}, theme.colour("ui-select"), 0);
}
