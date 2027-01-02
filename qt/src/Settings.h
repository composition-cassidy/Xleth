#pragma once
#include <QJsonObject>
#include <QString>

// This computer's settings: the Qt app's own, else the Electron app's, else what the caller says. Writes only its own file.
class Settings {
public:
    Settings(const QString &ownFile, const QString &electronFile);
    QJsonValue value(const QString &key, const QJsonValue &otherwise = {}) const;
    bool set(const QString &key, const QJsonValue &value);

private:
    const QString m_file;
    QJsonObject m_own, m_electron;
};
