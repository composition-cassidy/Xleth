#include "commands/UndoManager.h"
#include <iostream>

UndoManager::UndoManager(int maxHistory) : maxHistory_(maxHistory) {}

void UndoManager::setPostMutationHook(std::function<void()> hook) {
    postMutationHook_ = std::move(hook);
}

void UndoManager::firePostMutationHook() const {
    if (postMutationHook_) postMutationHook_();
}

void UndoManager::setMutationMutex(std::recursive_mutex* mutex) {
    mutationMutex_ = mutex;
}

namespace {

// Holds the mutation mutex, if there is one, for the enclosing scope.
struct MutationLock {
    explicit MutationLock(std::recursive_mutex* m) : mutex(m) { if (mutex) mutex->lock(); }
    ~MutationLock() { if (mutex) mutex->unlock(); }
    MutationLock(const MutationLock&) = delete;
    MutationLock& operator=(const MutationLock&) = delete;
    std::recursive_mutex* mutex;
};

} // namespace

// ─── GroupCommand ─────────────────────────────────────────────────────────────
// The single undo entry a closed group becomes. Undo reverses the members
// newest-first, which is the order they would have been undone one at a time.

namespace {

class GroupCommand final : public Command {
public:
    GroupCommand(std::string label, std::vector<std::unique_ptr<Command>> commands)
        : label_(std::move(label)), commands_(std::move(commands)) {}

    void execute(Timeline& timeline) override {
        for (auto& c : commands_) c->execute(timeline);
    }

    void undo(Timeline& timeline) override {
        for (auto it = commands_.rbegin(); it != commands_.rend(); ++it)
            (*it)->undo(timeline);
    }

    std::string describe() const override {
        const std::string count = std::to_string(commands_.size()) + " edits";
        return label_.empty() ? count : label_ + " (" + count + ")";
    }

    // One surface's group belongs to that surface; a mixed group is the
    // timeline's, like every command that predates domains.
    const char* domain() const override {
        const char* first = commands_.empty() ? "timeline" : commands_.front()->domain();
        for (const auto& c : commands_)
            if (std::string(c->domain()) != first) return "timeline";
        return first;
    }

private:
    std::string label_;
    std::vector<std::unique_ptr<Command>> commands_;
};

} // namespace

void UndoManager::noteNewEdit() {
    noteGestureStep();
    liveKey_.clear();   // whatever was being dragged, this is a different edit
    // Branch detection (pre-push): if the savepoint lies in the redo history
    // we're about to discard, the savepoint command is being destroyed.
    // In the pop-on-undo model, that's the case when savepointIndex_ is
    // greater than undoStack_.size() — i.e. the user undid past the save.
    if (!savepointPoisoned_ && savepointIndex_ > undoStack_.size()) {
        savepointPoisoned_ = true;
    }

    // Clear redo stack — a new edit invalidates the forward history
    if (!redoStack_.empty()) {
        std::cout << "[Undo] Redo stack cleared ("
                  << redoStack_.size() << " item(s)) by new command\n";
        redoStack_.clear();
    }
}

void UndoManager::pushUndoEntry(std::unique_ptr<Command> cmd) {
    undoStack_.push_back(std::move(cmd));

    // Enforce history cap — drop the oldest entry if exceeded
    if ((int)undoStack_.size() > maxHistory_) {
        undoStack_.erase(undoStack_.begin());
        // Stack shifted down by one — keep savepointIndex_ pointing at the
        // same command. If the savepoint command itself was dropped, poison.
        if (savepointIndex_ == 0) {
            savepointPoisoned_ = true;
        } else {
            --savepointIndex_;
        }
        std::cout << "[Undo] Stack overflow: dropped oldest entry"
                     " (max=" << maxHistory_ << ")\n";
    }
}

void UndoManager::setGesture(bool active) {
    if (active) noteGestureStep();
    if (active && !gestureActive_) ++gesture_;
    gestureActive_ = active;
}

