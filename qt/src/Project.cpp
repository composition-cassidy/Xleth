#include "Project.h"
#include "Engine.h"
#include "Frames.h"
#include "Settings.h"
#include <QDir>
#include <QRegularExpression>
#include <chrono>
#include <cmath>

constexpr double TICKS = 960;      // per beat
constexpr double DRIFT_MS = 30;    // the playhead is only put right when it is further off: ui/src/services/PlayheadClock.js
constexpr qint64 TIME_NS = 100'000'000;  // the time as text changes 10 times a second, or nobody can read it

static qint64 steadyNs() { return std::chrono::steady_clock::now().time_since_epoch().count(); }

Project::Project(const QString &engineExe, const QString &dataFolder, const Settings &settings, QObject *parent)
    : QObject(parent), m_settings(settings),
      m_engine(new Engine(engineExe, dataFolder + "/engine.log", qEnvironmentVariable("APPDATA") + "/Xleth/plugin-load-inflight.json", this))
{
    connect(m_engine, &Engine::event, this, &Project::received);
    connect(m_engine, &Engine::ended, this, &Project::died);
    connect(m_engine, &Engine::answeringChanged, this, &Project::answeringChanged);
    showTime();
}

Project::~Project() = default;
QString Project::name() const { return QDir(m_folder).dirName(); }
bool Project::answering() const { return m_engine->answering(); }
void Project::waitMore() { m_engine->waitMore(); }
void Project::killEngine() { m_engine->kill(); }
void Project::stop() { m_engine->stop(); }

void Project::setState(State state, const QString &status)
{
    m_state = state;
    m_status = status;
    emit stateChanged();
}

// ── Engine and project ──────────────────────────────────────────────────────

void Project::start() { launch(0); }

void Project::restart()
{
    if (m_state == Stopped) launch(beat());
}

// The engine answers in order, so everything is sent at once and each answer is dealt with when it comes.
void Project::launch(double beat)
{
    setState(Starting, "Starting XLETH's engine");
    m_engine->start();
    m_engine->call("initialize", {}, [this](const QJsonValue &, const QString &error) {
        if (!error.isEmpty()) m_engine->kill();
    });
    QJsonObject settings;
    for (const char *key : {"audioOutputDevice", "audioBufferSize", "audioSampleRate", "globalFormantPreserve", "proxyCodec", "previewProxyHeight",
                            "previewResolutionScale", "previewResolutionAutoMode", "previewEffectsBypass", "previewPosterMode", "autosaveInterval"})
        if (const QJsonValue value = m_settings.value(key); !value.isUndefined() && value != "") settings[key] = value;
    m_engine->call("engine_configure", {settings}, [this](const QJsonValue &result, const QString &) {
        const QJsonObject errors = result["errors"].toObject();
        for (auto e = errors.begin(); e != errors.end(); ++e) emit note(QString("A setting could not be used (%1): %2").arg(e.key(), e.value().toString()), true);
    });
    m_engine->call("events_subscribe", {QJsonValue(QJsonArray{"transport", "project:dirty", "preview:memory", "engine:error", "plugin:loading"})});  // without QJsonValue two lists become one
    m_engine->call("preview_openMemory", {}, [this](const QJsonValue &memory, const QString &error) { if (error.isEmpty()) openFrames(memory.toObject()); });
    m_engine->call("preview_setEnabled", {m_pictureVisible});
    if (m_folder.isEmpty()) m_engine->call("project_isDirty", {}, [this](const QJsonValue &, const QString &error) { if (error.isEmpty() && m_state == Starting) setState(Empty, "No project is open"); });
    else load(m_folder, beat);
}

void Project::openFolder(const QString &folder)
{
    if (m_state == Stopped) { m_folder = folder; setPlace(0, steadyNs()); launch(0); }  // the next engine can have another project
    else load(folder, 0);
}

void Project::load(const QString &folder, double beat)
{
    const QString before = m_folder;
    m_folder = folder;
    setState(Opening, "Opening " + name());
    m_engine->call("project_load", {folder}, [this, before, beat](const QJsonValue &result, const QString &error) {
        if (m_state != Opening) return;  // the engine stopped meanwhile
        if (!result.toBool()) {          // the engine still has the one before, if any
            const QString failed = name();
            const bool restarting = before == m_folder;
            m_folder = restarting ? QString() : before;
            emit note(QString("%1 could not be opened. %2").arg(failed, error.isEmpty() ? "Its project file cannot be read." : error), true);
            m_folder.isEmpty() ? setState(Empty, "No project is open") : setState(Open);
            return;
        }
        m_playedFrom = 0;
        setState(Open);
        seek(beat);
        reload();
    });
}

