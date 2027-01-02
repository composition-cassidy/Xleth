#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QtQml/qqmlregistration.h>
#include <functional>
#include <memory>

class Engine;
class Settings;
struct Frames;

// The open project, and the only way to the engine. Every panel reads from here and asks here for its edits, so that one
// place sees every edit (QT_APP.md, sections 1 to 3).
class Project : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("made by App")
    Q_PROPERTY(State state READ state NOTIFY stateChanged)
    Q_PROPERTY(QString status READ status NOTIFY stateChanged)    // what is going on while there is no project to see
    Q_PROPERTY(QString name READ name NOTIFY stateChanged)
    Q_PROPERTY(bool dirty READ dirty NOTIFY dirtyChanged)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY reloaded)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY reloaded)
    Q_PROPERTY(double length READ length NOTIFY reloaded)         // in beats
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
    Q_PROPERTY(double beat READ beat NOTIFY moved)
    Q_PROPERTY(QString time READ time NOTIFY moved)
    Q_PROPERTY(bool pictureVisible MEMBER m_pictureVisible WRITE setPictureVisible NOTIFY pictureVisibleChanged)
public:
    enum State { Starting, Empty, Opening, Open, Stopped };
    Q_ENUM(State)

    Project(const QString &engineExe, const QString &dataFolder, const Settings &settings, QObject *parent = nullptr);
    ~Project() override;

    void start();                             // starts the engine
    void stop();                              // ends it, at the end of the app
    Q_INVOKABLE void restart();               // after the engine stopped: same project, same place
    void openFolder(const QString &folder);   // the caller has asked about unsaved changes
    bool answering() const;
    void waitMore();
    void killEngine();

    Q_INVOKABLE void play();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void stopPlaying();           // and back to the start
    Q_INVOKABLE void togglePlaying();         // the play button
    Q_INVOKABLE void spaceKey();              // the same, or as the setting "spacebarMode" says
    Q_INVOKABLE void seek(double beat);
    Q_INVOKABLE void tick();                  // once per frame while playing
    Q_INVOKABLE void undo() { step(false); }
    Q_INVOKABLE void redo() { step(true); }
    void save(std::function<void(bool saved)> then = {});
    void askDirty(std::function<void(bool dirty)> then);  // the engine's word for it, edits just before included
    bool mayBeDirty() const;                  // known at once
    void setDragging(bool dragging);          // one drag is one undo step, and holds autosave back
    void setPictureVisible(bool visible);

    State state() const { return m_state; }
    QString status() const { return m_status; }
    QString folder() const { return m_folder; }
    QString name() const;
    bool dirty() const { return m_dirty; }
    bool canUndo() const { return m_canUndo; }
    bool canRedo() const { return m_canRedo; }
    double length() const { return m_length; }
    bool playing() const { return m_playing; }
    double beat() const;
    double bpm() const { return m_bpm; }
    QString time() const { return m_time; }
    std::shared_ptr<Frames> frames() const { return m_frames; }

signals:
    void stateChanged();
    void dirtyChanged();
    void reloaded();                          // everything in use was read again
    void playingChanged();
    void moved();
    void pictureVisibleChanged();
    void answeringChanged();
    void note(const QString &text, bool isError);

private:
    friend struct AppTest;                    // makes edits that no panel can make yet
    void launch(double beat);
    void load(const QString &folder, double beat);
    void setState(State state, const QString &status = {});
    void openFrames(const QJsonObject &memory);
    void received(const QString &event, const QJsonObject &data);
    void died(const QString &why);
    void reload();
    void step(bool redo);
    void transport(const QString &command, const QJsonArray &args = {});
    void position(const QJsonObject &state);
    void setPlace(double beat, qint64 atNs);
    void setPlaying(bool playing);
    void showTime();

    const Settings &m_settings;
    Engine *m_engine;
    State m_state = Starting;
    QString m_status, m_folder, m_time;
    std::shared_ptr<Frames> m_frames;
    bool m_dirty = false, m_canUndo = false, m_canRedo = false, m_playing = false, m_pictureVisible = true, m_dragging = false;
    bool m_reloading = false, m_reloadAgain = false;
    double m_length = 0, m_bpm = 140;
    double m_beat = 0;                        // true at m_beatAt (steady clock, ns), runs on from there while playing
    qint64 m_beatAt = 0, m_timeShownAt = 0;
    int m_transportCalls = 0;                 // without an answer. Older positions are ignored meanwhile
    bool m_seeking = false;
    double m_nextSeek = -1, m_playedFrom = 0;
};

// What the engine calls an undo step, without internal numbers: "Move Clip id=12" is "Move Clip".
QString undoLabel(QString description);
