#include "Button.h"
#include "Theme.h"
#include <QPainterPath>
#include <QtQuick/private/qquickaccessibleattached_p.h>

static QQuickAccessibleAttached *reader(QObject *item) { return qobject_cast<QQuickAccessibleAttached *>(qmlAttachedPropertiesObject<QQuickAccessibleAttached>(item)); }

Button::Button(QQuickItem *parent) : Control(parent)
{
    QQuickAccessibleAttached *accessible = reader(this);
    accessible->setRole(QAccessible::Button);
    connect(accessible, &QQuickAccessibleAttached::pressAction, this, &Button::click);
    connect(accessible, &QQuickAccessibleAttached::toggleAction, this, &Button::click);
    const auto arrange = [this, accessible] {
        accessible->setName(m_label.isEmpty() ? m_text : m_label);
        accessible->set_checkable(m_canBeOn);
        accessible->set_checked(m_canBeOn && m_on);
        if (accessible->role() == QAccessible::CheckBox) return;
        setImplicitHeight(heightOf(m_size));
        const double words = Brush::width(m_text, 12, 500), icon = m_icon.isEmpty() ? 0 : m_text.isEmpty() ? 16 : 14;
        setImplicitWidth(m_text.isEmpty() ? heightOf(m_size) : std::max(24.0, std::ceil(words + icon + (icon > 0 ? 4 : 0) + 18)));
    };
    connect(this, &Control::changed, this, arrange);
    arrange();
}

void Button::click()
{
    if (!isEnabled()) return;
    const bool next = !m_on;
    emit clicked();
    if (m_canBeOn) emit toggled(next);
}

void Button::mousePressEvent(QMouseEvent *event)
{
    Control::mousePressEvent(event);
    m_down = true;
}

void Button::mouseMoveEvent(QMouseEvent *event)
{
    if (const bool inside = contains(event->position()); inside != m_down) { m_down = inside; update(); }
}

void Button::mouseReleaseEvent(QMouseEvent *event)
{
    const bool pressed = m_down && contains(event->position());
    mouseUngrabEvent();
    if (pressed) click();
}

void Button::mouseUngrabEvent() { m_down = false; update(); }

void Button::keyPressEvent(QKeyEvent *event)
{
    if (event->key() != Qt::Key_Return && event->key() != Qt::Key_Enter) return event->ignore();
    showFocus();
    if (!event->isAutoRepeat()) click();
}

void Button::paint(Brush &brush) const
{
    const Theme &theme = Theme::get();
    const auto c = [&](const char *name) { return theme.colour(name); };
    const bool chip = m_kind == Primary || (m_on && !m_quiet), raised = m_on && m_quiet, over = hovered(), down = looksActive();
    QColor back = c("ui-g3"), border = c("ui-boundary"), ink = c("ui-ink");
    if (chip) { back = border = c("ui-on-bg"); ink = c("ui-on-fg"); }
    else if (raised) { if (over) border = c("ui-ink-2"); }
    else if (m_kind == Ghost) { back = border = Qt::transparent; ink = c("ui-ink-2"); }
    else if (m_kind == Danger) { border = c("ui-clip"); ink = c("semantic-danger-text"); }
    if (over && m_kind == Primary) border = c("ui-value");
    else if (over && !raised) { back = c(m_kind == Ghost ? "ui-g3" : "ui-g2"); ink = c("ui-ink"); }
    if (down) { back = c("ui-g0"); ink = c("ui-ink"); }

    const QRectF all(0, 0, width(), height());
    brush.box(all, back, border);
    if (m_text.isEmpty()) {
        if (!m_keyHint.isEmpty() && (over || focusShown())) brush.text(all, Brush::Middle, m_keyHint, 11, 600, ink, true);
        else if (!m_icon.isEmpty()) brush.icon(all.center(), 16, m_icon, m_on, ink);
    } else if (m_icon.isEmpty()) {
        brush.text(all.adjusted(5, 0, -5, 0), Brush::Middle, m_text, 12, 500, ink);
    } else {
        const double words = std::min(Brush::width(m_text, 12, 500), width() - 36), left = (width() - words - 18) / 2;
        brush.icon({m_iconAtEnd ? left + words + 11 : left + 7, height() / 2}, 14, m_icon, m_on, ink);
        brush.text({m_iconAtEnd ? left : left + 18, 0, words + 0.5, height()}, Brush::Left, m_text, 12, 500, ink);
    }
    if (focusShown()) brush.outline(all, c("ui-select"), 1);
}

CheckBox::CheckBox(QQuickItem *parent) : Button(parent)
{
    m_canBeOn = true;
    reader(this)->setRole(QAccessible::CheckBox);
    const auto arrange = [this] {
        reader(this)->set_checkStateMixed(m_mixed);
        setImplicitHeight(24);
        setImplicitWidth(m_text.isEmpty() ? 24 : 22 + std::ceil(Brush::width(m_text, 12, 400)));
    };
    connect(this, &Control::changed, this, arrange);
    arrange();
}

void CheckBox::paint(Brush &brush) const
{
    const Theme &theme = Theme::get();
    const bool filled = m_on || m_mixed;
    const double top = (height() - 14) / 2;
    const QRectF box = brush.sharp({0, top, 14, 14});
    brush.box(box, theme.colour(filled ? "ui-on-bg" : "ui-g0"), theme.colour(filled ? "ui-on-bg" : "ui-boundary"));
    const QColor mark = theme.colour("ui-on-fg");
    if (m_mixed) {
        brush.fill({box.center().x() - 4, box.center().y() - 1, 8, 2}, mark);
    } else if (m_on) {
        QPainter &p = brush.painter;             // two sides of a small box, turned by 45 degrees
        p.save();
        p.translate(box.center() + QPointF(0, -1));
        p.rotate(45);
        p.fillRect(QRectF(-0.5, -3.5, 2, 7), mark);
        p.fillRect(QRectF(-1.5, 1.5, 1, 2), mark);
        p.restore();
    }
    if (!m_text.isEmpty()) brush.text({22, 0, width() - 22, height()}, Brush::Left, m_text, 12, 400, theme.colour("ui-ink"));
    if (focusShown()) brush.outline(box, theme.colour("ui-select"), 1);
}
