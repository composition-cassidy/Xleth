#include "Engine.h"
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QUuid>
#include <QtEndian>

constexpr int PROTOCOL = 1;
constexpr quint32 MAX_MESSAGE = 1u << 30;
constexpr int HANG_S = 30;  // a plugin that loaded for longer than this was hanging

Engine::Engine(QString exe, QString log, QString crashNote, QObject *parent)
    : QObject(parent), m_exe(std::move(exe)), m_log(std::move(log)), m_crashNote(std::move(crashNote))
{
    m_process.setProcessChannelMode(QProcess::MergedChannels);
    m_process.setProgram(m_exe);
    m_process.setWorkingDirectory(QFileInfo(m_exe).path());
    connect(&m_process, &QProcess::finished, this, [this](int code) { over(QString("XLETH's engine stopped (code %1).").arg(uint(code))); });
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) over("XLETH's engine could not be started: " + m_process.errorString());
    });
    connect(&m_pipe, &QLocalSocket::connected, this, [this] { m_retry.stop(); m_pipe.write(std::exchange(m_out, {})); });
    connect(&m_pipe, &QLocalSocket::readyRead, this, &Engine::received);
    connect(&m_process, &QProcess::started, this, [this] { m_pid = m_process.processId(); });
    // Normally the engine is ending, and finished() is about to say why. One that is not must not stay: nobody can talk to it.
    connect(&m_pipe, &QLocalSocket::disconnected, this, [this] {
        QTimer::singleShot(1000, this, [this, pid = m_pid] { if (!m_stopping && m_process.processId() == pid) m_process.kill(); });
    });
    m_retry.setInterval(10);  // the engine makes the pipe, so it may not be there yet
    connect(&m_retry, &QTimer::timeout, this, &Engine::connectPipe);
    m_patience.setSingleShot(true);
    connect(&m_patience, &QTimer::timeout, this, [this] { setSilent(true); });
}

void Engine::start()
{
    m_pipeName = "\\\\.\\pipe\\xleth-engine-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    quint32 random[8];
    QRandomGenerator::system()->fillRange(random);
    const QString token = QByteArray(reinterpret_cast<const char *>(random), sizeof random).toHex();
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("XLETH_ENGINE_PIPE", m_pipeName);
    env.insert("XLETH_ENGINE_TOKEN", token);
    m_process.setProcessEnvironment(env);
    QFile::remove(m_log + ".previous");  // the log of an engine that stopped is the one to look at
    QFile::rename(m_log, m_log + ".previous");
    m_process.setStandardOutputFile(m_log);
    m_in.clear();
    m_out.clear();
    m_killed = false;
    m_running = true;
    m_started.start();
    send({{"token", token}, {"v", PROTOCOL}});
    m_process.start();
    if (m_running) m_retry.start();
}

void Engine::connectPipe()
{
    if (m_pipe.state() != QLocalSocket::UnconnectedState) return;
    if (m_started.elapsed() > longAnswerMs) m_process.kill();
    else m_pipe.connectToServer(m_pipeName);
}

void Engine::send(const QJsonObject &message)
{
    const QByteArray json = QJsonDocument(message).toJson(QJsonDocument::Compact);
    const quint32 sizes[2] = {qToLittleEndian(quint32(json.size())), 0};
    const QByteArray frame = QByteArray(reinterpret_cast<const char *>(sizes), sizeof sizes) + json;
    if (m_pipe.state() == QLocalSocket::ConnectedState) m_pipe.write(frame);
    else m_out += frame;
}

void Engine::call(const QString &method, const QJsonArray &args, Reply reply)
{
    if (!m_running) { if (reply) reply({}, "XLETH's engine is not running."); return; }
    const int id = m_nextId++;
    m_waiting.insert(id, {method, std::move(reply)});
    send({{"id", id}, {"m", method}, {"a", args}});
    if (m_waiting.size() == 1) watch();
}

// Times the oldest call. The ones behind it have to wait for it anyway.
void Engine::watch()
{
    if (m_waiting.isEmpty()) { m_patience.stop(); return; }
    const QString &method = m_waiting.first().method;
    m_patience.start(method == "initialize" || method == "project_load" ? longAnswerMs : answerMs);
}

