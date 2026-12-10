// Optional integration probe for the firmware-pinned ARM64 core binaries.
// Usage: libretro_phase1_probe core.so test-content directory option-key
#include "../src/core/core_audio_environment.h"
#include "../src/audio/audio_feedback.h"

#include <cassert>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <dlfcn.h>

namespace {
CoreAudioEnvironment session;
const char* directory;
const char* key;
unsigned registrations, latency_requests, non_null_frames, null_frames;
unsigned min_latency;
bool output_frame;

void probe_log(retro_log_level, const char* format, ...)
{
    std::va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
}

bool environment(unsigned command, void* data)
{
    switch (command) {
    case RETRO_ENVIRONMENT_SET_MESSAGE:
        std::fprintf(stderr, "%s\n", static_cast<retro_message*>(data)->msg);
        return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        static_cast<retro_log_callback*>(data)->log = probe_log;
        return true;
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        *static_cast<bool*>(data) = true;
        return true;
    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
        return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        *static_cast<const char**>(data) = directory;
        return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
        *static_cast<bool*>(data) = false;
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        auto& variable = *static_cast<retro_variable*>(data);
        variable.value = !std::strcmp(variable.key, key) ? "auto" : nullptr;
        return variable.value != nullptr;
    }
    case RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK:
        if (data)
            ++registrations;
        return session.set_status(static_cast<const retro_audio_buffer_status_callback*>(data));
    case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY:
        assert(session.accepts_latency() && data);
        min_latency = *static_cast<unsigned*>(data);
        assert(min_latency <= rr::maximum_audio_latency_ms);
        ++latency_requests;
        return true;
    default:
        return false;
    }
}

template <typename Symbol>
Symbol load(void* handle, const char* name)
{
    auto symbol = reinterpret_cast<Symbol>(dlsym(handle, name));
    if (!symbol)
        std::fprintf(stderr, "%s\n", dlerror());
    assert(symbol);
    return symbol;
}
}

int main(int argc, char** argv)
{
    assert(argc == 5);
    directory = argv[3];
    key = argv[4];
    auto* handle = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::fprintf(stderr, "%s\n", dlerror());
        return 2;
    }
    session.open(true);
    load<decltype(&retro_set_environment)>(handle, "retro_set_environment")(environment);
    load<decltype(&retro_set_audio_sample)>(handle, "retro_set_audio_sample")(
        [](int16_t, int16_t) {});
    load<decltype(&retro_set_audio_sample_batch)>(handle, "retro_set_audio_sample_batch")(
        [](const int16_t*, size_t frames) { return frames; });
    load<decltype(&retro_set_input_poll)>(handle, "retro_set_input_poll")([] {});
    load<decltype(&retro_set_input_state)>(handle, "retro_set_input_state")(
        [](unsigned, unsigned, unsigned, unsigned) -> int16_t { return 0; });
    load<decltype(&retro_set_video_refresh)>(handle, "retro_set_video_refresh")(
        [](const void* frame, unsigned, unsigned, size_t) {
            output_frame = true;
            if (frame) ++non_null_frames;
            else ++null_frames;
        });
    load<decltype(&retro_init)>(handle, "retro_init")();
    FILE* input = std::fopen(argv[2], "rb");
    assert(input);
    static unsigned char rom[262144];
    const auto size = std::fread(rom, 1, sizeof(rom), input);
    std::fclose(input);
    retro_system_info info{};
    load<decltype(&retro_get_system_info)>(handle, "retro_get_system_info")(&info);
    std::fprintf(stderr, "%s need_fullpath=%d input_bytes=%zu\n", info.library_name, info.need_fullpath, size);
    retro_game_info game{argv[2], info.need_fullpath ? nullptr : rom,
                         info.need_fullpath ? 0 : size, nullptr};
    assert(load<decltype(&retro_load_game)>(handle, "retro_load_game")(&game));
    const auto run = load<decltype(&retro_run)>(handle, "retro_run");
    for (unsigned phase = 0; phase < 2; ++phase) {
        non_null_frames = null_frames = 0;
        unsigned no_callback = 0;
        for (unsigned frame = 0; frame < 60; ++frame) {
            output_frame = false;
            session.report(true, phase ? 0 : 100, phase != 0);
            session.run(run);
            no_callback += !output_frame;
        }
        std::printf("phase=%s non-null=%u null=%u absent=%u\n",
                    phase ? "low" : "full", non_null_frames, null_frames, no_callback);
    }
    assert(registrations && latency_requests && min_latency);
    std::printf("registrations=%u latency-requests=%u last=%u ms\n",
                registrations, latency_requests, min_latency);
    session.open(false);
    load<decltype(&retro_unload_game)>(handle, "retro_unload_game")();
    load<decltype(&retro_deinit)>(handle, "retro_deinit")();
    dlclose(handle);
}
