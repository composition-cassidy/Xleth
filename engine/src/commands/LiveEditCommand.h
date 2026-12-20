#pragma once
#include "Command.h"

#include <functional>
#include <optional>
#include <string>
#include <utility>

// ─── LiveEditCommand ──────────────────────────────────────────────────────────
// Undo for an edit that has already been made while the user was still moving the
// control: a fader, a knob, an effect dropped into a chain. The handler applies
// the edit as it always did and then records one of these holding only the value
// from BEFORE it (UndoManager::recordApplied).
//
// The value after it is read back at undo time. History is linear, so by then the
// control is exactly where the edit left it: one entry covers a whole drag without
// being told about each step, and whatever else changed with it (a plugin's own
// window, a setting that moves another) comes back on redo.
//
// T is whatever `read` and `write` exchange: a gain, a bypass flag, a chain
// position, an effect's saved state, or a whole captured effect where "null" means
// it is not there. Model-only: both callables are injected.

template <class T>
class LiveEditCommand final : public Command {
public:
    using Read  = std::function<T()>;
    using Write = std::function<void(const T&)>;

    LiveEditCommand(std::string label, T before, Read read, Write write)
        : label_(std::move(label)), before_(std::move(before)),
          read_(std::move(read)), write_(std::move(write)) {}

    void undo(Timeline&) override {
        after_ = read_();
        write_(before_);
    }

    // Redo only: the first application happened before this was recorded.
    void execute(Timeline&) override {
        if (after_) write_(*after_);
    }

    std::string describe() const override { return label_; }

private:
    std::string      label_;
    T                before_;
    std::optional<T> after_;
    Read             read_;
    Write            write_;
};
