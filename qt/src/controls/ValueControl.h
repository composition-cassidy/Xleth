#pragma once
#include "TextField.h"
#include "Value.h"
#include <QJSValue>
#include <QPointer>

// A control for one number. All of them are used the same way (QT_PARITY.md, "Value gesture law"):
// drag, Shift for fine, Ctrl+click to reset, double-click or Enter to type, wheel, arrow keys, Escape to take a drag back.
//
// `value` is the panel's. The control shows it, and says what the user wants with two signals: `change` while it moves, at most
// once per screen refresh, and `commit` once at the end.
class ValueControl : public Control {
    Q_OBJECT
    QML_ANONYMOUS
    Q_PROPERTY(double value READ value WRITE setValue NOTIFY valueChanged)
    Q_PROPERTY(double from MEMBER m_from NOTIFY changed)
    Q_PROPERTY(double to MEMBER m_to NOTIFY changed)
    Q_PROPERTY(double defaultValue MEMBER m_default NOTIFY changed)
    Q_PROPERTY(Curve curve MEMBER m_curve NOTIFY changed)
    Q_PROPERTY(double skew MEMBER m_skew NOTIFY changed)
    Q_PROPERTY(double grid MEMBER m_grid NOTIFY changed)               // only multiples of this
    Q_PROPERTY(double step MEMBER m_step NOTIFY changed)               // wheel and arrow keys. 0: a hundredth of the way
    Q_PROPERTY(double sweep MEMBER m_sweep NOTIFY changed)             // pixels from one end to the other. 0: as usual for the control
    Q_PROPERTY(QString unit MEMBER m_unit NOTIFY changed)
    Q_PROPERTY(int decimals MEMBER m_decimals NOTIFY changed)
    Q_PROPERTY(bool plus MEMBER m_plus NOTIFY changed)                 // +3.0 dB
    Q_PROPERTY(QStringList labels MEMBER m_labels NOTIFY changed)      // a list such as note lengths; the value is the place in it
    Q_PROPERTY(QJSValue format READ format WRITE setFormat NOTIFY changed)         // value => text, where the unit is not enough
    Q_PROPERTY(QJSValue parse READ parse WRITE setParse NOTIFY changed)           // text => value, or NaN
    Q_PROPERTY(bool bipolar MEMBER m_bipolar NOTIFY changed)
    Q_PROPERTY(double centre MEMBER m_centre NOTIFY changed)
    Q_PROPERTY(bool wheel MEMBER m_wheel NOTIFY changed)
    Q_PROPERTY(bool inherited MEMBER m_inherited NOTIFY changed)       // shows somebody else's value: Enter makes it its own
    Q_PROPERTY(double shown READ shown NOTIFY shownChanged)
    Q_PROPERTY(QString valueText READ valueText NOTIFY shownChanged)
    Q_PROPERTY(bool dragging READ dragging NOTIFY shownChanged)
public:
    enum Curve { Linear = Scale::Linear, Skew = Scale::Skew, Log = Scale::Log, Decibels = Scale::Decibels };
    Q_ENUM(Curve)
    explicit ValueControl(QQuickItem *parent);
    ~ValueControl() override;

