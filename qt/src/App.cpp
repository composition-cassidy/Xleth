#include "App.h"
#include "ProjectFile.h"
#include "Theme.h"
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QSessionManager>
#include <QWindow>
#include <windows.h>

constexpr int NOTE_MS = 4000;
constexpr int DIRTY_MS = 3000;  // a busy engine gets this long to say whether there are unsaved changes

App::App(const QString &engineExe, const QString &dataFolder, const QString &electronSettings)
    : m_settings(dataFolder + "/settings.json", electronSettings), m_project(engineExe, dataFolder, m_settings)
{
    m_noteTime.setSingleShot(true);
    connect(&m_noteTime, &QTimer::timeout, this, &App::dismissNote);
    connect(&m_project, &Project::note, this, &App::showNote);
    const QString problem = Theme::get().useFromSettings(m_settings, {dataFolder + "/themes", QFileInfo(electronSettings).path() + "/themes"});
    if (!problem.isEmpty()) showNote(problem, true);
    connect(&m_project, &Project::answeringChanged, this, [this] {
        if (m_project.answering()) { forget("silent"); return; }
        ask({"silent", "XLETH's engine has not answered for a while.",
             "It may still be busy. Restarting it opens the project from its last save, and changes since then are lost.",
             {"Wait", "Restart the engine"}, 0, 0, [this](int answer) { answer ? m_project.killEngine() : m_project.waitMore(); }});
    });
    connect(qGuiApp, &QGuiApplication::commitDataRequest, this, &App::windowsEnds);
    // Without an engine nothing can be saved, so questions about saving are over.
    connect(&m_project, &Project::stateChanged, this, [this] { if (m_project.state() == Project::Stopped) { forget("unsaved"); m_leaving = false; } });
}

// ── Questions and notes ─────────────────────────────────────────────────────

void App::ask(Question question)
{
    for (const Question &open : m_questions) if (open.id == question.id) return;
    m_questions += std::move(question);
    emit questionChanged();
}

void App::forget(const QString &id)
{
    if (m_questions.removeIf([&](const Question &q) { return q.id == id; })) emit questionChanged();
}

void App::answer(int index)
{
    if (!asking()) return;
    const Question question = m_questions.takeLast();
    emit questionChanged();
    if (question.then) question.then(index);
}

void App::escape()
{
    if (asking()) answer(m_questions.last().escape);
}

void App::showNote(const QString &text, bool isError)
{
    m_note = text;
    m_noteIsError = isError;
    isError ? m_noteTime.stop() : m_noteTime.start(NOTE_MS);  // an error stays until it is clicked
    emit noteChanged();
}

void App::dismissNote()
{
    m_note.clear();
    emit noteChanged();
}

// ── Opening ─────────────────────────────────────────────────────────────────

void App::open(const QUrl &folder) { openFolder(folder.toLocalFile()); }

void App::openFolder(const QString &chosen)
{
    if (m_project.state() == Project::Starting && !m_project.folder().isEmpty()) return;
    if (m_project.state() == Project::Opening) return;
    const QString folder = QDir::cleanPath(QDir(chosen).absolutePath());
    const ProjectFile file = lookAtProject(folder);
    const QString name = QDir(folder).dirName();
    if (!file.problem.isEmpty()) {
        ask({"problem", QString("%1 cannot be opened.").arg(name), file.problem, {"OK"}, 0, 0, {}});
        return;
    }
    QJsonArray trusted = m_settings.value("trustedNetworkHosts").toArray();
    QStringList unknown = file.hosts;
    unknown.removeIf([&](const QString &host) { return trusted.contains(host); });
    const auto go = [this, folder] { leave("opening another project", [this, folder] { m_project.openFolder(folder); }); };
    if (unknown.isEmpty()) { go(); return; }
    ask({"network", QString("This project uses files on another computer: %1").arg(unknown.join(", ")),
         "Opening it makes Windows sign in there with your account. Continue only if you know this computer.",
         {"Open project", "Cancel"}, 1, 1, [this, go, trusted, unknown](int answer) mutable {
             if (answer) return;
             for (const QString &host : unknown) trusted += host;
             m_settings.set("trustedNetworkHosts", trusted);
             go();
         }});
}

// ── Leaving a project ───────────────────────────────────────────────────────

// Runs `then` once nothing can be lost any more, or the user does not mind. Asks the engine now, so that an edit made just
// before counts.
void App::leave(const QString &why, std::function<void()> then)
{
    if (m_leaving) return;
    if (m_project.state() != Project::Open) { then(); return; }
    m_leaving = true;
    auto answered = std::make_shared<bool>(false);
    const auto stay = [this] { m_leaving = false; };
    const auto go = [stay, then] { stay(); then(); };
    m_project.askDirty([this, why, stay, go, answered](bool dirty) {
        if (std::exchange(*answered, true) || m_project.state() != Project::Open) return;
        if (!dirty) { go(); return; }
        ask({"unsaved", "You have unsaved changes.", QString("Save %1 before %2?").arg(m_project.name(), why), {"Save", "Discard", "Cancel"}, 0, 2,
             [this, stay, go](int answer) {
                 if (answer == 0) m_project.save([stay, go](bool saved) { saved ? go() : stay(); });
                 else answer == 1 ? go() : stay();
             }});
    });
    QTimer::singleShot(DIRTY_MS, this, [this, why, stay, go, answered] {
        if (std::exchange(*answered, true)) return;
        ask({"unsaved", "XLETH's engine is busy or does not answer.", QString("Unsaved changes may be lost by %1 now.").arg(why),
             {"Go on without saving", "Cancel"}, 1, 1, [stay, go](int answer) { answer ? stay() : go(); }});
    });
}

bool App::close()
{
    if (!m_quitting) leave("closing XLETH", [this] { quitNow(); });
    return m_quitting;
}

void App::quitNow()
{
    m_quitting = true;
    emit quit();
}

// Windows asks every window whether it may end. Saying no shows the reason on its shutdown screen, and the question waits
// in XLETH for when the user comes back. Without unsaved work nothing is in the way.
void App::windowsEnds(QSessionManager &session)
{
    if (!m_project.mayBeDirty()) return;
    session.cancel();
    for (const QWindow *window : QGuiApplication::topLevelWindows())
        ShutdownBlockReasonCreate(reinterpret_cast<HWND>(window->winId()), L"There are unsaved changes.");
    close();
}
