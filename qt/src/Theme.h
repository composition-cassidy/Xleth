#pragma once
#include "ThemeFile.h"
#include <QQmlPropertyMap>
#include <QStringList>
#include <QtQml/qqmlregistration.h>

class QJSEngine;
class QQmlEngine;
class Settings;

// The colours in use. In QML by their name in camel case, Theme.uiInk2 for "--theme-ui-ink-2", and sizes in pixels as
// numbers. In C++ Theme::get().colour("ui-ink-2"). Everything follows when another theme is chosen.
class Theme : public QQmlPropertyMap {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    static Theme &get();
    static Theme *create(QQmlEngine *, QJSEngine *);

    // A theme by its file name without ".json": a shipped one, else from the first folder that has it. A broken or missing one
    // gives the default, and says why.
    QString use(const QString &slug, const QStringList &folders);
    QString useFromSettings(const Settings &settings, const QStringList &folders);
    static QStringList themes(const QStringList &folders);

    QString slug() const { return m_slug; }
    QColor colour(const QString &name) const;            // an unknown name is a mistake in the program, and is reported
    QList<Shadow> shadow(const QString &name) const;

signals:
    void changed();                                      // once, after everything has its new value

private:
    Theme();
    QString m_slug;
    ThemeFile m_theme;
    QHash<QString, QColor> m_colours;
};
