#pragma once
#include "Command.h"
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class Timeline;

// ─── UndoManager ──────────────────────────────────────────────────────────────
// Owns two LIFO stacks of Commands (undo and redo).
//
// Rules:
//   • execute() calls cmd->execute(); rejected commands are not recorded,
//     successful commands push onto undo stack and clear redo stack.
//   • undo()    pops the undo stack, calls cmd->undo(), pushes onto redo stack.
//   • redo()    pops the redo stack, calls cmd->execute(), pushes onto undo stack.
//   • If undoStack exceeds maxHistory, the oldest entry is silently dropped.
//
// NOT thread-safe — call from a single thread only. (setMutationMutex below
// does not change that: it protects the TIMELINE against a concurrent reader,
// not this class against a second writer.)

class UndoManager {
public:
    explicit UndoManager(int maxHistory = 100);

    // The command stays alive at least until the next execute() / undo() /
    // redo() / clear(), recorded or not. Callers routinely keep a raw pointer
    // to read the command's results (assigned ids, what it removed) right after
    // this returns; a command that declined to be recorded used to be destroyed
    // before they could, and those reads landed in freed memory.
    void execute(std::unique_ptr<Command> cmd, Timeline& timeline);
    bool undo(Timeline& timeline);
    bool redo(Timeline& timeline);

    // ─── Live edits (faders, knobs) ───────────────────────────────────────────
    // A control being dragged is applied on every step, long before there is an
    // edit to record, and one drag is ONE entry. The handler does this per step:
    //
    //   if (!undo.continuesLiveEdit(key)) { read the old value; apply; recordApplied(cmd, key); }
    //   else                              { apply; }
    //
    // `key` names the target ("vol:3", "fx:3:<instance id>"). A step continues the
    // newest entry when it has the same key, nothing else touched the history since
    // (a save, undo, or any other edit ends the run), and it belongs to the same
    // press of the pointer: setGesture(true) on press starts a new one, and while it
    // is held a pause of any length does not split the drag. With no press in
    // progress (wheel, arrow keys, a commit just after release) steps less than
    // mergeWindow apart are one edit.
    //
    // recordApplied() does not run the command, take the mutation lock or fire the
    // post-mutation hook: the edit is already live and the timeline's content has
    // not changed.
    bool continuesLiveEdit(const std::string& key);
    void recordApplied(std::unique_ptr<Command> cmd, std::string key);
    void setGesture(bool active);
    bool isGestureActive() const { return gestureActive_; }
    // When a press began or last changed something. Handlers that preview a drag
    // without an undo entry say so with noteGestureStep().
    std::chrono::steady_clock::time_point lastGestureStep() const { return gestureStepAt_; }
    void noteGestureStep() { gestureStepAt_ = std::chrono::steady_clock::now(); }
    void setMergeWindow(std::chrono::milliseconds window) { mergeWindow_ = window; }

    bool canUndo() const;
    bool canRedo() const;

    // Description of the next command to be undone / redone ("" if none).
    std::string getUndoDescription() const;
    std::string getRedoDescription() const;

    int getUndoCount() const;
    int getRedoCount() const;

    // ─── Per-surface history (Command::domain) ────────────────────────────────
    // There is exactly ONE undo stack for the whole app, but not one editing
    // surface: the Sample Sandbox panel has its own Undo/Redo buttons, and
    // pressing them must not quietly undo a timeline clip move that happens to
    // sit on top. These let a caller ask what the next entry actually belongs
    // to before offering to undo it.
    //
    // Domain of the next command to be undone / redone ("" if none).
    std::string getUndoDomain() const;
    std::string getRedoDomain() const;

    struct HistoryEntry {
        std::string description;
        std::string domain;
    };

    // Both are OLDEST → NEWEST, so the last element is the next one to be
    // undone (resp. redone) — the same order the stacks themselves are in.
    std::vector<HistoryEntry> getUndoHistory() const;
    std::vector<HistoryEntry> getRedoHistory() const;

    // Entries whose domain == `domain`. Cheap enough to call from a UI poll:
    // the stack is capped at maxHistory (100 by default).
    int countByDomain(const std::string& domain) const;

    void clear();

