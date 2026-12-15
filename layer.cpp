// Vulkan layer for FrameMeter: notes the time of every present in a shared area.
// It looks at nothing else the program does.
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>
#ifdef FM_VITRUVIAN
// Loaded into Linux programs: no Haiku headers, no areas (see shared_linux.h).
#include <fcntl.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
typedef int64_t bigtime_t;
typedef uint32_t uint32;
typedef uint64_t uint64;
#define system_time fm_now
#else
#include <image.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <map>
#include <mutex>

#include "shared.h"

struct Instance {
	PFN_vkGetInstanceProcAddr getProc;
	PFN_vkDestroyInstance destroy;
};

struct Device {
	PFN_vkGetDeviceProcAddr getProc;
	PFN_vkDestroyDevice destroy;
	PFN_vkCreateSwapchainKHR createSwapchain;
	PFN_vkQueuePresentKHR present;
};

static std::mutex sLock;
static std::map<void*, Instance> sInstances;
static std::map<void*, Device> sDevices;
static char sName[64];
static uint32 sWidth, sHeight, sMode;
static FrameShared* sShared;
#ifdef FM_VITRUVIAN
static int sAreaTeam = -1;
static char sShmName[64];
#else
static area_id sArea = -1;
static team_id sAreaTeam = -1;
#endif


// Dispatchable handles of one instance or device start with the same pointer.
static void*
Key(const void* handle)
{
	return *(void* const*)handle;
}


static Device
FindDevice(const void* handle)
{
	std::lock_guard<std::mutex> lock(sLock);
	return sDevices[Key(handle)];
}


// The file name of the program this layer is loaded in.
static const char*
ProgramName()
{
	static char name[64];
#ifdef FM_VITRUVIAN
	// (Wine names its process after the Windows program, which /proc/self/exe would not)
	FILE* comm = fopen("/proc/self/comm", "r");
	if (comm != NULL) {
		if (fgets(name, sizeof(name), comm) != NULL)
			name[strcspn(name, "\n")] = 0;
		fclose(comm);
	}
#else
	int32 cookie = 0;
	image_info image;
	while (get_next_image_info(B_CURRENT_TEAM, &cookie, &image) == B_OK) {
		if (image.type != B_APP_IMAGE)
			continue;
		const char* leaf = strrchr(image.name, '/');
		strlcpy(name, leaf != NULL ? leaf + 1 : image.name, sizeof(name));
		break;
	}
#endif
	return name;
}


// The desktop's own programs draw with OpenGL, which presents through Vulkan
// too; they are not what the window is for.
static bool
IsDesktop()
{
	static const char* const kDesktop[] = { "hdesktop", "Deskbar", "Tracker", "app_server", "janus", "Xvitr", "FrameMeter" };
	const char* program = ProgramName();
	for (size_t i = 0; i < sizeof(kDesktop) / sizeof(kDesktop[0]); i++) {
		if (strcasecmp(program, kDesktop[i]) == 0)
			return true;
	}
	return false;
}


static bool
IsText(const char* string)
{
	for (const char* c = string; *c != 0; c++) {
		if ((unsigned char)*c < 0x20 || (unsigned char)*c >= 0x7f)
			return false;
	}
	return string[0] != 0;
}