bool UndoManager::continuesLiveEdit(const std::string& key) {
    if (key.empty() || key != liveKey_ || liveGesture_ != gesture_) return false;
    const auto now = std::chrono::steady_clock::now();
    if (!gestureActive_ && now - liveAt_ >= mergeWindow_) return false;
    liveAt_ = gestureStepAt_ = now;
    return true;
}

void UndoManager::recordApplied(std::unique_ptr<Command> cmd, std::string key) {
    if (!cmd) return;
    const std::string desc = cmd->describe();
    noteNewEdit();
    if (openGroup_) openGroup_->commands.push_back(std::move(cmd));
    else            pushUndoEntry(std::move(cmd));
    liveKey_     = std::move(key);
    liveGesture_ = gesture_;
    liveAt_      = std::chrono::steady_clock::now();
    std::cout << "[Undo] Record '" << desc << "'"
              << " | undo=" << undoStack_.size()
              << " redo=" << redoStack_.size() << "\n";
}

void UndoManager::execute(std::unique_ptr<Command> cmd, Timeline& timeline) {
    const std::string desc = cmd->describe();
    {
        MutationLock lock(mutationMutex_);
        cmd->execute(timeline);
    }
    // A command that opts out of undo history has still mutated the timeline, so
    // the hook must fire on this path too.
    if (!cmd->shouldRecordInUndoHistory()) {
        lastUnrecorded_ = std::move(cmd);   // keep it readable for the caller
        firePostMutationHook();
        return;
    }
    lastUnrecorded_.reset();

    noteNewEdit();

    if (openGroup_) {
        // Collected, not pushed: the group becomes one entry when it closes.
        openGroup_->commands.push_back(std::move(cmd));
        std::cout << "[Undo] Execute '" << desc << "' (in group '"
                  << openGroup_->label << "', " << openGroup_->commands.size()
                  << " so far)\n";
        firePostMutationHook();
        return;
    }

    pushUndoEntry(std::move(cmd));

    std::cout << "[Undo] Execute '" << desc << "'"
              << " | undo=" << undoStack_.size()
              << " redo=" << redoStack_.size() << "\n";

    firePostMutationHook();
}

int UndoManager::beginGroup(std::string label) {
    noteGestureStep();
    commitOpenGroup();   // groups do not nest
    openGroup_ = std::make_unique<OpenGroup>();
    openGroup_->token = nextGroupToken_++;
    if (nextGroupToken_ <= 0) nextGroupToken_ = 1;
    openGroup_->label = std::move(label);
    return openGroup_->token;
}

bool UndoManager::endGroup(int token) {
    if (!openGroup_ || openGroup_->token != token) return false;
    commitOpenGroup();
    return true;
}

bool UndoManager::isGroupOpen() const { return openGroup_ != nullptr; }

void UndoManager::commitOpenGroup() {
    if (!openGroup_) return;
    liveKey_.clear();   // the entry it was adding to is inside the closed group now
    std::unique_ptr<OpenGroup> group = std::move(openGroup_);
    if (group->commands.empty()) return;

    const size_t count = group->commands.size();
    if (count == 1) {
        pushUndoEntry(std::move(group->commands.front()));
    } else {
        pushUndoEntry(std::make_unique<GroupCommand>(std::move(group->label),
                                                     std::move(group->commands)));
    }
    std::cout << "[Undo] Group closed: " << count << " command(s) -> '"
              << undoStack_.back()->describe() << "'"
              << " | undo=" << undoStack_.size()
              << " redo=" << redoStack_.size() << "\n";
}

bool UndoManager::undo(Timeline& timeline) {
    commitOpenGroup();
    liveKey_.clear();
    if (undoStack_.empty()) {
        std::cout << "[Undo] WARNING undo(): nothing to undo\n";
        return false;
    }

    auto& cmd = undoStack_.back();
    const std::string desc = cmd->describe();
    {
        MutationLock lock(mutationMutex_);
        cmd->undo(timeline);
    }
    redoStack_.push_back(std::move(cmd));
    undoStack_.pop_back();

    std::cout << "[Undo] Undo '" << desc << "'"
              << " | undo=" << undoStack_.size()
              << " redo=" << redoStack_.size() << "\n";

    firePostMutationHook();
    return true;
}

