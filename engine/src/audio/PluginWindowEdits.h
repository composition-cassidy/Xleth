#pragma once

#include <cstdint>
#include <mutex>
#include <set>

// Used by the editor host to tell the user's edits in a plugin window from changes
// the plugin makes by itself (playback, mirrored automation, the state some plugins
// report right after opening). Only the user's edits mark the project unsaved.
//
// A held knob is certain. Preset loads and plugins that report no knob hold are not
// announced as such, so a change soon after a click, wheel or key press counts too.
// shortcut: a plugin that moves its own parameters off the audio thread right after a
// click counts as edited, needs a per-plugin rule if anyone hits it.
class PluginWindowEdits
{
public:
    static constexpr std::uint32_t kInputMs = 5000;   // slow preset loads

    void userInput(std::uint32_t nowMs)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hadInput_ = true;
        lastInputMs_ = nowMs;
    }

    void gestureBegin(int param) { std::lock_guard<std::mutex> lock(mutex_); held_.insert(param); }
    void gestureEnd(int param)   { std::lock_guard<std::mutex> lock(mutex_); held_.erase(param); }

    bool isUserParamChange(int param, bool onUiThread, std::uint32_t nowMs) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return held_.count(param) > 0 || (onUiThread && recentInput(nowMs));
    }

    bool isUserStateChange(std::uint32_t nowMs) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return recentInput(nowMs);
    }

private:
    // Unsigned difference: right across the clock's wrap-around.
    bool recentInput(std::uint32_t nowMs) const { return hadInput_ && nowMs - lastInputMs_ <= kInputMs; }

    mutable std::mutex mutex_;
    std::set<int>      held_;
    bool               hadInput_ = false;
    std::uint32_t      lastInputMs_ = 0;
};
