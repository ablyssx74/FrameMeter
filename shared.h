// What the Vulkan layer publishes for the window: one area per program that shows frames.
#ifndef FRAMEMETER_SHARED_H
#define FRAMEMETER_SHARED_H

#ifdef FM_VITRUVIAN
#include "shared_linux.h"
#else
#include <OS.h>

#define FM_AREA_NAME "framemeter frames"
#define FM_MAGIC 0x46724d74u	// 'FrMt'
#define FM_VERSION 1
#define FM_RING 8192			// presents kept; 10 seconds up to 800 frames per second

struct FrameShared {
	uint32 magic;
	uint32 version;
	char name[64];				// application name given to Vulkan (DXVK: the .exe)
	uint32 width, height;		// of the newest swapchain
	uint32 presentMode;			// VkPresentModeKHR
	uint64 count;				// presents so far; written after the time of the present
	bigtime_t times[FM_RING];	// system_time() of present n at n % FM_RING
};

#endif	// FM_VITRUVIAN

#endif
