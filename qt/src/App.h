#pragma once
#include "Project.h"
#include "Settings.h"
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

class QSessionManager;

// The app around the project: its questions and notes, opening, closing, and Windows shutting down.
class App : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("made in main.cpp")
    Q_PROPERTY(Project *project READ project CONSTANT)
    Q_PROPERTY(bool asking READ asking NOTIFY questionChanged)
    Q_PROPERTY(QString question READ question NOTIFY questionChanged)
    Q_PROPERTY(QString detail READ detail NOTIFY questionChanged)
    Q_PROPERTY(QStringList answers READ answers NOTIFY questionChanged)
    Q_PROPERTY(int enterAnswer READ enterAnswer NOTIFY questionChanged)
    Q_PROPERTY(QString note READ note NOTIFY noteChanged)
    Q_PROPERTY(bool noteIsError READ noteIsError NOTIFY noteChanged)
public:
    App(const QString &engineExe, const QString &dataFolder, const QString &electronSettings);

    Project *project() { return &m_project; }
    bool asking() const { return !m_questions.isEmpty(); }
    QString question() const { return asking() ? m_questions.last().text : QString(); }
    QString detail() const { return asking() ? m_questions.last().detail : QString(); }
    QStringList answers() const { return asking() ? m_questions.last().answers : QStringList(); }
    int enterAnswer() const { return asking() ? m_questions.last().enter : 0; }
    QString note() const { return m_note; }
    bool noteIsError() const { return m_noteIsError; }

    Q_INVOKABLE void open(const QUrl &folder);
    void openFolder(const QString &folder);
    Q_INVOKABLE void save() { m_project.save(); }
    Q_INVOKABLE bool close();              // true: the window may close now. Otherwise a question is on its way
    Q_INVOKABLE void answer(int index);
    Q_INVOKABLE void escape();
    Q_INVOKABLE void dismissNote();

signals:
    void questionChanged();
    void noteChanged();
    void quit();

private:
    struct Question { QString id, text, detail; QStringList answers; int enter, escape; std::function<void(int)> then; };
    void ask(Question question);
    void forget(const QString &id);
    void showNote(const QString &text, bool isError);
    void leave(const QString &why, std::function<void()> then);
    void quitNow();
    void windowsEnds(QSessionManager &session);  // shutting down, restarting or signing out

    Settings m_settings;
    Project m_project;
    QList<Question> m_questions;           // the last one is shown
    QString m_note;
    bool m_noteIsError = false, m_quitting = false, m_leaving = false;
    QTimer m_noteTime;
};