    double value() const { return m_value; }
    void setValue(double value);
    double shown() const { return m_live.value_or(m_value); }
    QString valueText() const { return m_text; }
    bool dragging() const { return m_drag.has_value(); }
    QJSValue format() const { return m_format; }
    void setFormat(const QJSValue &format) { m_format = format; emit changed(); }
    QJSValue parse() const { return m_parse; }
    void setParse(const QJSValue &parse) { m_parse = parse; emit changed(); }
    QString hintMods() const override;
    Scale scale() const;
    void set(double value);                      // as if typed
    static bool cancelDrag();                    // the one that is running, if any

signals:
    void valueChanged();
    void shownChanged();
    void change(double value);
    void commit(double value);
    void cancel(double value);
    void reset();                                // instead of the default value, where a panel listens to it

protected:
    virtual bool horizontal() const = 0;
    virtual double pixelsForAll() const = 0;     // to drag from one end to the other
    virtual QRectF typingPlace() const = 0;
    virtual Brush::Align typingAlign() const { return Brush::Middle; }
    bool active() const override { return dragging(); }
    bool typing() const { return m_field; }
    bool untouched() const { return m_untouched && !typing(); }
    double norm() const { return scale().toNorm(shown()); }
    double centreNorm() const;

    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mouseUngrabEvent() override { stop(); }
    void focusOutEvent(QFocusEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void updatePolish() override;
    void itemChange(ItemChange change, const ItemChangeData &data) override;
    void componentComplete() override;

    double m_default = qQNaN();
    Curve m_curve = Linear;
    QString m_unit;
    bool m_bipolar = false;

private:
    double position(const QMouseEvent &event) const;
    QString textOf(double value) const;
    std::optional<double> read(const QString &text) const;
    void refresh();
    void step(double count, double times);
    void stop();                                 // the drag, and back to where it began
    void startTyping();
    void stopTyping(bool take, bool enter);
    void letGo();

    double m_value = 0, m_from = 0, m_to = 1, m_skew = 1, m_grid = 0, m_step = 0, m_sweep = 0, m_centre = qQNaN();
    int m_decimals = -1;
    bool m_plus = false, m_wheel = true, m_inherited = false, m_untouched = false, m_changeDue = false;
    QStringList m_labels;
    QJSValue m_format, m_parse;
    QString m_text, m_typedFrom;
    std::optional<double> m_live;
    std::optional<Drag> m_drag;
    QPointer<TextField> m_field;
};

class Knob : public ValueControl {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(double size MEMBER m_size NOTIFY changed)
    Q_PROPERTY(bool hideLabel MEMBER m_hideLabel NOTIFY changed)
    Q_PROPERTY(bool hideValue MEMBER m_hideValue NOTIFY changed)
    Q_PROPERTY(bool minimal MEMBER m_minimal NOTIFY changed)           // a disc with a pointer
public:
    explicit Knob(QQuickItem *parent = nullptr);

private:
    void paint(Brush &brush) const override;
    bool horizontal() const override { return false; }
    double pixelsForAll() const override { return 180; }
    QRectF typingPlace() const override;
    double dialTop() const;
    double m_size = 32;
    bool m_hideLabel = false, m_hideValue = false, m_minimal = false;
};

class NumberBox : public ValueControl {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(Control::Size size MEMBER m_size NOTIFY changed)
    Q_PROPERTY(QString caption MEMBER m_caption NOTIFY changed)        // in the box in place of `label`, when that is too long
    Q_PROPERTY(bool hideLabel MEMBER m_hideLabel NOTIFY changed)
    Q_PROPERTY(bool fill MEMBER m_fill NOTIFY changed)
public:
    explicit NumberBox(QQuickItem *parent = nullptr);

private:
    void paint(Brush &brush) const override;
    bool horizontal() const override { return true; }
    double pixelsForAll() const override { return 200; }
    QRectF typingPlace() const override;
    Brush::Align typingAlign() const override { return Brush::Right; }
    double captionWidth(double room) const;
    Size m_size = Small;
    QString m_caption;
    bool m_hideLabel = false, m_fill = true;
};

class Slider : public ValueControl {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(double weight MEMBER m_weight NOTIFY changed)           // 2: twice the way for the same change
public:
    explicit Slider(QQuickItem *parent = nullptr);

private:
    void paint(Brush &brush) const override;
    bool horizontal() const override { return true; }
    double pixelsForAll() const override { return std::max(width() > 13 ? width() - 12 : 60, 1.0) * std::max(m_weight, 0.1); }
    QRectF typingPlace() const override { return {1, (height() - 18) / 2, width() - 2, 18}; }
    double m_weight = 1;
};

class Fader : public ValueControl {
    Q_OBJECT
    QML_ELEMENT
public:
    explicit Fader(QQuickItem *parent = nullptr);

private:
    void paint(Brush &brush) const override;
    bool horizontal() const override { return false; }
    double pixelsForAll() const override { return height() > 13 ? height() - 12 : 160; }
    QRectF typingPlace() const override { return {(width() - 56) / 2, (height() - 18) / 2, 56, 18}; }
};
