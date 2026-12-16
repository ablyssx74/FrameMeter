// The Vitruvian build of the window's sources of figures (included by framemeter.cpp): the graphics card from NVIDIA's
// management library (NVML), the programs showing frames from /dev/shm, their load from /proc. Everything is Linux here: a
// game under Wine is a Linux process, and its team id is its process id.
#ifndef FRAMEMETER_VITRUVIAN_SAMPLER_H
#define FRAMEMETER_VITRUVIAN_SAMPLER_H

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>

// The graphics card, read only: libnvidia-ml.so.1 when it is there (the NVIDIA driver's own library), else the lines show "-".
class Gpu {
public:
	Gpu()
		:
		fLoad(NULL),
		fMemory(NULL),
		fDevice(NULL)
	{
		void* library = dlopen("libnvidia-ml.so.1", RTLD_NOW);
		if (library == NULL)
			return;
		int (*init)() = (int (*)())dlsym(library, "nvmlInit_v2");
		int (*handle)(unsigned, void**) = (int (*)(unsigned, void**))dlsym(library, "nvmlDeviceGetHandleByIndex_v2");
		fLoad = (int (*)(void*, Utilization*))dlsym(library, "nvmlDeviceGetUtilizationRates");
		fMemory = (int (*)(void*, MemoryInfo*))dlsym(library, "nvmlDeviceGetMemoryInfo");
		if (init == NULL || handle == NULL || init() != 0 || handle(0, &fDevice) != 0)
			fDevice = NULL;
	}

	// percent, -1 unknown
	float Load()
	{
		Utilization util;
		if (fDevice == NULL || fLoad == NULL || fLoad(fDevice, &util) != 0)
			return -1;
		return util.gpu;
	}

	void Memory(float& used, float& total)
	{
		used = total = -1;
		MemoryInfo info;
		if (fDevice == NULL || fMemory == NULL || fMemory(fDevice, &info) != 0)
			return;
		total = info.total / 1073741824.0;
		used = info.used / 1073741824.0;
	}

private:
	struct Utilization { unsigned gpu, memory; };
	struct MemoryInfo { unsigned long long total, free, used; };

	int (*fLoad)(void*, Utilization*);
	int (*fMemory)(void*, MemoryInfo*);
	void* fDevice;
};


class Sampler {
public:
	Sampler()
		:
		fPid(-1),
		fShared(NULL),
		fLastTime(0),
		fSearched(0),
		fTicks(0),
		fGpuLoad(-1),
		fVramUsed(-1),
		fVramTotal(-1),
		fMemory(0)
	{
	}

	void Sample(Stats& s)
	{
		memset(&s, 0, sizeof(s));
		int64_t now = fm_now();
		if (fTicks % 2 == 0) {
			fGpuLoad = fGpu.Load();
			fGpu.Memory(fVramUsed, fVramTotal);
		}
		s.gpu = fGpuLoad;
		s.vramUsed = fVramUsed;
		s.vramTotal = fVramTotal;

		if (fShared == NULL || now - fSearched > 3000000 || !_Alive())
			_Find(now);
		fTicks++;
		strlcpy(s.wanted, fWanted.c_str(), sizeof(s.wanted));
		if (fShared == NULL)
			return;

		strlcpy(s.wanted, fWanted.c_str(), sizeof(s.wanted));
		s.game = true;
		strlcpy(s.name, fShared->name, sizeof(s.name));
		s.width = fShared->width;
		s.height = fShared->height;
		s.presentMode = fShared->presentMode;
		_Frames(s, now);
		_Processor(s, now);
		if (fTicks % 4 == 1 || fMemory == 0)
			fMemory = _MemoryOf(fPid);
		s.memory = fMemory;
		_Limit(s);
	}

	// The program to measure, by the name it gives (for a Wine game, the .exe); empty: the largest picture.
	void SetWanted(const char* name)
	{
		fWanted = name;
		if (fShared != NULL)
			munmap((void*)fShared, sizeof(FrameShared));
		fShared = NULL;
		fPid = -1;
		fSearched = 0;
	}

	const std::string& Wanted() const
	{
		return fWanted;
	}