    // ─── Groups ───────────────────────────────────────────────────────────────
    // A gesture that issues several commands (pitch-shift a selection, delete a
    // selection of pattern blocks, a move that first removes what it lands on)
    // is ONE edit to the user. Between beginGroup() and endGroup() every
    // recorded command is collected and lands on the undo stack as a single
    // entry: one undo() reverses all of them (newest first), one redo() replays
    // them in order.
    //
    // This is what makes a large gesture undoable at all: the history is capped
    // (maxHistory), and 150 individually-recorded pitch shifts used to push the
    // first 50 out of it, leaving them impossible to undo.
    //
    // Groups do not nest and cannot be left open by accident:
    //   - beginGroup() while a group is open commits that group first;
    //   - undo(), redo() and markSavepoint() commit an open group before doing
    //     anything else, and clear() discards it with the rest of the history;
    //   - endGroup() only closes the group whose token it is handed, so a late
    //     endGroup() from an abandoned gesture cannot close a newer group.
    // The worst a caller that never calls endGroup() can do is fold the edits
    // made until the next undo/redo/save/beginGroup into its own entry.
    //
    // A group with no recorded commands leaves no entry; a group with exactly
    // one records that command as it is.
    //
    // Returns a token (> 0) identifying the group.
    int  beginGroup(std::string label);
    bool endGroup(int token);
    bool isGroupOpen() const;

    // ─── Dirty / savepoint tracking ───────────────────────────────────────────
    // markSavepoint() records the current undo-stack depth as "saved state".
    // isDirty() returns true when the stack has diverged from that state —
    // either by count (new edits / undos past savepoint) or by branch
    // poisoning (a new edit was executed after undoing past the savepoint,
    // which destroys the redo history that contained the savepoint command).
    //
    // markSavepoint() does NOT touch the redo stack — users expect Ctrl+Y to
    // still work after saving.
    void markSavepoint();
    bool isDirty() const;

    // An edit that is not on the undo stack (a relinked source). Only a save or
    // a new / loaded project makes it clean again, never an undo.
    void markDirty() { savepointPoisoned_ = true; }

    // ─── Post-mutation hook ───────────────────────────────────────────────────
    // Invoked once after every execute / undo / redo that actually changed the
    // timeline. Exists so engine-side derived state that depends on timeline
    // CONTENT (not just on chains or routing) has a single, complete refresh
    // point instead of a call bolted onto every mutation handler.
    //
    // Every timeline mutation goes through this class by project invariant, so a
    // hook here cannot be bypassed by a new command type — which is exactly the
    // property per-handler wiring lacks.
    //
    // Main/message thread only. The hook must not throw and must not mutate the
    // timeline (it runs while the command stacks are consistent but unlocked).
    void setPostMutationHook(std::function<void()> hook);

    // ─── Mutation guard ───────────────────────────────────────────────────────
    // When set, the mutex is held for exactly the span in which a command
    // changes the timeline — Command::execute() and Command::undo() — and
    // released before stack bookkeeping and the post-mutation hook run.
    //
    // It exists for the one other thread that reads the timeline: the video
    // thread, which looks up tracks, regions and sources on every preview
    // frame. Those are std::map lookups; a command inserting or erasing a node
    // in the same map underneath one is a data race that can walk a tree
    // mid-rebalance or read a node that was just freed. Locking around each
    // mutation handler would work only until the next handler forgets — a
    // handful of them took the lock and well over a hundred did not. Every
    // timeline mutation goes through this class by project invariant, so one
    // lock here covers all of them, including command types not written yet.
    //
    // Recursive on purpose: several bridge handlers already hold this same
    // mutex around their execute() call (so that follow-up work lands in the
    // same critical section), and they must keep working unchanged.
    //
    // The pointee must outlive the UndoManager. nullptr (the default) disables
    // the guard, which is what every unit test wants.
    void setMutationMutex(std::recursive_mutex* mutex);

private:
    void firePostMutationHook() const;
    // Bookkeeping shared by a plain execute() and a grouped one.
    void noteNewEdit();
    void pushUndoEntry(std::unique_ptr<Command> cmd);
    void commitOpenGroup();

    struct OpenGroup {
        int token = 0;
        std::string label;
        std::vector<std::unique_ptr<Command>> commands;
    };
    std::unique_ptr<OpenGroup> openGroup_;
    int nextGroupToken_ = 1;

    // The live edit still being added to: its target, the press it belongs to and
    // when its last step came. Empty key = none.
    std::string liveKey_;
    int  liveGesture_ = 0;
    std::chrono::steady_clock::time_point liveAt_{};
    std::chrono::steady_clock::time_point gestureStepAt_{};
    int  gesture_ = 0;
    bool gestureActive_ = false;
    std::chrono::milliseconds mergeWindow_{ 1000 };

    // The most recent command that ran but was not recorded. Held only so the
    // caller's pointer to it stays valid; see execute().
    std::unique_ptr<Command> lastUnrecorded_;

    std::function<void()> postMutationHook_;
    std::recursive_mutex* mutationMutex_ = nullptr;

    std::vector<std::unique_ptr<Command>> undoStack_;
    std::vector<std::unique_ptr<Command>> redoStack_;
    int maxHistory_;

    // Undo-stack depth at which the project was last saved.
    size_t savepointIndex_ = 0;
    // Set when a divergent branch destroys the savepoint command.
    bool savepointPoisoned_ = false;
};