// Called with sLock held. The area is made at the first present, so that
// programs which only create a device never show up in the window.
static void
Publish()
{
	static bool desktop = IsDesktop();
	if (desktop)
		return;
#ifdef FM_VITRUVIAN
	const int pid = getpid();
	if (sShared != NULL && sAreaTeam == pid)
		return;
	snprintf(sShmName, sizeof(sShmName), "/" FM_SHM_PREFIX "%d", pid);
	int file = shm_open(sShmName, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (file < 0) {
		sShared = NULL;
		return;
	}
	if (ftruncate(file, sizeof(FrameShared)) != 0) {
		close(file);
		sShared = NULL;
		return;
	}
	void* address = mmap(NULL, sizeof(FrameShared), PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
	close(file);
	if (address == MAP_FAILED) {
		sShared = NULL;
		return;
	}
	sAreaTeam = pid;
	sShared = (FrameShared*)address;
	memset(sShared, 0, sizeof(FrameShared));
	sShared->pid = pid;
	atexit([]() { shm_unlink(sShmName); });
#else
	thread_info thread;
	if (get_thread_info(find_thread(NULL), &thread) != B_OK)
		return;
	if (sShared != NULL && sAreaTeam == thread.team)
		return;

	void* address;
	size_t size = (sizeof(FrameShared) + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
	sArea = create_area(FM_AREA_NAME, &address, B_ANY_ADDRESS, size, B_NO_LOCK,
		B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
	if (sArea < 0) {
		sShared = NULL;
		return;
	}
	sAreaTeam = thread.team;
	sShared = (FrameShared*)address;
	memset(sShared, 0, sizeof(FrameShared));
#endif
	// OpenGL on Haiku gives no usable application name
	strlcpy(sShared->name, IsText(sName) ? sName : ProgramName(), sizeof(sShared->name));
	sShared->version = FM_VERSION;
	sShared->magic = FM_MAGIC;
}


// The present mode the screen really gets: Wine on Haiku can be told to pace
// the frames, or not, whatever the program asks for.
static uint32
Effective(uint32 mode)
{
	const char* wine = getenv("WINE_HAIKU_VK_VSYNC");
	// (Vitruvian: Wine's Linux driver has no such switch, so the program's own mode counts)
	if (wine != NULL && strcmp(wine, "0") == 0)
		return VK_PRESENT_MODE_IMMEDIATE_KHR;
	if (wine != NULL && strcmp(wine, "1") == 0)
		return VK_PRESENT_MODE_FIFO_KHR;
	return mode;
}


static VKAPI_ATTR VkResult VKAPI_CALL
QueuePresent(VkQueue queue, const VkPresentInfoKHR* info)
{
	bigtime_t now = system_time();
	PFN_vkQueuePresentKHR next;
	{
		std::lock_guard<std::mutex> lock(sLock);
		next = sDevices[Key(queue)].present;
		Publish();
		// a program can change the mode with a present, without a new swapchain
		for (const VkBaseInStructure* chain = (const VkBaseInStructure*)info->pNext;
				chain != NULL; chain = chain->pNext) {
			if (chain->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_EXT) {
				const VkSwapchainPresentModeInfoEXT* modes
					= (const VkSwapchainPresentModeInfoEXT*)chain;
				if (modes->swapchainCount > 0)
					sMode = modes->pPresentModes[0];
			}
		}
		if (sShared != NULL) {
			sShared->width = sWidth;
			sShared->height = sHeight;
			sShared->presentMode = Effective(sMode);
			uint64 count = sShared->count;
			sShared->times[count % FM_RING] = now;
			__atomic_store_n(&sShared->count, count + 1, __ATOMIC_RELEASE);
		}
	}
	return next(queue, info);
}


static VKAPI_ATTR VkResult VKAPI_CALL
CreateSwapchain(VkDevice device, const VkSwapchainCreateInfoKHR* info,
	const VkAllocationCallbacks* allocator, VkSwapchainKHR* swapchain)
{
	VkResult result = FindDevice(device).createSwapchain(device, info, allocator, swapchain);
	if (result == VK_SUCCESS) {
		std::lock_guard<std::mutex> lock(sLock);
		sWidth = info->imageExtent.width;
		sHeight = info->imageExtent.height;
		sMode = info->presentMode;
	}
	return result;
}


static VKAPI_ATTR VkResult VKAPI_CALL
CreateInstance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks* allocator,
	VkInstance* instance)
{
	VkLayerInstanceCreateInfo* chain = (VkLayerInstanceCreateInfo*)info->pNext;
	while (chain != NULL && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO
			&& chain->function == VK_LAYER_LINK_INFO))
		chain = (VkLayerInstanceCreateInfo*)chain->pNext;
	if (chain == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	PFN_vkGetInstanceProcAddr getProc = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
	chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
	PFN_vkCreateInstance create = (PFN_vkCreateInstance)getProc(NULL, "vkCreateInstance");
	VkResult result = create(info, allocator, instance);
	if (result != VK_SUCCESS)
		return result;

	std::lock_guard<std::mutex> lock(sLock);
	Instance& entry = sInstances[Key(*instance)];
	entry.getProc = getProc;
	entry.destroy = (PFN_vkDestroyInstance)getProc(*instance, "vkDestroyInstance");
	if (info->pApplicationInfo != NULL && info->pApplicationInfo->pApplicationName != NULL)
		strlcpy(sName, info->pApplicationInfo->pApplicationName, sizeof(sName));
	return result;
}


static VKAPI_ATTR void VKAPI_CALL
DestroyInstance(VkInstance instance, const VkAllocationCallbacks* allocator)
{
	if (instance == VK_NULL_HANDLE)
		return;
	PFN_vkDestroyInstance next;
	{
		std::lock_guard<std::mutex> lock(sLock);
		next = sInstances[Key(instance)].destroy;
		sInstances.erase(Key(instance));
	}
	next(instance, allocator);
}


static VKAPI_ATTR VkResult VKAPI_CALL
CreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
	const VkAllocationCallbacks* allocator, VkDevice* device)
{
	VkLayerDeviceCreateInfo* chain = (VkLayerDeviceCreateInfo*)info->pNext;
	while (chain != NULL && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO
			&& chain->function == VK_LAYER_LINK_INFO))
		chain = (VkLayerDeviceCreateInfo*)chain->pNext;
	if (chain == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	PFN_vkGetInstanceProcAddr getInstanceProc = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
	PFN_vkGetDeviceProcAddr getProc = chain->u.pLayerInfo->pfnNextGetDeviceProcAddr;
	chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
	PFN_vkCreateDevice create = (PFN_vkCreateDevice)getInstanceProc(NULL, "vkCreateDevice");
	VkResult result = create(physical, info, allocator, device);
	if (result != VK_SUCCESS)
		return result;

	Device entry;
	entry.getProc = getProc;
	entry.destroy = (PFN_vkDestroyDevice)getProc(*device, "vkDestroyDevice");
	entry.createSwapchain = (PFN_vkCreateSwapchainKHR)getProc(*device, "vkCreateSwapchainKHR");
	entry.present = (PFN_vkQueuePresentKHR)getProc(*device, "vkQueuePresentKHR");
	std::lock_guard<std::mutex> lock(sLock);
	sDevices[Key(*device)] = entry;
	return result;
}


static VKAPI_ATTR void VKAPI_CALL
DestroyDevice(VkDevice device, const VkAllocationCallbacks* allocator)
{
	if (device == VK_NULL_HANDLE)
		return;
	PFN_vkDestroyDevice next;
	{
		std::lock_guard<std::mutex> lock(sLock);
		next = sDevices[Key(device)].destroy;
		sDevices.erase(Key(device));
	}
	next(device, allocator);
}


#define HOOK(vulkanName, function) \
	if (strcmp(name, vulkanName) == 0) return (PFN_vkVoidFunction)function;

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
GetDeviceProc(VkDevice device, const char* name)
{
	HOOK("vkGetDeviceProcAddr", GetDeviceProc)
	PFN_vkVoidFunction next = FindDevice(device).getProc(device, name);
	if (next == NULL)
		return NULL;
	HOOK("vkDestroyDevice", DestroyDevice)
	HOOK("vkCreateSwapchainKHR", CreateSwapchain)
	HOOK("vkQueuePresentKHR", QueuePresent)
	return next;
}


static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
GetInstanceProc(VkInstance instance, const char* name)
{
	HOOK("vkGetInstanceProcAddr", GetInstanceProc)
	HOOK("vkGetDeviceProcAddr", GetDeviceProc)
	HOOK("vkCreateInstance", CreateInstance)
	HOOK("vkDestroyInstance", DestroyInstance)
	HOOK("vkCreateDevice", CreateDevice)
	if (instance == VK_NULL_HANDLE)
		return NULL;
	PFN_vkGetInstanceProcAddr next;
	{
		std::lock_guard<std::mutex> lock(sLock);
		next = sInstances[Key(instance)].getProc;
	}
	return next != NULL ? next(instance, name) : NULL;
}


extern "C" __attribute__((visibility("default"))) VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* version)
{
	version->loaderLayerInterfaceVersion = 2;
	version->pfnGetInstanceProcAddr = GetInstanceProc;
	version->pfnGetDeviceProcAddr = GetDeviceProc;
	version->pfnGetPhysicalDeviceProcAddr = NULL;
	return VK_SUCCESS;
}