	// The programs that showed a frame in the last two seconds, the newest first.
	void List(std::vector<Program>& programs)
	{
		int64_t now = fm_now();
		DIR* directory = opendir("/dev/shm");
		if (directory == NULL)
			return;
		std::vector<std::pair<int64_t, Program> > found;
		while (struct dirent* entry = readdir(directory)) {
			if (strncmp(entry->d_name, FM_SHM_PREFIX, strlen(FM_SHM_PREFIX)) != 0)
				continue;
			const FrameShared* shared = _Map(entry->d_name);
			if (shared == NULL)
				continue;
			int64_t newest = _Newest(shared);
			if (shared->magic == FM_MAGIC && shared->version == FM_VERSION && shared->pid > 0
					&& kill(shared->pid, 0) == 0 && now - newest < 2000000) {
				Program program;
				memset(&program, 0, sizeof(program));
				strlcpy(program.name, shared->name, sizeof(program.name));
				program.pid = shared->pid;
				program.width = shared->width;
				program.height = shared->height;
				// frames of the last second
				uint64_t count = __atomic_load_n(&shared->count, __ATOMIC_ACQUIRE);
				int frames = 0;
				for (uint64_t i = count; i > 0 && count - i < FM_RING; i--) {
					if (now - shared->times[(i - 1) % FM_RING] > 1000000)
						break;
					frames++;
				}
				program.fps = frames;
				found.push_back(std::make_pair(newest, program));
			}
			munmap((void*)shared, sizeof(FrameShared));
		}
		closedir(directory);
		std::sort(found.begin(), found.end(),
			[](const std::pair<int64_t, Program>& a, const std::pair<int64_t, Program>& b) { return a.first > b.first; });
		for (size_t i = 0; i < found.size(); i++)
			programs.push_back(found[i].second);
	}

private:
	bool _Alive()
	{
		return fPid > 0 && kill(fPid, 0) == 0;
	}

	static int64_t _Newest(const FrameShared* shared)
	{
		uint64_t count = __atomic_load_n(&shared->count, __ATOMIC_ACQUIRE);
		return count > 0 ? shared->times[(count - 1) % FM_RING] : 0;
	}

	static const FrameShared* _Map(const char* name)
	{
		int file = open((std::string("/dev/shm/") + name).c_str(), O_RDONLY);
		if (file < 0)
			return NULL;
		struct stat status;
		const FrameShared* shared = NULL;
		if (fstat(file, &status) == 0 && (size_t)status.st_size >= sizeof(FrameShared)) {
			void* address = mmap(NULL, sizeof(FrameShared), PROT_READ, MAP_SHARED, file, 0);
			if (address != MAP_FAILED)
				shared = (const FrameShared*)address;
		}
		close(file);
		return shared;
	}

	// Of the programs that showed a frame in the last two seconds, the one with
	// the largest picture; otherwise the one that showed a frame last.
	void _Find(int64_t now)
	{
		fSearched = now;
		std::string best;
		int bestPid = -1;
		int64_t bestTime = 0;
		uint64_t bestSize = 0;

		DIR* directory = opendir("/dev/shm");
		if (directory != NULL) {
			while (struct dirent* entry = readdir(directory)) {
				if (strncmp(entry->d_name, FM_SHM_PREFIX, strlen(FM_SHM_PREFIX)) != 0)
					continue;
				const FrameShared* shared = _Map(entry->d_name);
				if (shared == NULL)
					continue;
				if (shared->magic == FM_MAGIC && shared->version == FM_VERSION && shared->pid > 0
						&& kill(shared->pid, 0) == 0
						&& (fWanted.empty() || strncmp(shared->name, fWanted.c_str(), sizeof(shared->name)) == 0)) {
					int64_t newest = _Newest(shared);
					// (a chosen program counts by its newest frame, whatever its size)
					uint64_t size = now - newest < 2000000 && fWanted.empty()
						? (uint64_t)shared->width * shared->height : 0;
					if (size > bestSize || (size == bestSize && newest > bestTime)) {
						bestSize = size;
						bestTime = newest;
						best = entry->d_name;
						bestPid = shared->pid;
					}
				}
				munmap((void*)shared, sizeof(FrameShared));
			}
			closedir(directory);
		}

		if (bestPid == fPid && fShared != NULL)
			return;
		if (fShared != NULL)
			munmap((void*)fShared, sizeof(FrameShared));
		fShared = NULL;
		fPid = bestPid;
		fThreads.clear();
		fLastTime = 0;
		fMemory = 0;
		if (bestPid < 0)
			return;
		fShared = _Map(best.c_str());
		fTicks = 1;
	}

