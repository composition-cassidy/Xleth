#pragma once
#include "ValueControl.h"
#include <QJsonArray>

// One control out of specimens.json, in one state. It keeps what the user does to it, as a panel would.
class Specimen : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int row MEMBER m_row NOTIFY changed)
    Q_PROPERTY(int mode MEMBER m_mode NOTIFY changed)                // Control::Look, and 5 is disabled
public:
    explicit Specimen(QQuickItem *parent = nullptr) : QQuickItem(parent) {}
    static Control *make(const QJsonArray &specimen, QQuickItem *parent);
    static const QJsonArray &all();

signals:
    void changed();

private:
    void componentComplete() override;
    int m_row = 0, m_mode = 1;
};

class Gallery : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("made by main")
    Q_PROPERTY(QStringList themes MEMBER m_themes CONSTANT)
    Q_PROPERTY(QString theme READ theme WRITE setTheme NOTIFY themeChanged)
    Q_PROPERTY(QString note MEMBER m_note NOTIFY themeChanged)
    Q_PROPERTY(int page MEMBER m_page NOTIFY pageChanged)              // 0: every control, 1: 200 knobs
    Q_PROPERTY(QVariantList rows READ rows CONSTANT)                   // control, caption, height
public:
    Gallery();
    QString theme() const;
    void setTheme(const QString &slug);
    static QVariantList rows();

signals:
    void themeChanged();
    void pageChanged();

private:
    QStringList m_folders, m_themes;
    QString m_note;
    int m_page = 0;
};