void Engine::waitMore()
{
    setSilent(false);
    watch();
}

void Engine::setSilent(bool silent)
{
    if (m_silent == silent) return;
    m_silent = silent;
    emit answeringChanged();
}

void Engine::received()
{
    m_in += m_pipe.readAll();
    qsizetype at = 0;
    while (m_in.size() - at >= 8) {
        const auto jsonBytes = qFromLittleEndian<quint32>(m_in.constData() + at), binaryBytes = qFromLittleEndian<quint32>(m_in.constData() + at + 4);
        if (jsonBytes > MAX_MESSAGE || binaryBytes > MAX_MESSAGE) { m_process.kill(); return; }
        const qsizetype whole = 8 + qsizetype(jsonBytes) + binaryBytes;
        if (m_in.size() - at < whole) break;
        // shortcut: binary parts are dropped, no call made here returns one. Read them when waveforms or meters are needed.
        const QJsonObject message = QJsonDocument::fromJson(m_in.sliced(at + 8, jsonBytes)).object();
        at += whole;
        if (message.contains("n")) {
            emit event(message["ev"].toString(), message["d"].toObject());
            send({{"ack", message["n"]}});
        } else if (message["ev"] == "ready") {
            if (message["v"].toInt() != PROTOCOL) m_process.kill();
        } else if (const auto waiting = m_waiting.take(message["id"].toInt()); !waiting.method.isEmpty()) {
            setSilent(false);
            watch();
            const QString error = message["e"].toString();
            if (!error.isEmpty()) qWarning("%s: %s", qPrintable(waiting.method), qPrintable(error));
            if (waiting.reply) waiting.reply(message["r"], error);
        }
    }
    m_in.remove(0, at);
}

void Engine::kill()
{
    m_killed = true;
    m_process.kill();
}

void Engine::over(const QString &why)
{
    if (!m_running) return;
    m_running = false;
    m_retry.stop();
    m_patience.stop();
    m_pipe.abort();
    QString text = why;
    const int code = m_process.exitCode();
    if (const auto plugin = loadingPlugin(m_crashNote, m_pid, m_killed || m_stopping || code == 1))
        text = QString("XLETH's engine stopped while loading %1.").arg(plugin->name)
             + (plugin->blamed ? QString(" %1 will be left out from now on, and the project opens with a gap where it was.").arg(plugin->name) : QString());
    setSilent(false);
    for (const Waiting &waiting : std::exchange(m_waiting, {}))
        if (waiting.reply) waiting.reply({}, text);
    if (!m_stopping) emit ended(text);
}

void Engine::stop()
{
    m_stopping = true;
    if (!m_running) return;
    call("shutdown");
    const int last = m_nextId - 1;
    QElapsedTimer t;
    t.start();
    while (m_waiting.contains(last) && t.elapsed() < 8000 && m_pipe.state() == QLocalSocket::ConnectedState) m_pipe.waitForReadyRead(200);
    m_pipe.disconnectFromServer();
    if (!m_process.waitForFinished(8000)) { m_process.kill(); m_process.waitForFinished(5000); }
}

std::optional<LoadingPlugin> loadingPlugin(const QString &crashNote, qint64 pid, bool stoppedFromOutside)
{
    QFile file(crashNote);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const QJsonObject note = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    if (!note["name"].isString() || (note["pid"].toInteger() && note["pid"].toInteger() != pid)) return {};
    const QDateTime since = QDateTime::fromString(note["ts"].toString(), Qt::ISODateWithMs);
    const qint64 seconds = since.isValid() ? since.secsTo(QDateTime::currentDateTimeUtc()) : -1;
    const bool blamed = !(stoppedFromOutside && seconds >= 0 && seconds < HANG_S);
    if (!blamed) file.remove();
    const QString vendor = note["vendor"].toString();
    return LoadingPlugin{note["name"].toString() + (vendor.isEmpty() ? QString() : " by " + vendor), blamed};
}
