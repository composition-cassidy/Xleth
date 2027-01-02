#include "Control.h"
#include "Theme.h"
#include <QElapsedTimer>
#include <QFile>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainterPath>
#include <QQuickWindow>
#include <QSGImageNode>
#include <QSvgRenderer>
#include <QtQuick/private/qquickaccessibleattached_p.h>

constexpr double ROOM = 2;                       // around the control, for the focus ring

// ── Drawing ─────────────────────────────────────────────────────────────────

QFont Brush::font(double size, int weight, bool mono)
{
    QFont font(mono ? QStringList{"IBM Plex Mono", "Consolas"} : QStringList{"Barlow", "Inter", "Noto Sans", "Segoe UI"});
    font.setPixelSize(int(size));
    font.setWeight(QFont::Weight(weight));
    font.setFeature("tnum", 1);                  // digits of one width, so a value does not shake while it changes
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setStyleStrategy(QFont::NoSubpixelAntialias);
    return font;
}

double Brush::width(const QString &text, double size, int weight, bool mono) { return QFontMetricsF(font(size, weight, mono)).horizontalAdvance(text); }

double Brush::line(double width) const { return std::max(1.0, std::floor(width * m_scale + 0.001)) / m_scale; }

QRectF Brush::sharp(const QRectF &r) const
{
    const auto x = [&](double v) { return (std::round(m_origin.x() + v * m_scale) - m_origin.x()) / m_scale; };
    const auto y = [&](double v) { return (std::round(m_origin.y() + v * m_scale) - m_origin.y()) / m_scale; };
    return QRectF(QPointF(x(r.left()), y(r.top())), QPointF(x(r.right()), y(r.bottom())));
}

void Brush::fill(const QRectF &rect, const QColor &colour) { painter.fillRect(sharp(rect), colour); }

void Brush::box(const QRectF &rect, const QColor &fill, const QColor &border, double radius)
{
    const QRectF outer = sharp(rect);
    const double w = line(1);
    QPainterPath path;
    path.addRoundedRect(outer, radius, radius);
    painter.fillPath(path, fill);
    if (border.alpha() == 0) return;
    const double inside = std::max(0.0, radius - w);
    path.addRoundedRect(outer.marginsRemoved({w, w, w, w}), inside, inside);
    painter.fillPath(path, border);              // the ring between the two
}

void Brush::outline(const QRectF &rect, const QColor &colour, double away)
{
    const double d = std::floor(away * m_scale) / m_scale + line(1);
    box(sharp(rect).marginsAdded({d, d, d, d}), Qt::transparent, colour, 2 + d);
}

