#pragma once
#include "Control.h"
class QQuickTextInput;

// One line of text. The value controls open a small one over themselves to type in.
class TextField : public Control {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString text READ text WRITE setText NOTIFY textChanged)
    Q_PROPERTY(QString placeholder MEMBER m_placeholder NOTIFY changed)
    Q_PROPERTY(bool invalid MEMBER m_invalid NOTIFY changed)
    Q_PROPERTY(bool mono MEMBER m_mono NOTIFY changed)                 // for paths, notes and the like
    Q_PROPERTY(Control::Size size MEMBER m_size NOTIFY changed)
public:
    explicit TextField(QQuickItem *parent = nullptr);
    void makeSmall(Brush::Align align);                                // as the value controls use it
    QString text() const;
    void setText(const QString &text);
    void setInvalid(bool invalid) { m_invalid = invalid; emit changed(); }
    bool invalid() const { return m_invalid; }
    void selectAll();
    bool typing() const;

signals:
    void textChanged();
    void edited();                               // by the user
    void accepted();                             // Enter

private:
    void paint(Brush &brush) const override;
    bool active() const override { return false; }
    bool focusShown() const override;
    void keyPressEvent(QKeyEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void geometryChange(const QRectF &now, const QRectF &before) override;
    void arrange();
    QQuickTextInput *m_input;
    QString m_placeholder;
    bool m_invalid = false, m_mono = false, m_small = false;
    Size m_size = Medium;
};
