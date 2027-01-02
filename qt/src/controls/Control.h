#pragma once
#include <QPainter>
#include <QQuickItem>

constexpr double DIMMED = 0.45;                  // what cannot be used

// Draws one control on whole screen pixels at any scaling, where a line of "1" is one sharp pixel at 100% and at 150%.
// Positions are in the control's own coordinates.
class Brush {
public:
    enum Align { Left, Middle, Right };
    Brush(QPainter &painter, QPointF origin, double scale) : painter(painter), m_origin(origin), m_scale(scale) {}

    void box(const QRectF &rect, const QColor &fill, const QColor &border = Qt::transparent, double radius = 2);
    void fill(const QRectF &rect, const QColor &colour);
    void outline(const QRectF &rect, const QColor &colour, double away);
    void text(const QRectF &rect, Align align, const QString &text, double size, int weight, const QColor &colour, bool mono = false);
    void icon(const QPointF &middle, double size, const QString &name, bool filled, const QColor &colour);
    QRectF sharp(const QRectF &rect) const;      // to the nearest screen pixels
    double line(double width) const;             // whole screen pixels, at least one

    static QFont font(double size, int weight, bool mono = false);
    static double width(const QString &text, double size, int weight, bool mono = false);
    QPainter &painter;

private:
    QPointF m_origin;                            // on the screen, in screen pixels
    double m_scale;
};

// Everything the app draws itself that has the theme's colours. One picture per control, drawn again only when it changes.
class Control : public QQuickItem {
    Q_OBJECT
    QML_ANONYMOUS
    Q_PROPERTY(QString label READ label WRITE setLabel NOTIFY labelChanged)          // what it is called, also by a screen reader
    Q_PROPERTY(QString hint MEMBER m_hint NOTIFY changed)                            // for the hint bar
    Q_PROPERTY(QString hintMods READ hintMods WRITE setHintMods NOTIFY changed)
    Q_PROPERTY(Look look MEMBER m_look NOTIFY changed)                               // the gallery holds a state still with it
public:
    enum Look { Live, Resting, Hovered, Active, Focused };
    Q_ENUM(Look)
    enum Size { Small, Medium, Large };
    Q_ENUM(Size)
    static double heightOf(Size size) { return size == Small ? 24 : size == Large ? 32 : 28; }
    explicit Control(QQuickItem *parent = nullptr);

    QString label() const { return m_label; }
    void setLabel(const QString &label);
    virtual QString hintMods() const { return m_hintMods; }
    void setHintMods(const QString &text) { m_hintMods = text; emit changed(); }

signals:
    void labelChanged();
    void changed();

protected:
    virtual void paint(Brush &brush) const = 0;
    virtual bool active() const = 0;             // being pressed or dragged
    Look look() const { return m_look; }
    bool hovered() const { return m_look == Live ? m_hovered && isEnabled() : m_look == Hovered; }
    bool looksActive() const { return m_look == Live ? active() : m_look == Active; }
    virtual bool focusShown() const { return m_look == Live ? m_focusShown && hasActiveFocus() : m_look == Focused; }
    void showFocus() { m_focusShown = true; update(); }   // the keyboard is in use. After a click the ring stays away

    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
    void itemChange(ItemChange change, const ItemChangeData &data) override;
    void geometryChange(const QRectF &now, const QRectF &before) override;
    void hoverEnterEvent(QHoverEvent *) override { m_hovered = true; update(); }
    void hoverLeaveEvent(QHoverEvent *) override { m_hovered = false; update(); }
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *) override { update(); }
    void mousePressEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

    QString m_label, m_hint, m_hintMods;

private:
    QPointF origin() const;                      // on the screen, in screen pixels
    Look m_look = Live;
    bool m_hovered = false, m_focusShown = false;
    QPointF m_drawnAt;
    QMetaObject::Connection m_frames;
};

// A wheel that is scrolling a panel does not change the values it passes over. True: this turn of the wheel is the control's.
bool takeWheel();
void forgetScroll();