bool UndoManager::redo(Timeline& timeline) {
    commitOpenGroup();
    liveKey_.clear();
    if (redoStack_.empty()) {
        std::cout << "[Undo] WARNING redo(): nothing to redo\n";
        return false;
    }

    auto& cmd = redoStack_.back();
    const std::string desc = cmd->describe();
    {
        MutationLock lock(mutationMutex_);
        cmd->execute(timeline);
    }
    if (!cmd->shouldRecordInUndoHistory()) {
        firePostMutationHook();
        return false;
    }
    undoStack_.push_back(std::move(cmd));
    redoStack_.pop_back();

    std::cout << "[Undo] Redo '" << desc << "'"
              << " | undo=" << undoStack_.size()
              << " redo=" << redoStack_.size() << "\n";

    firePostMutationHook();
    return true;
}

bool UndoManager::canUndo() const { return !undoStack_.empty(); }
bool UndoManager::canRedo() const { return !redoStack_.empty(); }

std::string UndoManager::getUndoDescription() const {
    return undoStack_.empty() ? "" : undoStack_.back()->describe();
}

std::string UndoManager::getRedoDescription() const {
    return redoStack_.empty() ? "" : redoStack_.back()->describe();
}

int UndoManager::getUndoCount() const { return static_cast<int>(undoStack_.size()); }
int UndoManager::getRedoCount()  const { return static_cast<int>(redoStack_.size()); }

std::string UndoManager::getUndoDomain() const {
    return undoStack_.empty() ? std::string{} : std::string(undoStack_.back()->domain());
}

std::string UndoManager::getRedoDomain() const {
    return redoStack_.empty() ? std::string{} : std::string(redoStack_.back()->domain());
}

namespace {
std::vector<UndoManager::HistoryEntry>
snapshotStack(const std::vector<std::unique_ptr<Command>>& stack) {
    std::vector<UndoManager::HistoryEntry> out;
    out.reserve(stack.size());
    for (const auto& c : stack)
        out.push_back({ c->describe(), std::string(c->domain()) });
    return out;
}
} // namespace

std::vector<UndoManager::HistoryEntry> UndoManager::getUndoHistory() const {
    return snapshotStack(undoStack_);
}

std::vector<UndoManager::HistoryEntry> UndoManager::getRedoHistory() const {
    return snapshotStack(redoStack_);
}

int UndoManager::countByDomain(const std::string& domain) const {
    int n = 0;
    for (const auto& c : undoStack_) if (domain == c->domain()) ++n;
    return n;
}

void UndoManager::clear() {
    liveKey_.clear();
    lastUnrecorded_.reset();
    openGroup_.reset();   // whatever it held is discarded with the rest
    const int u = getUndoCount(), r = getRedoCount();
    undoStack_.clear();
    redoStack_.clear();
    savepointIndex_ = 0;
    savepointPoisoned_ = false;
    std::cout << "[Undo] Cleared history (" << u << " undo, " << r << " redo)\n";
}

void UndoManager::markSavepoint() {
    // The edits an open group already made are part of what was just saved.
    commitOpenGroup();
    // The next step of a drag in progress is past the save: it needs its own entry,
    // or the project would read as clean.
    liveKey_.clear();
    savepointIndex_ = undoStack_.size();
    savepointPoisoned_ = false;
    std::cout << "[Undo] Savepoint marked at depth " << savepointIndex_ << "\n";
}

bool UndoManager::isDirty() const {
    if (openGroup_ && !openGroup_->commands.empty()) return true;
    return savepointPoisoned_ || undoStack_.size() != savepointIndex_;
}
