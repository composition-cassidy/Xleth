#pragma once
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMap>
#include <QProcess>
#include <QTimer>
#include <functional>
#include <optional>

// Starts xleth-engine.exe and talks to it over its pipe (ENGINE_API.md). Only Project uses this.
class Engine : public QObject {
    Q_OBJECT
public:
    using Reply = std::function<void(const QJsonValue &result, const QString &error)>;

    // `crashNote` is the file in which the engine names the plugin it is loading.
    Engine(QString exe, QString log, QString crashNote, QObject *parent = nullptr);

    // Calls may follow at once: they wait until the engine is there. Also starts the next engine after ended().
    void start();
    void stop();       // the end of the app: waits until the engine is gone
    void kill();       // for an engine that hangs. ended() follows
    void waitMore();   // after silent(): give it as long again
    // Replies come in the order of the calls. Every call gets one, also when the engine ends first.
    void call(const QString &method, const QJsonArray &args = {}, Reply reply = {});
    bool answering() const { return !m_silent; }
    bool idle() const { return m_waiting.isEmpty(); }
    qint64 pid() const { return m_pid; }

    int answerMs = 30'000, longAnswerMs = 90'000;  // shorter in tests

signals:
    void event(const QString &name, const QJsonObject &data);
    void answeringChanged();            // no answer for 30 s (90 for opening a project), or there is one after all
    void ended(const QString &why);     // not after stop()

private:
    void connectPipe();
    void send(const QJsonObject &message);
    void received();
    void watch();
    void setSilent(bool silent);
    void over(const QString &why);

    struct Waiting { QString method; Reply reply; };
    const QString m_exe, m_log, m_crashNote;
    QProcess m_process;
    QLocalSocket m_pipe;
    QString m_pipeName;
    QByteArray m_in, m_out;             // m_out: what was sent before the pipe was there
    QMap<int, Waiting> m_waiting;       // by id, so the first is the oldest
    QTimer m_retry, m_patience;
    QElapsedTimer m_started;
    int m_nextId = 1;
    qint64 m_pid = 0;
    bool m_running = false, m_silent = false, m_killed = false, m_stopping = false;
};

// Which plugin was loading when engine `pid` ended, and was it at fault? The engine leaves out a plugin it finds in
// the note at its next start, so the note is removed when the engine was stopped from outside. As today: engineRecovery.js
struct LoadingPlugin { QString name; bool blamed; };
std::optional<LoadingPlugin> loadingPlugin(const QString &crashNote, qint64 pid, bool stoppedFromOutside);
