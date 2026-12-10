// Optional Linux integration test with SDL's dummy and OpenAL Soft's null audio.
#include "../src/audio/audio_backend.h"
#include "../src/globals.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <vector>

Logger logger;
std::map<std::string, std::string> conf_map;
int retrorun_audio_buffer = 800;
bool retrorun_audio_stable_buffer = false;
int retrorun_sdl_audio_stretch_percent = 0;
int retrorun_sdl_audio_stretch_low_ms = 0;
int retrorun_go2_audio_stretch_percent = 0;
int retrorun_go2_audio_stretch_low_ms = 0;

int main()
{
    for (const auto* backend : {rr_audio_backend_sdl2(), rr_audio_backend_go2()}) {
        for (int repeat = 0; repeat < 2; ++repeat) {
            void* audio = backend->create(48000);
            assert(audio && backend->valid(audio));
            const auto baseline = backend->feedback(audio).effective_ms;
            assert(baseline < 192);
            backend->set_minimum_latency(audio, 192);
            assert(backend->feedback(audio).effective_ms >= 192);
            const unsigned chunk = std::max(800u, backend->minimum_chunk(audio));
            std::vector<short> samples(chunk * 2);
            for (int i = 0; i < 16; ++i) {
                assert(backend->submit(audio, samples.data(), chunk));
                const auto feedback = backend->feedback(audio);
                assert(feedback.active && feedback.occupancy <= 100);
            }
            backend->flush(audio);
            assert(backend->feedback(audio).occupancy == 0);
            backend->pause(audio, true);
            assert(!backend->feedback(audio).active);
            backend->pause(audio, false);
            assert(backend->feedback(audio).active);
            backend->set_minimum_latency(audio, 0);
            assert(backend->feedback(audio).effective_ms == baseline);
            backend->cancel(audio);
            assert(!backend->feedback(audio).active);
            backend->release_thread(audio);
            backend->destroy(audio);
        }
        std::printf("%s audio feedback/latency smoke passed\n", backend->name);
    }
}
