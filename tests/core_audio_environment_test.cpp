#include "../src/core/core_audio_environment.h"
#include "../src/audio/audio_feedback.h"

#include <cassert>
#include <thread>

namespace {
unsigned calls = 0;
bool active = false;
unsigned occupancy = 0;
bool low = false;

void record(bool value, unsigned percent, bool likely)
{
    ++calls;
    active = value;
    occupancy = percent;
    low = likely;
}
}

int main()
{
    CoreAudioEnvironment core;
    const retro_audio_buffer_status_callback registration{record};
    assert(!core.enabled());
    assert(!core.set_status(&registration));
    for (unsigned session = 0; session < 2; ++session) {
        core.open(true);
        assert(core.enabled());
        assert(core.set_status(&registration));
        core.report(true, 23, true);
        assert(calls == session + 1 && active && occupancy == 23 && low);
        assert(!core.accepts_latency());
        core.run([&] { assert(core.accepts_latency()); });
        assert(!core.accepts_latency());
        assert(core.set_status(nullptr));
        core.report(false, 0, false);
        assert(calls == session + 1);
        assert(core.set_status(&registration));
        core.open(false);
        assert(!core.enabled());
        core.report(false, 0, false);
        assert(calls == session + 1);
    }

    assert(rr::latency_frames(1, 44100) == 45);
    assert(rr::latency_frames(512, 48000) == 24576);
    rr::AudioPlaybackFeedback playback;
    const auto read = [&] { return playback.read(48000, 4800, 800, true); };
    assert(read().occupancy == 0 && read().underrun_likely);
    playback.publish(2400, false);
    assert(read().occupancy == 50 && !read().underrun_likely);
    playback.publish(9600, false);
    assert(read().occupancy == 100);
    assert(!playback.read(48000, 4800, 800, false).active);
    playback.reset();
    assert(read().occupancy == 0);

    std::thread producer([&] {
        for (unsigned i = 0; i < 2000; ++i)
            playback.publish(i * 5, i % 2);
    });
    for (unsigned i = 0; i < 2000; ++i)
        assert(read().occupancy <= 100);
    producer.join();
}
