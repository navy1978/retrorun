# RetroRun

<p align="center">
  <img src="assets/retrorun.png" alt="RetroRun logo" width="240">
</p>

RetroRun is a lightweight libretro frontend for Linux handhelds and macOS.
It supports software and OpenGL/OpenGL ES cores, save states, an on-screen
menu, RetroAchievements and screen decorations.

## Version 3.2.6

- Fix threaded N64 input, shutdown and ARM64 core compatibility.
- Correct portrait viewports and keep screenshots and state previews upright.
- Improve DOSBox Pure startup, stock PCSX compatibility and OSD themes.

See [changelog.txt](changelog.txt) for release history.

## Backends

| Target | Backend | Output |
| --- | --- | --- |
| Supported Linux handhelds | Native GO2/DRM | `retrorun` |
| Linux handhelds and desktops | SDL2 + OpenGL ES | `retrorun-sdl2` |
| macOS | SDL2 + Desktop OpenGL | `retrorun` |

The native backend supports Anbernic RG351M, RG351P, RG351V, RG351MP,
RG552, RG503, RG353M, RG353V and RG ARC-D, plus Miniloong Pocket 1.
SDL2 compatibility depends on the device and distribution.

### Experimental Vulkan on Linux

Build with `make linux-go2 VULKAN=1` or `make linux-sdl2 VULKAN=1`.
Install Vulkan headers at build time and a compatible loader and driver on
the target. Set `RR_ENABLE_VULKAN=1` to prefer Vulkan. On GO2,
`RR_VULKAN_DMABUF=2` enables the optional two-buffer DMA-BUF path.
Add `RR_VULKAN_COMPOSITOR=1` to test sampling the core's RGBA or BGRA
texture directly into the DMA-BUF. The native presenter still handles
display rotation and overlays. The regular copy path remains available.

For Flycast on GO2, use **Video → Renderer (restart)** to select Vulkan for
the next launch. OpenGL is the default. The equivalent configuration is
`retrorun_video_renderer = vulkan`. This requires a Vulkan-enabled Flycast
core and a compatible loader and driver.

For PPSSPP testing, use `ppsspp_frame_duplication = disabled`. This improves
audio continuity in some 30 FPS games. Higher-rate titles can still run
below full speed on low-end hardware.

## Documentation

- [Building](doc/BUILDING.md): dependencies, GO2, SDL2, hybrid and macOS builds.
- [Running](doc/RUNNING.md): launch options, cores and Flycast game profiles.
- [ZIP game content](docs/zip-content.md): temporary extraction, memory use and archive limitations.
- [Configuration](doc/CONFIGURATION.md): config files and frontend settings.
- [Core options](doc/CORE_OPTIONS.md): libretro configuration examples.
- [Controls and button remapping](doc/CONTROLS.md): keyboard, shortcuts and custom mappings.
- [Features and menu](doc/FEATURES.md): frontend functions and on-screen interface.
- [Audio and benchmarking](doc/AUDIO.md): providers, buffering and test settings.
- [RetroAchievements](doc/RETROACHIEVEMENTS.md): login and achievement settings.
- [Screen decorations](doc/DECORATIONS.md): bezels, viewports and downloads.
- [UnofficialOS on RG353M](doc/UNOFFICIALOS_RG353M.md): integration and tested hardware.
- [Porting](PORTING.md): backend API, source layout and current limitations.
- [Credits](doc/CREDITS.md): contributors, libraries and artwork attribution.

### OSD themes

Classic remains the default OSD. Set `retrorun_osd_theme = retrorun` for the
optional RetroRun OS palette. See [OSD theme configuration and renderer notes](docs/osd-themes.md).
