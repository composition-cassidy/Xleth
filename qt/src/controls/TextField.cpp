#include "TextField.h"
#include "Theme.h"
#include <QKeyEvent>
#include <QtQuick/private/qquickaccessibleattached_p.h>
#include <QtQuick/private/qquicktextinput_p.h>

TextField::TextField(QQuickItem *parent) : Control(parent)
{
    setFlag(ItemIsFocusScope);               // before it has a child
    m_input = new QQuickTextInput(this);
    setActiveFocusOnTab(false);
    setImplicitWidth(160);
    m_input->setFocus(true);
    m_input->setActiveFocusOnTab(true);
    m_input->setClip(true);
    m_input->setVAlign(QQuickTextInput::AlignVCenter);
    m_input->setRenderType(QQuickTextInput::NativeRendering);
    auto *reader = qobject_cast<QQuickAccessibleAttached *>(qmlAttachedPropertiesObject<QQuickAccessibleAttached>(m_input));
    reader->setRole(QAccessible::EditableText);
    connect(this, &Control::labelChanged, this, [this, reader] { reader->setName(m_label); });
    connect(m_input, &QQuickTextInput::textChanged, this, [this] { emit textChanged(); update(); });
    connect(m_input, &QQuickTextInput::textEdited, this, &TextField::edited);
    connect(this, &Control::changed, this, &TextField::arrange);
    connect(&Theme::get(), &Theme::changed, this, &TextField::arrange);
    connect(this, &QQuickItem::activeFocusChanged, this, &TextField::arrange);
    arrange();
}

// shortcut: letters are a little thinner while typing, as Qt draws those itself. Until somebody minds.
void TextField::makeSmall(Brush::Align align)
{
    m_small = true;
    m_input->setHAlign(align == Brush::Right ? QQuickTextInput::AlignRight : QQuickTextInput::AlignHCenter);
    arrange();
}

void TextField::arrange()
{
    setImplicitHeight(m_small ? 18 : heightOf(m_size));
    const double inside = m_small ? 3 : 9;       // the border and the space after it
    m_input->setPosition({inside, 0});
    m_input->setSize({std::max(0.0, width() - 2 * inside), height()});
    m_input->setFont(Brush::font(12, m_small ? 500 : 400, m_mono));
    const Theme &theme = Theme::get();
    // Otherwise paint() writes it, like all other text. Not by opacity: that hides the field from screen readers.
    m_input->setColor(typing() ? theme.colour("ui-ink") : QColor(Qt::transparent));
    m_input->setSelectedTextColor(m_input->color());
    m_input->setSelectionColor(typing() ? theme.colour("focus-ring") : QColor(Qt::transparent));
}

void TextField::geometryChange(const QRectF &now, const QRectF &before)
{
    Control::geometryChange(now, before);
    arrange();
}

QString TextField::text() const { return m_input->text(); }
void TextField::setText(const QString &text) { if (text != m_input->text()) m_input->setText(text); }
void TextField::selectAll() { m_input->selectAll(); }
bool TextField::typing() const { return m_input->hasActiveFocus(); }
bool TextField::focusShown() const { return look() == Live ? typing() : look() == Focused; }

// What the text itself has no use for.
void TextField::keyPressEvent(QKeyEvent *event)
{
    if (event->key() != Qt::Key_Return && event->key() != Qt::Key_Enter) return event->ignore();
    emit accepted();
}

void TextField::mousePressEvent(QMouseEvent *) { m_input->forceActiveFocus(Qt::MouseFocusReason); }  // on the border

void TextField::paint(Brush &brush) const
{
    const Theme &theme = Theme::get();
    const QRectF all(0, 0, width(), height());
    if (m_small) return brush.box(all, theme.colour("ui-g0"), theme.colour(m_invalid ? "ui-rec" : "ui-select"));
    brush.box(all, theme.colour(hovered() ? "ui-g1" : "ui-g0"), theme.colour(m_invalid ? "ui-clip" : "ui-boundary"));
    const bool empty = text().isEmpty();
    if (empty || !typing()) brush.text(all.adjusted(9, 0, -9, 0), Brush::Left, empty ? m_placeholder : text(), 12, 400, theme.colour(empty ? "ui-ink-3" : "ui-ink"), m_mono);
    if (focusShown()) brush.outline(all, theme.colour("ui-select"), 0);
}
