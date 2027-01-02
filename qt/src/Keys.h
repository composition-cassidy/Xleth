#pragma once
#include <QObject>
class App;
class QKeyEvent;

// Hears every key and mouse button of the whole app before any window does (QT_APP.md, sections 3 and 4).
class Keys : public QObject {
public:
    explicit Keys(App &app);

private:
    bool eventFilter(QObject *target, QEvent *event) override;
    bool pressed(const QKeyEvent &key);
    App &m_app;
};
