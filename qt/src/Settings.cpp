#include "Settings.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>

static QJsonObject read(const QString &name, bool *damaged = nullptr)
{
    QFile file(name);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (damaged) *damaged = !document.isObject();
    return document.object();
}

Settings::Settings(const QString &ownFile, const QString &electronFile) : m_file(ownFile), m_electron(read(electronFile))
{
    bool damaged = false;
    m_own = read(ownFile, &damaged);
    if (!damaged) return;
    QFile::remove(ownFile + ".damaged");
    QFile::rename(ownFile, ownFile + ".damaged");
    qWarning("The settings could not be read. They are kept as %s.damaged", qPrintable(ownFile));
}

QJsonValue Settings::value(const QString &key, const QJsonValue &otherwise) const
{
    for (const QJsonObject *from : {&m_own, &m_electron})
        if (const QJsonValue value = (*from)[key]; !value.isUndefined() && !value.isNull()) return value;
    return otherwise;
}

bool Settings::set(const QString &key, const QJsonValue &value)
{
    m_own[key] = value;
    QDir().mkpath(QFileInfo(m_file).path());
    QSaveFile file(m_file);
    return file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(m_own).toJson()) >= 0 && file.commit();
}