void Project::openFrames(const QJsonObject &memory)
{
    if (m_frames && m_frames->name == memory["name"].toString()) return;
    try { m_frames = std::make_shared<Frames>(memory); }
    catch (const std::exception &e) { emit note(QString("There is no preview: %1").arg(e.what()), true); }
}

void Project::died(const QString &why)
{
    setPlace(beat(), steadyNs());
    setPlaying(false);
    m_frames.reset();
    m_transportCalls = 0;
    m_seeking = m_reloading = m_reloadAgain = m_dragging = false;
    m_nextSeek = -1;
    const bool lost = m_dirty;
    if (std::exchange(m_dirty, false)) emit dirtyChanged();
    setState(Stopped, why + (m_folder.isEmpty() ? QString() : lost ? QString("\nChanges since the last save of %1 are lost.").arg(name()) : QString("\nNo saved work is lost.")));
}

void Project::received(const QString &event, const QJsonObject &data)
{
    if (event == "transport") {
        if (!m_transportCalls) position(data);
    } else if (event == "project:dirty") {
        m_dirty = data["dirty"].toBool();
        emit dirtyChanged();
    } else if (event == "preview:memory") {
        openFrames(data);
    } else if (event == "plugin:loading") {
        if (m_state == Opening) setState(Opening, "Opening " + name() + (data["loading"].toBool() ? "\nLoading " + data["name"].toString() : QString()));
    } else if (event == "engine:error") {
        const QString code = data["code"].toString(), message = data["message"].toString();
        qWarning("engine: %s: %s", qPrintable(code), qPrintable(message));
        if (code == "proxy" || code == "upkeep") return;  // nothing the user has to know: the original is played instead
        emit note(code == "autosave" ? "Autosave failed: " + message : message, true);
    }
}

// ── Edits ───────────────────────────────────────────────────────────────────

// Reads everything in use again. Answers from before the latest edit are not shown, and at most one round is under way.
// shortcut: one round reads it all. From the first panel that edits on, a table says which lists an edit changes.
void Project::reload()
{
    if (m_reloading) { m_reloadAgain = true; return; }
    m_reloading = true;
    auto ticks = std::make_shared<double>(0);
    const auto measure = [ticks](const QJsonValue &list, const QString &) {
        const QJsonArray all = list.toArray();
        for (const QJsonValue item : all) *ticks = std::max(*ticks, item["positionTicks"].toDouble() + item["durationTicks"].toDouble());
    };
    m_engine->call("timeline_getClips", {}, measure);
    m_engine->call("timeline_getPatternBlocks", {}, measure);
    auto undo = std::make_shared<bool>(false);
    m_engine->call("undo_canUndo", {}, [undo](const QJsonValue &can, const QString &) { *undo = can.toBool(); });
    m_engine->call("undo_canRedo", {}, [this, ticks, undo](const QJsonValue &can, const QString &error) {
        if (!error.isEmpty()) return;  // the engine stopped
        m_reloading = false;
        if (std::exchange(m_reloadAgain, false)) { reload(); return; }
        m_length = *ticks / TICKS;
        m_canUndo = *undo;
        m_canRedo = can.toBool();
        emit reloaded();
    });
}

void Project::step(bool redo)
{
    if (m_state != Open) return;
    auto what = std::make_shared<QString>();
    m_engine->call(redo ? "undo_getRedoDescription" : "undo_getUndoDescription", {}, [what](const QJsonValue &text, const QString &) { *what = undoLabel(text.toString()); });
    m_engine->call(redo ? "undo_redo" : "undo_undo", {}, [this, redo, what](const QJsonValue &done, const QString &error) {
        const QString word = redo ? "Redo" : "Undo";
        if (m_state != Open) return;
        if (!error.isEmpty()) emit note(word + " failed: " + error, true);
        else if (!done.toBool()) emit note(redo ? "Nothing to redo" : "Nothing to undo", false);
        else emit note(what->isEmpty() ? word : word + ": " + *what, false);
    });
    reload();
}

