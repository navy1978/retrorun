#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

namespace rr {

struct AudioFeedback {
    bool active = false;
    unsigned occupancy = 0;
    bool underrun_likely = false;
    unsigned effective_ms = 0;
};

constexpr unsigned maximum_audio_latency_ms = 512;

inline uint64_t latency_frames(unsigned ms, unsigned rate)
{
    return (uint64_t(ms) * rate + 999) / 1000;
}

// Settings are written by the emulation thread. The backend observes the
// requested target on its next submission, without a control round trip.
class AudioPlaybackFeedback {
    std::atomic<unsigned> minimum_ms_{0};
    std::atomic<bool> observed_{false};
    // One coherent observation: high word is a wrapping monotonic timestamp,
    // low word is the frame count and whether the source is consuming it.
    std::atomic<uint64_t> sample_{0};

    static uint32_t now_ms()
    {
        using namespace std::chrono;
        return static_cast<uint32_t>(duration_cast<milliseconds>(
            steady_clock::now().time_since_epoch()).count());
    }

public:
    void set_minimum_ms(unsigned ms) { minimum_ms_.store(ms, std::memory_order_relaxed); }
    unsigned minimum_ms() const { return minimum_ms_.load(std::memory_order_relaxed); }

    bool observed() const { return observed_.load(std::memory_order_relaxed); }

    void reset() { sample_.store(0, std::memory_order_relaxed); }

    void publish(uint64_t frames, bool consuming)
    {
        if (!observed_.load(std::memory_order_relaxed))
            return;
        const auto count = std::min<uint64_t>(frames, UINT32_MAX >> 1);
        sample_.store((uint64_t(now_ms()) << 32) | (count << 1) | consuming,
                      std::memory_order_relaxed);
    }

    AudioFeedback read(unsigned rate, uint64_t target, uint64_t low,
                       bool active, unsigned playback_rate = 0,
                       uint64_t latency_target = 0)
    {
        observed_.store(true, std::memory_order_relaxed);
        if (!rate || !target)
            return {};
        const unsigned effective = static_cast<unsigned>(((latency_target ? latency_target : target) * 1000 + rate - 1) / rate);
        if (!active)
            return {false, 0, false, effective};
        const uint64_t sample = sample_.load(std::memory_order_relaxed);
        uint64_t frames = static_cast<uint32_t>(sample) >> 1;
        if (sample & 1) {
            const uint32_t age = now_ms() - static_cast<uint32_t>(sample >> 32);
            const uint64_t drained = uint64_t(age) * (playback_rate ? playback_rate : rate) / 1000;
            frames -= std::min(frames, drained);
        }
        return {true, static_cast<unsigned>(std::min(frames, target) * 100 / target),
                frames < low, effective};
    }
};

} // namespace rr
