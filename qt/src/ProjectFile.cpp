#include "ProjectFile.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QRegularExpression>

static void findHosts(const QJsonValue &value, QStringList &hosts)
{
    if (value.isString()) {
        // \\host\x, //host/x, \\?\UNC\host\x, \??\UNC\host\x. \\?\C:\x is a local drive.
        static const QRegularExpression path(R"(^(?:file:)?[\\/](?:[\\/]+|\?\?[\\/]+)(?:[?.]+[\\/]+)?(?:UNC[\\/]+)?([^\\/]+)[\\/]+[^\\/])", QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression drive("^[a-z]:$", QRegularExpression::CaseInsensitiveOption);
        const QString text = value.toString();
        if (const auto match = path.match(text); match.hasMatch() && !drive.match(match.captured(1)).hasMatch()) {
            const QString host = match.captured(1).toLower();
            if (!hosts.contains(host)) hosts += host;
        }
    } else if (value.isArray()) {
        for (const QJsonValue &item : value.toArray()) findHosts(item, hosts);
    } else if (value.isObject()) {
        const QJsonObject object = value.toObject();
        for (auto item = object.begin(); item != object.end(); ++item)
            if (!(item.key() == "state" && item.value().isString())) findHosts(item.value(), hosts);  // a plugin's own data, which can start with "//"
    }
}

QStringList networkHosts(const QJsonValue &project)
{
    QStringList hosts;
    findHosts(project, hosts);
    return hosts;
}

ProjectFile lookAtProject(const QString &folder)
{
    QFile file(folder + "/project.json");
    if (!file.exists()) return {"There is no XLETH project in this folder. Choose the folder that has project.json in it.", {}};
    if (!file.open(QIODevice::ReadOnly)) return {"Its project.json cannot be opened: " + file.errorString(), {}};
    QByteArray text = file.readAll();
    if (text.startsWith("\xEF\xBB\xBF")) text.remove(0, 3);
    // What cannot be checked here is not opened: the engine is less strict and would take a file with junk at its end.
    const QJsonDocument project = QJsonDocument::fromJson(text);
    if (!project.isObject()) {
        QString problem = "Its project.json is damaged and cannot be read.";
        if (const QFileInfo backup(folder + "/project.json.bak"); backup.exists())
            problem += QString(" There is a backup from %1 beside it, project.json.bak. XLETH itself can open that one.").arg(QLocale().toString(backup.lastModified(), QLocale::ShortFormat));
        return {problem, {}};
    }
    QStringList hosts = networkHosts(project.object());
    for (const QString &own : networkHosts(QJsonArray{QDir::toNativeSeparators(folder) + "\\x"})) hosts.removeAll(own);  // opening it contacted that one already
    return {{}, hosts};
}