// Chrome mixes the edges of letters in light, not in colour numbers, and adds some contrast. Without it light letters on a
// dark panel come out thinner than in the Electron app. The sums are Skia's (SkMaskGamma, sRGB, contrast 0.5).
static QList<uchar> strengthen(const QColor &colour)
{
    const auto light = [](double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
    const auto number = [](double l) { return l <= 0.0031308 ? l * 12.92 : 1.055 * std::pow(l, 1 / 2.4) - 0.055; };
    const double letter = 0.2126 * light(colour.redF()) + 0.7152 * light(colour.greenF()) + 0.0722 * light(colour.blueF());
    const double from = number(letter), onto = 1 - from, behind = light(onto);
    QList<uchar> table(256);
    for (int i = 0; i < 256; ++i) {
        const double raw = i / 255.0, covered = raw + (1 - raw) * 0.5 * behind * raw;
        const double seen = std::abs(from - onto) < 1 / 256.0 ? covered : (number(letter * covered + behind * (1 - covered)) - onto) / (from - onto);
        table[i] = uchar(std::clamp(std::max(seen, raw) * 255 + 0.5, 0.0, 255.0));  // dark letters stay as they are: measured
    }
    return table;
}

void Brush::text(const QRectF &rect, Align align, const QString &text, double size, int weight, const QColor &colour, bool mono)
{
    painter.setFont(font(size, weight, mono));
    const QFontMetricsF metrics(painter.font());
    const QString shown = metrics.horizontalAdvance(text) > rect.width() + 0.01 ? metrics.elidedText(text, Qt::ElideRight, rect.width()) : text;
    const double free = rect.width() - metrics.horizontalAdvance(shown);
    // The middle of the letters' height in the middle, on a whole screen pixel, as a browser does it.
    const double up = std::round(metrics.ascent() * m_scale), down = std::round(metrics.descent() * m_scale);
    const double base = std::round(m_origin.y() + rect.center().y() * m_scale - (up + down) / 2) + up;
    const QPointF start(rect.left() + (align == Left ? 0 : align == Right ? free : free / 2), (base - m_origin.y()) / m_scale);
    const QRect place = painter.transform().mapRect(metrics.boundingRect(shown).translated(start)).toAlignedRect().adjusted(-1, -1, 1, 1);
    if (place.isEmpty()) return;
    QImage letters(place.size(), QImage::Format_ARGB32_Premultiplied);
    letters.fill(Qt::transparent);
    QPainter pen(&letters);
    pen.setRenderHints(QPainter::TextAntialiasing);
    pen.setTransform(painter.transform() * QTransform::fromTranslate(-place.x(), -place.y()));
    pen.setFont(painter.font());
    pen.setPen(Qt::white);
    pen.drawText(start, shown);
    pen.end();
    const QList<uchar> strength = strengthen(colour);
    for (int y = 0; y < letters.height(); ++y) {
        auto *pixel = reinterpret_cast<QRgb *>(letters.scanLine(y));
        for (int x = 0; x < letters.width(); ++x) pixel[x] = qPremultiply(qRgba(colour.red(), colour.green(), colour.blue(), strength[qAlpha(pixel[x])] * colour.alpha() / 255));
    }
    painter.save();
    painter.resetTransform();
    painter.drawImage(place.topLeft(), letters);
    painter.restore();
}

void Brush::icon(const QPointF &middle, double size, const QString &name, bool filled, const QColor &colour)
{
    static const QJsonObject icons = [] {
        QFile file(":/theme/icons.json");
        return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
    }();
    const QString shapes = icons[name].toArray().at(filled ? 1 : 0).toString();
    if (shapes.isEmpty()) { qCritical("there is no icon \"%s\"", qUtf8Printable(name)); return; }
    QSvgRenderer svg(QString("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 256 256\">%1</svg>").arg(shapes).replace("currentColor", colour.name()).toUtf8());
    const QRectF place = sharp(QRectF(middle.x() - size / 2, middle.y() - size / 2, size, size));
    painter.setOpacity(colour.alphaF());
    svg.render(&painter, place);
    painter.setOpacity(1);
}

// ── What all controls do ────────────────────────────────────────────────────

Control::Control(QQuickItem *parent) : QQuickItem(parent)
{
    setFlag(ItemHasContents);
    setAcceptHoverEvents(true);
    setAcceptedMouseButtons(Qt::LeftButton);
    setActiveFocusOnTab(true);
    connect(this, &Control::changed, this, [this] {
        if (!m_hint.isEmpty()) qobject_cast<QQuickAccessibleAttached *>(qmlAttachedPropertiesObject<QQuickAccessibleAttached>(this))->setDescription(m_hint);
        update();
    });
    connect(&Theme::get(), &Theme::changed, this, [this] { update(); });
    connect(this, &QQuickItem::activeFocusChanged, this, [this] { update(); });
    forgetScroll();
}

void Control::setLabel(const QString &label)
{
    if (label == m_label) return;
    m_label = label;
    qobject_cast<QQuickAccessibleAttached *>(qmlAttachedPropertiesObject<QQuickAccessibleAttached>(this))->setName(label);
    emit labelChanged();
    emit changed();
}

QPointF Control::origin() const { return mapToScene({0, 0}) * window()->effectiveDevicePixelRatio(); }

QSGNode *Control::updatePaintNode(QSGNode *old, UpdatePaintNodeData *)
{
    const double scale = window()->effectiveDevicePixelRatio();
    const QPointF at = m_drawnAt = origin();
    const QPointF corner(std::round(at.x() - ROOM * scale), std::round(at.y() - ROOM * scale));
    const QPointF end(std::round(at.x() + (width() + ROOM) * scale), std::round(at.y() + (height() + ROOM) * scale));
    const QSize size = QRectF(corner, end).size().toSize();
    if (width() <= 0 || height() <= 0 || size.width() > 16000 || size.height() > 16000) { delete old; return nullptr; }

    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        painter.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
        painter.translate(at - corner);
        painter.scale(scale, scale);
        Brush brush(painter, at, scale);
        paint(brush);
        if (!isEnabled()) {
            painter.resetTransform();
            painter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
            painter.fillRect(image.rect(), QColor::fromRgbF(0, 0, 0, float(DIMMED)));
        }
    }
    auto *node = static_cast<QSGImageNode *>(old);
    if (!node) {
        node = window()->createImageNode();
        node->setOwnsTexture(true);
        node->setFiltering(QSGTexture::Nearest);
    }
    node->setTexture(window()->createTextureFromImage(image, {QQuickWindow::TextureHasAlphaChannel, QQuickWindow::TextureCanUseAtlas}));
    node->setRect(QRectF((corner - at) / scale, QSizeF(size) / scale));
    return node;
}

