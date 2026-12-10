# RetroRun FE — Phase 1 implementation

## Scope and baseline

The implementation lives in the existing `fix/n64-threaded-input` worktree, based on `3df7cbee19899aa5836f19e7e5e4d8e09ee127ed`. The branch was six commits behind its tracking branch at inspection. Those commits include changes in N64 frame-call handling, VFS for PCSX, portrait rendering, and OSD. This work does not bring them into the local branch.

The [default branch reviewed for the analysis](https://github.com/navy1978/retrorun/tree/4eeeeddcbecdffcee20f16be2fa26bd8eb72cada) and the [RetroRunOS firmware pin](https://github.com/navy1978/retrorun/tree/0ea15c2210913bdc2466ed4901f9d860d72c0834) are separate revisions. The firmware pin predates work such as the local branch's asynchronous input snapshot, core callback shutdown and video lifecycle changes. On the actual branch, the standard audio status, minimum latency and input-mask capability advertisement were absent. The asynchronous input path already decoded mask ID 256. The live path lacked that case. Existing edits to GO2 presentation, video, test fixtures and untracked files were retained. The before-edit tracked patch still reverse-checks cleanly against the resulting worktree.

A1, A2 and I1 capability advertisement are off by default. Launch with `RETRORUN_CORE_AUDIO_FEEDBACK=1` to opt in to all three. No compiler optimization flags, core versions, global frameskip defaults, production image or installed console files changed.

## Implementation and review boundaries

| Area | Modified files and functions | Decision |
|---|---|---|
| A1 registration and callback lifetime | `src/core/core_audio_environment.h` (`CoreAudioEnvironment`); `src/core/core_loader.cpp` (`core_environment`, `core_run_frame`, `core_load`, `core_unload_game`, `core_disable_callbacks`, `core_close`); declaration in `core_loader.h` and both call sites in `src/main.cpp` | Bind the callback to the lifecycle and emulation thread. Null unregisters. Report just before the run, including the state at the audio backend boundary. Close registration before core unload and deinit. A core worker cannot leave a stale callback on the emulation thread. The private Flycast queue method and its call sequence remain separate. |
| A1 playback measurement | `src/audio/audio_feedback.h` (`AudioPlaybackFeedback::publish/read/reset`); `src/audio/audio.cpp` (`audio_feedback`); `src/platform/platform_sdl.cpp` and `src/audio/audio_backend_sdl2.cpp` (queue producer and feedback); `src/go2/audio.cpp` (`playAudio`, `go2_audio_feedback`, flush) | Publish backend queue observations from the existing submitter. The SDL snapshot uses queued device bytes, GO2 uses unprocessed samples with the source offset. A packed atomically replaced sample carries playback state and monotonic sample time. The reader estimates consumption since publication, clamps occupancy to 0–100 against a configured target, and marks low reserve against the backend period or roughly one game frame for GO2. Queue observations exclude FE staging/worker queues and hardware delay beyond the backend's accounting. They are distinct from the existing Flycast snapshot. No additional device query, retry loop or mutex acquisition occurs in the pre-run callback. Paused, muted, fast-forward and unavailable audio report inactive. Flush discards the old observation. |
| A2 standard request | `src/core/core_loader.cpp:core_environment`; `src/audio/audio.cpp` (`audio_set_minimum_latency`, `audio_requested_latency`, `audio_init`, `submit_chunk`, `flush_staging_chunks`); declarations in `audio.h` | Accept 0 through 512 ms inside the emulation thread's `retro_run`; reset on unload and reapply across audio sample-rate reinitialization. Convert milliseconds to stereo sample **frames** with upward rounding. The request is published before returning, so audio submitted subsequently in the same run uses the requested policy. No device reinitialization or worker acknowledgment is required by this implementation. The fixed-slot GO2 queue can use a larger chunk and the existing worker queue admits that chunk without subdividing it into undersized buffers. |
| A2 SDL and GO2 policy | `src/platform/platform_sdl.cpp:rr_audio_submit/rr_audio_flush/rr_audio_pause`; `src/audio/audio_backend_sdl2.cpp:submit/flush/pause`; `src/go2/audio.cpp:playAudio/playback_target/go2_audio_minimum_chunk` | Preserve baseline watermarks and use the larger of the configured and requested prefill. A rise may briefly pause playback to accumulate the requested samples, preserving audio already queued. Drop to default or resume through the existing device, and let queued samples drain. GO2 retains the full-slot fallback. Backpressure and waits already present in submission are not moved into the environment callback. |
| Backend connections | `src/platform/platform.h`, `src/platform/platform_go2.cpp`, `src/go2/audio.h`, `src/audio/audio_backend.h`, `src/audio/audio_backend_go2.cpp`, `src/audio/platform_audio_hybrid.cpp` | Forward snapshot reads, latency publication and minimum chunk sizing through SDL2, native GO2 and both hybrid providers. |
| I1 | `src/core/core_loader.cpp:core_environment`; `src/input/input.cpp:core_input_state_live/publish_async_input/core_input_state`; `src/input/async_input_snapshot.h:joypad_mask` | Use a single live button mapping for individual and mask requests. The mask accumulates all 16 bits without allocation, sign loss or a new poll. Threaded reads use the existing atomic snapshot. Current branch maps live joypad input to port 0 and returns zero where other ports have no mapped controller. The snapshot can represent four independent ports and retains the existing frontend's port behavior. Analog-to-digital and UI capture run through the same mapping. |
| Benchmark | `src/core/core_loader.cpp:core_video_from_libretro/core_run_frame`, `src/diagnostics/benchmark.{h,cpp}`, `src/input/input.cpp:core_input_state`, `src/video/video.cpp:core_video_refresh` | Measure `retro_run` itself. Distinguish non-null valid source submissions, null/invalid source callbacks, existing frontend skip categories, and actual presenter completion events. A non-null submission can still contain the same pixels as the previous frame. Null/duplicates are never reported as confirmed core-side skips. The existing GO2 hardware duplicate early-return no longer inflates the adaptive skip counter. Add joypad query counts and active occupancy/likely-underrun and requested/effective target fields. Backend underrun counters remain distinct from heuristic low-buffer samples. |
| Tests | `tests/Makefile`, `tests/core_audio_environment_test.cpp`, `tests/audio_worker_test.cpp`, `tests/async_input_snapshot_test.cpp`, `tests/benchmark_test.cpp`, optional `tests/audio_backend_phase1_smoke.cpp`, `tests/libretro_phase1_probe.cpp`, `tests/make_libretro_phase1_content.py` | Automated lifecycle, range, active/inactive transition, request reset/reconfiguration, concurrent snapshot, bit 15, every snapshot port and telemetry tests. Optional integration probes use real audio providers with sink drivers and firmware-pinned ARM64 cores with generated content. |

A1 registration/reporting is in the core wrapper and snapshot reads. A2 setters, prefill and GO2 chunk sizing are separately identifiable. The I1 hunks are the capability case, mask mapping/snapshot and joypad instrumentation. For a source rollback, use those boundaries and selectively reverse the phase's hunks. Avoid checking out the entire dirty files. If retaining A1 alone, remove A2's dispatch, setters and queue policy while keeping baseline snapshot targets. Tests and benchmark fields for the removed feature can then be removed independently.

## Experimental configuration

1. Launch the test frontend with `RETRORUN_CORE_AUDIO_FEEDBACK=1` to expose standard audio feedback, minimum latency requests and joypad bitmask support. Omit the variable or set it to `0` for the default capabilities.
2. In a separate test configuration, set one core option. For the firmware PCSX ReARMed pin use `pcsx_rearmed_frameskip_type = auto`. End the shell with `exit` after the benchmark to restore the launcher. For Snes9x2010 use `snes9x_2010_frameskip = auto`. Select **Auto** in the core UI if adjusting from the device. Core options are not changed by the feature itself.
3. For the core-side-only run use `retrorun_adaptive_frameskip = false` and `retrorun_frameskip = 0`. Set the core option to `disabled` and adjust exactly one frontend frameskip setting for a frontend-only control. For feedback overhead alone, compare identical enabled/disabled environment runs with the core option disabled. Repeat each session with the same test state and scene.

## Build and verification

| Check | Result |
|---|---|
| macOS SDL2 build | Passed |
| Native AArch64 Linux SDL2/GLES, GO2/DRM and hybrid builds in VM | Passed |
| RG351MP firmware SDK GO2 release build | Passed with SDK libgbm symbol-table warnings. The isolated compile used SDK GCC for C and G++ for C++. The ELF's shared dependencies resolved against the extracted firmware runtime. |
| Standard macOS tests, ASan/UBSan and TSan | Passed in isolated copies. An initial run lacked the repository Flycast profile fixture and passed after the fixture was copied. The benchmark test was rerun after feeding the new counters. |
| AArch64 SDL dummy and OpenAL Soft null sink tests | Passed, including repeated create/destroy, 192 ms request, queue submit, bounds, flush, pause/resume, reset and cancellation. These do not test physical outputs. |
| Pinned AArch64 Snes9x2010 `421a8d944903` | With a generated LoROM, one status registration and one 128 ms request. 60 calls in each phase. Full-buffer simulation emitted 60 non-null, 0 null; low-buffer simulation emitted 1 non-null, 59 null. |
| Pinned AArch64 PCSX ReARMed `da2cb8ecd17f` | With a generated HLE PS-X EXE, one status registration and one 96 ms request. Full-buffer simulation emitted 1 non-null, 59 null; low-buffer simulation emitted 0 non-null, 60 null. Static EXE does not establish a gameplay cadence or skip speedup. |
| Real RG351MP | Pending. Known device addresses timed out on SSH. No deployment, gameplay performance, input latency or physical audio measurement is claimed. |

The pinned-core probe is a small host using the same lifecycle helper and synthetic buffer reports. It verifies the real cores' protocol negotiation, not the complete emulator runtime or any gain.

## RG351MP build, staging and benchmark commands

On the computer, copy only the build inputs into an isolated ARM64 VM workspace. These are the paths used for the successful build, and the firmware SDK can be overridden with `RR351MP_SDK_BUILD`.

```sh
cd "$HOME/Development/c++/src/retrorun"
rsync -a --exclude='obj*' --exclude='*.o' --exclude='*.d' \
  src deps build Makefile retrorun-vm:rr-phase1-check/
ssh retrorun-vm
cd ~/rr-phase1-check
rr_sdk_build="${RR351MP_SDK_BUILD:-$HOME/retrorun-actions-runner-rc8/_work/retrorun-os/retrorun-os/build.RetroRunOS-RG351MP.aarch64}"
rr_tc="$rr_sdk_build/toolchain/bin/aarch64-libreelec-linux-gnueabi-"
rr_drm=$(find "$rr_sdk_build" -maxdepth 1 -type d -name 'libdrm-*' | head -n 1)
rr_linux=$(find "$rr_sdk_build" -maxdepth 1 -type d -name 'linux-*' | head -n 1)
export PATH="$rr_sdk_build/toolchain/bin:$PATH"
export CPPFLAGS="-I$rr_drm/include/drm -I$rr_linux/include/uapi -I$rr_linux/tools/include"
make -j3 PLATFORM=linux-go2 config=release ARCH= \
  CC="${rr_tc}gcc" CXX="${rr_tc}g++" LD="${rr_tc}g++"
file retrorun
sha256sum retrorun
exit
scp retrorun-vm:rr-phase1-check/retrorun ./retrorun-phase1-rg351mp.tmp
export RG351MP_HOST='replace-with-the-RG351MP-IP'
ssh "root@$RG351MP_HOST" 'tr -d "\000" </proc/device-tree/model; echo'
ssh "root@$RG351MP_HOST" 'mkdir -p /storage/.local/rr-phase1/saves'
scp ./retrorun-phase1-rg351mp.tmp "root@$RG351MP_HOST:/storage/.local/rr-phase1/retrorun"
ssh "root@$RG351MP_HOST"
```

On the RG351MP, make the two disposable configs and confirm the installed core filename. Replace the ROM and BIOS directory values for the test. The commands below run the separate FE from a display session with no other application holding DRM. Use the launcher’s exit-to-shell or stop its frontend service for the test if needed, then restore it. Keep fixture saves isolated. The shell trap below restores the launcher only when it was active before the test.

```sh
rr_dir=/storage/.local/rr-phase1
rr_base=/storage/.config/distribution/configs/retrorun.cfg
rr_core=/usr/lib/libretro/pcsx_rearmed_libretro.so
rr_key=pcsx_rearmed_frameskip_type
rr_rom=/storage/roms/psx/your-test.cue
rr_bios=/storage/roms/bios
chmod 755 "$rr_dir/retrorun"
if systemctl is-active --quiet retrorun-launcher.service; then
  systemctl stop retrorun-launcher.service || exit 1
  trap 'systemctl start retrorun-launcher.service' EXIT
fi
test -r "$rr_base" && test -r "$rr_core" && test -r "$rr_rom" || exit 1
awk -v key="$rr_key" '$0 !~ ("^[[:space:]]*(" key "|retrorun_adaptive_frameskip|retrorun_frameskip)[[:space:]]*=")' \
  "$rr_base" > "$rr_dir/test-base.cfg"
printf '\nretrorun_adaptive_frameskip = false\nretrorun_frameskip = 0\n' >> "$rr_dir/test-base.cfg"
cp "$rr_dir/test-base.cfg" "$rr_dir/no-skip.cfg"
cp "$rr_dir/test-base.cfg" "$rr_dir/core-auto.cfg"
printf '%s = disabled\n' "$rr_key" >> "$rr_dir/no-skip.cfg"
printf '%s = auto\n' "$rr_key" >> "$rr_dir/core-auto.cfg"
mkdir -p "$rr_dir/saves"
RETRORUN_CORE_AUDIO_FEEDBACK=0 "$rr_dir/retrorun" -c "$rr_dir/no-skip.cfg" \
  -s "$rr_dir/saves" -d "$rr_bios" --benchmark 120 --benchmark-warmup 20 \
  --benchmark-json "$rr_dir/pcsx-baseline.json" "$rr_core" "$rr_rom"
RETRORUN_CORE_AUDIO_FEEDBACK=1 "$rr_dir/retrorun" -c "$rr_dir/core-auto.cfg" \
  -s "$rr_dir/saves" -d "$rr_bios" --benchmark 120 --benchmark-warmup 20 \
  --benchmark-json "$rr_dir/pcsx-core-auto.json" "$rr_core" "$rr_rom"
```

End the shell with `exit` after the benchmark to restore the launcher. For Snes9x2010 use `/usr/lib/libretro/snes9x2010_libretro.so`, `snes9x_2010_frameskip`, a SNES ROM, and distinct JSON names. Confirm core paths on the installed image. Repeat paired runs, alternating A/B order. Use the same content, state, backend, refresh, audio configuration and CPU governor. Compare run rate and core p95/p99, non-null submissions, actual presenter events, underruns, occupancy, timing and audiovisual behavior. For a third control, keep Auto disabled and enable one FE skip setting. Test input latency with physical button-to-display timing and check high bit, analog mappings, pause menus, resume, hotkeys and game exit on hardware.

### Rollback

Every run in the procedure uses a separate executable and config. Stop the test process and return to the installed launcher. Set `RETRORUN_CORE_AUDIO_FEEDBACK=0` or omit it, and select the original core options if you changed options in the launcher instead of using the test config. Remove the test directory only after retaining any JSON you want to compare. System binaries, firmware and original configs need no restoration.

## Known limitations and acceptance on hardware

- Occupancy estimates a software playback reservoir. SDL does not expose samples already in the hardware pipeline through the queue API. GO2 extrapolates from its latest source observation, and variable playback pitch and scheduling can introduce estimation error. These are neither total delay nor audio-drop measurements.
- The effective field is the configured playback target, not a measured physical latency. Raising it can cause a one-time buffering interval. Ordinary drop/flush behavior still applies at pause, route change, or FF transitions. GO2 may start below target when the slot count fills or an audio-device limit intervenes. Lowering a target allows old queued audio to drain.
- Requested/audible feedback, regular video pacing, VSYNC/HW rendering, PCSX/VFS interaction on this local branch and physical port/hotkey parity need device smoke tests. RetroAchievements, screenshots and savestate flows were not changed outside existing benchmark presentation accounting, but should be checked in a full device session.
- The PCSX HLE probe spent nearly all time in a static display loop. Its null output demonstrates why null frames must not be used as evidence of core-side skipping.
- No performance conclusions are drawn from synthetic tests or VM throughput. Before enabling A1/A2 by default, require repeatable improvement on representative workloads without worse input latency or pacing.

The experiment includes the existing PCSX-ReARMed VFS compatibility fix from `df9324e`. On RG351V, applying it allowed Sheep Raider to open from the CUE with the Auto configuration. The user saw no clear performance improvement in the PCSX comparison. On Atari Karts with Virtual Jaguar v3.13.1 the user observed about 2 FPS more, with worse perceived cadence and persistently poor audio. No equivalent Snes9x2010 gameplay result was reported.