QString undoLabel(QString description)
{
    static const QRegularExpression numbers(R"(\s*(?:\((?:track|pattern|region)\b|\bid=).*$)", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression which(R"(^((?:Rename|Remove|Convert|Assign|Route) (?:Track|Pattern)) \d+)");
    return description.remove(numbers).replace(which, "\\1").trimmed();
}

void Project::setDragging(bool dragging)
{
    if (m_state != Open || m_dragging == dragging) return;
    m_dragging = dragging;
    m_engine->call("undo_setGesture", {dragging});
}

void Project::save(std::function<void(bool)> then)
{
    if (m_state != Open) { if (then) then(false); return; }
    m_engine->call("project_save", {}, [this, then](const QJsonValue &saved, const QString &error) {
        if (saved.toBool()) emit note("Saved", false);
        else emit note(QString("%1 was not saved. ").arg(name()) + (error.isEmpty() ? "Check that its folder can be written to and the drive has room." : error), true);
        if (then) then(saved.toBool());
    });
}

void Project::askDirty(std::function<void(bool)> then)
{
    m_engine->call("project_isDirty", {}, [then](const QJsonValue &dirty, const QString &) { then(dirty.toBool()); });
}

bool Project::mayBeDirty() const { return m_state == Open && (m_dirty || !m_engine->idle()); }

// ── Transport ───────────────────────────────────────────────────────────────

double Project::beat() const { return m_playing ? m_beat + double(steadyNs() - m_beatAt) / 1e9 * m_bpm / 60 : m_beat; }

void Project::setPlace(double beat, qint64 atNs)
{
    m_beat = beat;
    m_beatAt = atNs;
    showTime();
}

void Project::setPlaying(bool playing)
{
    if (m_playing == playing) return;
    m_playing = playing;
    emit playingChanged();
}

// The window shows the command at once. The state asked for behind it says whether it worked.
void Project::transport(const QString &command, const QJsonArray &args)
{
    ++m_transportCalls;
    m_engine->call(command, args, [this](const QJsonValue &, const QString &error) { if (!error.isEmpty() && m_state == Open) emit note(error, true); });
    m_engine->call("transport_getState", {}, [this, seeking = command == "transport_seek"](const QJsonValue &state, const QString &error) {
        if (!error.isEmpty()) return;
        --m_transportCalls;
        if (seeking) m_seeking = false;
        if (seeking && m_nextSeek >= 0) seek(std::exchange(m_nextSeek, -1));
        else if (!m_transportCalls) position(state.toObject());
    });
}

void Project::play()
{
    if (m_state != Open || m_playing) return;
    m_playedFrom = m_beat;
    setPlace(m_beat, steadyNs());
    setPlaying(true);
    transport("play");
}

void Project::pause()
{
    if (m_state != Open || !m_playing) return;
    setPlace(beat(), steadyNs());
    setPlaying(false);
    transport("pause");
}

void Project::stopPlaying()
{
    if (m_state != Open) return;
    setPlaying(false);
    setPlace(0, steadyNs());
    m_nextSeek = -1;
    transport("stop");
}

void Project::togglePlaying() { m_playing ? pause() : play(); }

void Project::spaceKey()
{
    if (!m_playing || m_settings.value("spacebarMode") != "play-stop") { togglePlaying(); return; }
    const double from = m_playedFrom;
    stopPlaying();
    seek(from);
}

// While the mouse drags there is a new place every frame: one at a time is sent, and always the last one.
void Project::seek(double beat)
{
    if (m_state != Open) return;
    setPlace(std::max(0.0, beat), steadyNs());
    if (m_seeking) { m_nextSeek = m_beat; return; }
    m_seeking = true;
    transport("transport_seek", {m_beat});
}

void Project::position(const QJsonObject &state)
{
    const bool playing = state["isPlaying"].toBool();
    const qint64 now = steadyNs();
    const qint64 at = playing && state.contains("timeNs") ? state["timeNs"].toInteger() : now;
    // Playing: what is heard now. Stopped: the exact place, or the playhead would jump back a little after every seek.
    const double beat = std::max(0.0, state[playing ? "positionBeats" : "rawPositionBeats"].toDouble());
    m_bpm = state["bpm"].toDouble(m_bpm);
    const double shown = m_playing ? m_beat + double(at - m_beatAt) / 1e9 * m_bpm / 60 : m_beat;
    const bool put = playing != m_playing || !playing || std::abs(beat - shown) * 60000 / m_bpm > DRIFT_MS;
    setPlaying(playing);
    if (put) setPlace(beat, at);
}

void Project::tick()
{
    if (steadyNs() - m_timeShownAt > TIME_NS) showTime();
    else emit moved();
}

void Project::showTime()
{
    m_timeShownAt = steadyNs();
    const double beats = beat();
    const qint64 ms = qint64(beats * 60000 / m_bpm);
    m_time = QString("%1:%2.%3    %4.%5").arg(ms / 60000, 2, 10, QChar('0')).arg(ms / 1000 % 60, 2, 10, QChar('0')).arg(ms % 1000, 3, 10, QChar('0'))
                 .arg(int(beats / 4) + 1).arg(int(std::fmod(beats, 4)) + 1);
    emit moved();
}

void Project::setPictureVisible(bool visible)
{
    if (m_pictureVisible == visible) return;
    m_pictureVisible = visible;
    if (m_state != Stopped) m_engine->call("preview_setEnabled", {visible});  // on again, the engine redraws a stopped picture by itself
    emit pictureVisibleChanged();
}
