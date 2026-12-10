#pragma once

#include "libretro.h"

// Owned by the emulation thread. The loader binds it to the frontend's
// thread-local core lifecycle so background cores cannot publish stale hooks.
class CoreAudioEnvironment {
    retro_audio_buffer_status_callback_t callback_ = nullptr;
    bool enabled_ = false;
    bool running_ = false;

public:
    void open(bool enabled) {
        callback_ = nullptr;
        enabled_ = enabled;
        running_ = false;
    }

    bool set_status(const retro_audio_buffer_status_callback* callback) {
        if (!enabled_)
            return false;
        callback_ = callback ? callback->callback : nullptr;
        return true;
    }

    bool enabled() const { return enabled_; }
    bool accepts_latency() const { return enabled_ && running_; }
    bool has_callback() const { return callback_ != nullptr; }
    void report(bool active, unsigned occupancy, bool likely) const {
        if (callback_)
            callback_(active, occupancy, likely);
    }

    template <typename Run>
    void run(Run run_core) {
        struct RunScope {
            bool& running;
            explicit RunScope(bool& value) : running(value) { running = true; }
            ~RunScope() { running = false; }
        } scope(running_);
        run_core();
    }
};