	void _Frames(Stats& s, int64_t now)
	{
		uint64_t count = __atomic_load_n(&fShared->count, __ATOMIC_ACQUIRE);
		std::vector<int64_t> lengths;	// of the last 10 seconds
		int64_t recentSum = 0;
		int recent = 0;
		uint64_t oldest = count > FM_RING - 1 ? count - (FM_RING - 1) : 0;
		for (uint64_t i = count; i > oldest + 1; i--) {
			int64_t end = fShared->times[(i - 1) % FM_RING];
			int64_t length = end - fShared->times[(i - 2) % FM_RING];
			if (now - end > 10000000)
				break;
			lengths.push_back(length);
			if (now - end <= 1000000) {
				recentSum += length;
				recent++;
			}
		}
		if (recent > 0 && recentSum > 0) {
			s.frameMs = recentSum / 1000.0 / recent;
			s.fps = 1000.0 / s.frameMs;
		}
		if (lengths.size() >= 20) {
			std::sort(lengths.begin(), lengths.end(), std::greater<int64_t>());
			size_t slow = std::max((size_t)1, lengths.size() / 100);
			double sum = 0;
			for (size_t i = 0; i < slow; i++)
				sum += lengths[i];
			s.lowFps = 1000000.0 * slow / sum;
		}
	}

	// The processor time of each thread of the program, from /proc/<pid>/task/<tid>/stat (clock ticks).
	void _Processor(Stats& s, int64_t now)
	{
		std::map<int, int64_t> threads;
		const double ticks = sysconf(_SC_CLK_TCK);
		char path[64];
		snprintf(path, sizeof(path), "/proc/%d/task", fPid);
		DIR* directory = opendir(path);
		double sum = 0, busiest = 0;
		if (directory != NULL) {
			while (struct dirent* entry = readdir(directory)) {
				int tid = atoi(entry->d_name);
				if (tid <= 0)
					continue;
				snprintf(path, sizeof(path), "/proc/%d/task/%d/stat", fPid, tid);
				FILE* file = fopen(path, "r");
				if (file == NULL)
					continue;
				char text[1024];
				size_t got = fread(text, 1, sizeof(text) - 1, file);
				fclose(file);
				text[got] = 0;
				// (the name in brackets may hold spaces: the fields count from the last bracket)
				const char* rest = strrchr(text, ')');
				unsigned long user = 0, kernel = 0;
				if (rest == NULL || sscanf(rest + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu",
						&user, &kernel) != 2)
					continue;
				int64_t used = (int64_t)((user + kernel) * 1000000.0 / ticks);
				threads[tid] = used;
				std::map<int, int64_t>::iterator before = fThreads.find(tid);
				if (before != fThreads.end() && fLastTime > 0) {
					double share = double(used - before->second) / (now - fLastTime);
					sum += share;
					busiest = std::max(busiest, share);
				}
			}
			closedir(directory);
		}
		fThreads.swap(threads);
		fLastTime = now;
		s.cores = sum;
		s.busiest = busiest * 100;
	}

	// The memory the program has in RAM, from /proc/<pid>/statm.
	static float _MemoryOf(int pid)
	{
		char path[64];
		snprintf(path, sizeof(path), "/proc/%d/statm", pid);
		FILE* file = fopen(path, "r");
		if (file == NULL)
			return 0;
		unsigned long size = 0, resident = 0;
		if (fscanf(file, "%lu %lu", &size, &resident) != 2)
			resident = 0;
		fclose(file);
		return resident * (double)sysconf(_SC_PAGESIZE) / (1024.0 * 1024 * 1024);
	}

	// A guess from the two loads; says so when neither stands out.
	void _Limit(Stats& s)
	{
		const char* limit = "unclear";
		if (s.fps == 0)
			limit = "no frames";
		else if (s.gpu >= 90)
			limit = "GPU";
		else if (s.busiest >= 85)
			limit = "CPU (one thread)";
		else if (s.presentMode >= 2 && s.fps > 50 && s.fps < 62)
			limit = "V-sync";
		strlcpy(s.limit, limit, sizeof(s.limit));
	}

	Gpu fGpu;
	int fPid;
	const FrameShared* fShared;
	std::map<int, int64_t> fThreads;
	int64_t fLastTime;
	int64_t fSearched;
	int fTicks;
	std::string fWanted;
	float fGpuLoad, fVramUsed, fVramTotal, fMemory;
};

#endif
