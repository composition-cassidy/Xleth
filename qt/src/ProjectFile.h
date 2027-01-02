#pragma once
#include <QJsonValue>
#include <QStringList>

// What has to be known about a project before the engine may open it.
struct ProjectFile {
    QString problem;    // why it cannot be opened, or empty
    QStringList hosts;  // other computers its files are on
};
ProjectFile lookAtProject(const QString &folder);

// The computers named by any path in `project`. Just checking whether \\host\share\x.mp4 exists makes Windows sign in to
// `host` with the user's account. Same rules as ui/electron-main/security.js.
QStringList networkHosts(const QJsonValue &project);
