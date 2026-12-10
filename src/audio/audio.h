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

#include <stdlib.h>
#include <stdint.h>
#include "audio_feedback.h"

struct RetrorunAudioQueueSnapshot
{
    uint32_t queued_frames;
    uint32_t capacity_frames;
};

void audio_init(int freq, double fps);
bool audio_reconfigure(int freq, double fps);
void audio_deinit();
bool audio_set_minimum_latency(unsigned ms);
unsigned audio_requested_latency();
rr::AudioFeedback audio_feedback();
void audio_discard_pending();
bool audio_flush();
bool audio_pause();
bool audio_resume();
void core_audio_sample(int16_t left, int16_t right);
size_t core_audio_sample_batch(const int16_t * data, size_t frames);
RetrorunAudioQueueSnapshot audio_queue_snapshot();
void setVolume(int value);
int getVolume();
uint64_t fastForwardAudioFramesDropped();
