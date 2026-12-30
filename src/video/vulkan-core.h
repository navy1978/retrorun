#pragma once

#ifdef RR_VULKAN
#include "libretro_vulkan.h"

namespace rr::vulkan {
bool available();
bool requested();
unsigned dmaMode();
bool environment(unsigned command, void* data);
struct DmaTarget {
    int fd;
    size_t allocation;
    unsigned stride;
};
void start(const DmaTarget* targets = nullptr, unsigned count = 0);
int dmaFrameIndex();
void detachDmaTarget();
bool dmaActive();
void stop();
void release();
bool active();
const void* frame(const void* data, unsigned& width, unsigned& height, size_t& pitch,
                  bool allowDma = true);
}
#endif
