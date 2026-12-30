#pragma once

/*
retrorun - libretro frontend for Anbernic Devices
Copyright (C) 2020  OtherCrashOverride
Copyright (C) 2021-present  navy1978

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
*/

#include <stdint.h>
#include "platform.h"
#include <stdlib.h>


extern uint32_t color_format;
extern bool isOpenGL;
extern int GLContextMajor;
extern int GLContextMinor;
extern int hasStencil;




bool video_show_startup_loading();
void video_stop_startup_loading();
void video_configure(struct retro_game_geometry* geom);
void video_prepare_core_unload();
void video_synchronize();
bool video_reconfigure_base_geometry(const struct retro_game_geometry* geom);
bool video_reconfigure_geometry(const struct retro_game_geometry* geom);
void video_deinit();
rr_surface_t* videoGameSurface();
void resetCredisPosition();
uintptr_t core_video_get_current_framebuffer();
void core_video_refresh(const void * data, unsigned width, unsigned height, size_t pitch);
void prepareScreen(int width, int height, bool apply_pixel_perfect = true);
bool drawNonOpenGL(const void* data, unsigned width, unsigned height, size_t pitch,
                   rr_surface_t* target=nullptr,bool effects=true);
// Owned raw software frame for clean SaveState previews; no persistent cache.
rr_surface_t* video_capture_software_frame();
void fastForwardVideoStats(uint64_t* callbacks, uint64_t* presented, uint64_t* dropped,
                           uint64_t* callback_time_us = nullptr);

extern int gs_w, gs_h;
extern int x, y, w, h;
extern bool isWideScreen;
