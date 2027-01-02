#pragma once
#include <QColor>
#include <QtQml/qqmlregistration.h>
#include <QObject>

// shortcut: the few colours the bare app needs, of the default theme only. The full loader (QT_APP.md, section 5) comes
// with the first panel.
class Theme : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QColor ground MEMBER ground CONSTANT)
    Q_PROPERTY(QColor surface MEMBER surface CONSTANT)
    Q_PROPERTY(QColor control MEMBER control CONSTANT)
    Q_PROPERTY(QColor divider MEMBER divider CONSTANT)
    Q_PROPERTY(QColor text MEMBER text CONSTANT)
    Q_PROPERTY(QColor mutedText MEMBER mutedText CONSTANT)
    Q_PROPERTY(QColor accent MEMBER accent CONSTANT)
    Q_PROPERTY(QColor danger MEMBER danger CONSTANT)
public:
    explicit Theme(QObject *parent = nullptr);
    QColor ground, surface, control, divider, text, mutedText, accent, danger;
};
