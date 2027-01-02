#pragma once
#include "Control.h"

// A button with a word, an icon or both. Without a word it is square, and `label` says what it does.
class Button : public Control {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString text MEMBER m_text NOTIFY changed)
    Q_PROPERTY(QString icon MEMBER m_icon NOTIFY changed)
    Q_PROPERTY(bool iconAtEnd MEMBER m_iconAtEnd NOTIFY changed)
    Q_PROPERTY(Kind kind MEMBER m_kind NOTIFY changed)
    Q_PROPERTY(Control::Size size MEMBER m_size NOTIFY changed)
    Q_PROPERTY(bool on MEMBER m_on NOTIFY changed)
    Q_PROPERTY(bool canBeOn MEMBER m_canBeOn NOTIFY changed)           // stays on: a screen reader says "pressed" or "not pressed"
    Q_PROPERTY(bool quiet MEMBER m_quiet NOTIFY changed)               // for what is on nearly always
    Q_PROPERTY(QString keyHint MEMBER m_keyHint NOTIFY changed)        // the letter that does the same, shown in place of the icon
public:
    enum Kind { Normal, Ghost, Primary, Danger };
    Q_ENUM(Kind)
    explicit Button(QQuickItem *parent = nullptr);
    Q_INVOKABLE void click();

signals:
    void clicked();
    void toggled(bool on);                       // what it should become. The panel changes `on`

protected:
    void paint(Brush &brush) const override;
    bool active() const override { return m_down; }
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseUngrabEvent() override;
    void keyPressEvent(QKeyEvent *event) override;

    Kind m_kind = Normal;
    bool m_on = false, m_canBeOn = false;
    Size m_size = Medium;
    QString m_text;

private:
    QString m_icon, m_keyHint;
    bool m_iconAtEnd = false, m_quiet = false, m_down = false;
};

class IconButton : public Button {
    Q_OBJECT
    QML_ELEMENT
public:
    explicit IconButton(QQuickItem *parent = nullptr) : Button(parent) { m_kind = Ghost; }
};

class Toggle : public Button {
    Q_OBJECT
    QML_ELEMENT
public:
    explicit Toggle(QQuickItem *parent = nullptr) : Button(parent) { m_canBeOn = true; }
};

class CheckBox : public Button {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(bool mixed MEMBER m_mixed NOTIFY changed)               // some of the list, not all
public:
    explicit CheckBox(QQuickItem *parent = nullptr);

private:
    void paint(Brush &brush) const override;
    bool m_mixed = false;
};
