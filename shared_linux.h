// The Vitruvian build: what the Vulkan layer publishes for the window. The layer is loaded into Linux programs (Wine games,
// Vulkan programs), which know nothing of Haiku areas, so each one keeps its frame times in a POSIX shared memory file,
// /dev/shm/framemeter-<pid>, and the window reads those. Times are CLOCK_MONOTONIC, in microseconds.
#ifndef FRAMEMETER_SHARED_LINUX_H
#define FRAMEMETER_SHARED_LINUX_H

#include <stdint.h>
#include <time.h>

#define FM_SHM_PREFIX "framemeter-"
#define FM_MAGIC 0x46724d74u	// 'FrMt'
#define FM_VERSION 2
#define FM_RING 8192			// presents kept; 10 seconds up to 800 frames per second

struct FrameShared {
	uint32_t magic;
	uint32_t version;
	char name[64];				// application name given to Vulkan (DXVK: the .exe)
	uint32_t width, height;		// of the newest swapchain
	uint32_t presentMode;		// VkPresentModeKHR
	uint32_t pid;
	uint64_t count;				// presents so far; written after the time of the present
	int64_t times[FM_RING];		// fm_now() of present n at n % FM_RING
};

static inline int64_t
fm_now()
{
	struct timespec spec;
	clock_gettime(CLOCK_MONOTONIC, &spec);
	return (int64_t)spec.tv_sec * 1000000 + spec.tv_nsec / 1000;
}

#endif
