#include "Keys.h"
#include "App.h"
#include "ValueControl.h"
#include <QGuiApplication>
#include <QInputMethodQueryEvent>
#include <QKeyEvent>
#include <QTimer>

static bool typing()
{
    QObject *focus = QGuiApplication::focusObject();
    QInputMethodQueryEvent takesText(Qt::ImEnabled);
    return focus && QCoreApplication::sendEvent(focus, &takesText) && takesText.value(Qt::ImEnabled).toBool();
}

// Windows gives the letter printed on the key, and on Cyrillic, Greek and similar layouts the one at that position.
static int letter(const QKeyEvent &key)
{
    const quint32 printed = key.nativeVirtualKey();
    return printed >= 'A' && printed <= 'Z' ? int(printed) : key.key();
}

Keys::Keys(App &app) : QObject(&app), m_app(app)
{
    qGuiApp->installEventFilter(this);
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive) return;
        ValueControl::cancelDrag();
        m_app.project()->setDragging(false);
    });
}

bool Keys::eventFilter(QObject *target, QEvent *event)
{
    if (!target->isWindowType()) return false;
    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
    case QEvent::TabletPress:
    case QEvent::TouchBegin:
        m_app.project()->setDragging(true);
        return false;
    case QEvent::MouseButtonRelease:
        if (static_cast<QMouseEvent *>(event)->buttons() != Qt::NoButton) return false;
        [[fallthrough]];
    case QEvent::TabletRelease:
    case QEvent::TouchEnd:
    case QEvent::TouchCancel:
        // After the panel has had the event too, and has sent its last value.
        QTimer::singleShot(0, this, [this] { if (QGuiApplication::mouseButtons() == Qt::NoButton) m_app.project()->setDragging(false); });
        return false;
    case QEvent::KeyPress:
        return pressed(*static_cast<QKeyEvent *>(event));
    case QEvent::KeyRelease:
        return static_cast<QKeyEvent *>(event)->key() == Qt::Key_Space && !typing();  // or a focused button would see half a press
    default:
        return false;
    }
}

// True: this key has been dealt with and nobody else gets it.
// shortcut: the app's own keys only. The panel under the mouse and rebound keys come with the first panel.
bool Keys::pressed(const QKeyEvent &key)
{
    if (typing()) return false;
    Project &project = *m_app.project();
    const bool repeated = key.isAutoRepeat();
    if (key.key() == Qt::Key_Space) {
        if (!repeated) project.spaceKey();
        return true;
    }
    if (m_app.asking()) {
        if (key.key() != Qt::Key_Escape) return false;  // the dialog's own: Tab, arrows, Enter
        m_app.escape();
        return true;
    }
    if (key.key() == Qt::Key_Home) { project.stopPlaying(); return true; }
    const auto modifiers = key.modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
    const int which = letter(key);
    const bool undo = modifiers == Qt::ControlModifier && which == Qt::Key_Z;
    const bool redo = (modifiers == Qt::ControlModifier && which == Qt::Key_Y) || (modifiers == (Qt::ControlModifier | Qt::ShiftModifier) && which == Qt::Key_Z);
    if (undo || redo) ValueControl::cancelDrag();
    if (undo) project.undo();
    else if (redo) project.redo();
    else if (modifiers == Qt::ControlModifier && which == Qt::Key_S) { if (!repeated) m_app.save(); }
    else return false;
    return true;
}