void Control::itemChange(ItemChange change, const ItemChangeData &data)
{
    if (change == ItemSceneChange) {
        disconnect(m_frames);
        // Moved by a part of a pixel, by whatever it sits in: draw it again, or it is blurred.
        if (data.window) m_frames = connect(data.window, &QQuickWindow::afterAnimating, this, [this] {
            const QPointF moved = origin() - m_drawnAt;
            if (std::abs(moved.x() - std::round(moved.x())) + std::abs(moved.y() - std::round(moved.y())) > 0.01) update();
        });
    }
    if (change == ItemDevicePixelRatioHasChanged || change == ItemEnabledHasChanged) update();
    QQuickItem::itemChange(change, data);
}

void Control::geometryChange(const QRectF &now, const QRectF &before)
{
    QQuickItem::geometryChange(now, before);
    if (now.size() != before.size()) update();
}

void Control::focusInEvent(QFocusEvent *event)
{
    if (event->reason() != Qt::MouseFocusReason && event->reason() != Qt::ActiveWindowFocusReason) m_focusShown = true;
    update();
}

void Control::mousePressEvent(QMouseEvent *)
{
    m_focusShown = false;
    forceActiveFocus(Qt::MouseFocusReason);
    update();
}

void Control::keyPressEvent(QKeyEvent *event) { event->ignore(); }

// ── For all windows: scrolling, and leaving a text field ────────────────────

constexpr int SCROLL_MS = 350;
static QElapsedTimer s_clock;
static qint64 s_scrolledAt, s_scrolledBefore;

class Everywhere : public QObject {
    bool eventFilter(QObject *target, QEvent *event) override
    {
        auto *window = qobject_cast<QQuickWindow *>(target);
        if (!window) return false;
        if (event->type() == QEvent::Wheel && !(static_cast<QWheelEvent *>(event)->modifiers() & Qt::ControlModifier)) {
            s_scrolledBefore = s_scrolledAt;     // a scroll, until a control takes it
            s_scrolledAt = s_clock.elapsed();
        } else if (event->type() == QEvent::MouseButtonPress) {
            // A click anywhere else ends typing. Qt would leave the caret blinking, and Space typing.
            QQuickItem *item = window->activeFocusItem();
            if (item && item->flags().testFlag(QQuickItem::ItemAcceptsInputMethod) && !item->contains(item->mapFromScene(static_cast<QMouseEvent *>(event)->scenePosition())))
                (item->parentItem() && item->parentItem()->isFocusScope() ? item->parentItem() : item)->setFocus(false, Qt::MouseFocusReason);
        }
        return false;
    }
};

void forgetScroll()
{
    static const bool once = [] { s_clock.start(); qGuiApp->installEventFilter(new Everywhere); return true; }();
    Q_UNUSED(once)
    s_scrolledAt = s_scrolledBefore = -SCROLL_MS;
}

bool takeWheel()
{
    if (s_clock.elapsed() - s_scrolledBefore < SCROLL_MS) return false;
    s_scrolledAt = s_scrolledBefore;
    return true;
}
