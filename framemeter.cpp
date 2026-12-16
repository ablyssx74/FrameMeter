// FrameMeter: a small window with the frame rate and load of the running game.
// "framemeter --print" writes the same numbers to the Terminal instead.
#include <Application.h>
#include <FindDirectory.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <PopUpMenu.h>
#include <Path.h>
#include <Screen.h>
#include <String.h>
#include <View.h>
#include <Window.h>

#ifndef FM_VITRUVIAN
#include <NvRmApi.h>
#include <NvRmDevice.h>

extern "C" {
#include <nvos.h>
#include <class/cl2080.h>
#include <ctrl/ctrl2080/ctrl2080fb.h>
#include <ctrl/ctrl2080/ctrl2080perf.h>
#include <ctrl/ctrl2080/ctrl2080gpumon.h>
}
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <algorithm>
#include <exception>
#include <string>
#include <map>
#include <vector>

#include "shared.h"


static const uint32 kMsgTick = 'tick';
static const uint32 kMsgPick = 'pick';
static const bigtime_t kTick = 500000;


struct Stats {
	bool game;				// a program is showing frames
	char name[64];
	uint32 width, height, presentMode;
	float fps, frameMs, lowFps;	// lowFps: of the slowest 1% of the last 10 seconds
	float gpu;				// percent, -1 unknown
	float vramUsed, vramTotal;	// GB, -1 unknown
	float cores, busiest;	// processor cores in use; busiest thread, percent of one core
	float memory;			// GB
	char limit[32];
	char wanted[64];		// the program the user picked; empty: the window picks (Vitruvian)
};


// A program that is showing frames, for the picker (Vitruvian).
struct Program {
	char name[64];
	int pid;
	uint32 width, height;
	float fps;
};


#ifdef FM_VITRUVIAN
#include "vitruvian_sampler.h"
#else
// The graphics card, asked through Nebula's driver. Read only.
class Gpu {
public:
	Gpu()
		:
		fRm(NULL),
		fDevice(NULL)
	{
		try {
			fRm = new NvRmApi();
			fDevice = new NvRmDevice(*fRm, 0);
		} catch (std::exception& e) {
			fDevice = NULL;
		}
	}

	float Load()
	{
		if (fDevice == NULL)
			return -1;
		static NV2080_CTRL_PERF_GET_GPUMON_PERFMON_UTIL_SAMPLES_V2_PARAMS util;
		try {
			memset(&util, 0, sizeof(util));
			util.type = NV2080_CTRL_GPUMON_SAMPLE_TYPE_PERFMON_UTIL;
			util.bufSize = NV2080_CTRL_PERF_GPUMON_PERFMON_UTIL_BUFFER_SIZE;
			fDevice->Subdevice().Control(NV2080_CTRL_CMD_PERF_GET_GPUMON_PERFMON_UTIL_SAMPLES_V2,
				&util, sizeof(util));
		} catch (std::exception& e) {
			return -1;
		}
		// the average of the samples of the last second
		uint64 newest = 0;
		for (int i = 0; i < NV2080_CTRL_PERF_GPUMON_SAMPLE_COUNT_PERFMON_UTIL; i++)
			newest = std::max(newest, (uint64)util.samples[i].base.timeStamp);
		double sum = 0;
		int count = 0;
		for (int i = 0; i < NV2080_CTRL_PERF_GPUMON_SAMPLE_COUNT_PERFMON_UTIL; i++) {
			uint64 time = util.samples[i].base.timeStamp;
			if (time == 0 || newest - time > 1000000)
				continue;
			sum += util.samples[i].gr.util / 100.0;
			count++;
		}
		return count > 0 ? sum / count : -1;
	}

	void Memory(float& used, float& total)
	{
		used = total = -1;
		if (fDevice == NULL)
			return;
		NV2080_CTRL_FB_GET_INFO_V2_PARAMS info = {};
		info.fbInfoListSize = 2;
		info.fbInfoList[0].index = NV2080_CTRL_FB_INFO_INDEX_HEAP_SIZE;
		info.fbInfoList[1].index = NV2080_CTRL_FB_INFO_INDEX_HEAP_FREE;
		try {
			fDevice->Subdevice().Control(NV2080_CTRL_CMD_FB_GET_INFO_V2, &info, sizeof(info));
		} catch (std::exception& e) {
			return;
		}
		// in KB
		total = info.fbInfoList[0].data / 1048576.0;
		used = total - info.fbInfoList[1].data / 1048576.0;
	}

private:
	NvRmApi* fRm;
	NvRmDevice* fDevice;
};


class Sampler {
public:
	Sampler()
		:
		fTeam(-1),
		fShared(NULL),
		fClone(-1),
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
		bigtime_t now = system_time();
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
		if (fShared == NULL)
			return;

		s.game = true;
		strlcpy(s.name, fShared->name, sizeof(s.name));
		s.width = fShared->width;
		s.height = fShared->height;
		s.presentMode = fShared->presentMode;
		_Frames(s, now);
		_Processor(s, now);
		if (fTicks % 4 == 1 || fMemory == 0)
			fMemory = _MemoryOf(fTeam);
		s.memory = fMemory;
		_Limit(s);
	}

private:
	bool _Alive()
	{
		team_info team;
		return get_team_info(fTeam, &team) == B_OK;
	}

	static bigtime_t _Newest(const FrameShared* shared)
	{
		uint64 count = __atomic_load_n(&shared->count, __ATOMIC_ACQUIRE);
		return count > 0 ? shared->times[(count - 1) % FM_RING] : 0;
	}

	// Of the programs that showed a frame in the last two seconds, the one with
	// the largest picture; otherwise the one that showed a frame last.
	void _Find(bigtime_t now)
	{
		fSearched = now;
		team_id best = -1;
		area_id bestArea = -1;
		bigtime_t bestTime = 0;
		uint64 bestSize = 0;

		int32 teamCookie = 0;
		team_info team;
		while (get_next_team_info(&teamCookie, &team) == B_OK) {
			ssize_t areaCookie = 0;
			area_info area;
			while (get_next_area_info(team.team, &areaCookie, &area) == B_OK) {
				if (strcmp(area.name, FM_AREA_NAME) != 0)
					continue;
				void* address;
				area_id clone = clone_area("framemeter look", &address, B_ANY_ADDRESS,
					B_READ_AREA, area.area);
				if (clone < 0)
					continue;
				const FrameShared* shared = (const FrameShared*)address;
				if (shared->magic == FM_MAGIC && shared->version == FM_VERSION) {
					bigtime_t newest = _Newest(shared);
					uint64 size = now - newest < 2000000
						? (uint64)shared->width * shared->height : 0;
					if (size > bestSize || (size == bestSize && newest > bestTime)) {
						bestSize = size;
						bestTime = newest;
						best = team.team;
						bestArea = area.area;
					}
				}
				delete_area(clone);
			}
		}

		if (best == fTeam && fShared != NULL)
			return;
		if (fClone >= 0)
			delete_area(fClone);
		fClone = -1;
		fShared = NULL;
		fTeam = best;
		fThreads.clear();
		fLastTime = 0;
		fMemory = 0;
		if (best < 0)
			return;
		void* address;
		fClone = clone_area("framemeter view", &address, B_ANY_ADDRESS, B_READ_AREA, bestArea);
		if (fClone >= 0)
			fShared = (const FrameShared*)address;
		fTicks = 1;
	}

	void _Frames(Stats& s, bigtime_t now)
	{
		uint64 count = __atomic_load_n(&fShared->count, __ATOMIC_ACQUIRE);
		std::vector<bigtime_t> lengths;	// of the last 10 seconds
		bigtime_t recentSum = 0;
		int recent = 0;
		uint64 oldest = count > FM_RING - 1 ? count - (FM_RING - 1) : 0;
		for (uint64 i = count; i > oldest + 1; i--) {
			bigtime_t end = fShared->times[(i - 1) % FM_RING];
			bigtime_t length = end - fShared->times[(i - 2) % FM_RING];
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
			std::sort(lengths.begin(), lengths.end(), std::greater<bigtime_t>());
			size_t slow = std::max((size_t)1, lengths.size() / 100);
			double sum = 0;
			for (size_t i = 0; i < slow; i++)
				sum += lengths[i];
			s.lowFps = 1000000.0 * slow / sum;
		}
	}

	void _Processor(Stats& s, bigtime_t now)
	{
		std::map<thread_id, bigtime_t> threads;
		int32 cookie = 0;
		thread_info thread;
		double sum = 0, busiest = 0;
		while (get_next_thread_info(fTeam, &cookie, &thread) == B_OK) {
			bigtime_t used = thread.user_time + thread.kernel_time;
			threads[thread.thread] = used;
			std::map<thread_id, bigtime_t>::iterator before = fThreads.find(thread.thread);
			if (before != fThreads.end() && fLastTime > 0) {
				double share = double(used - before->second) / (now - fLastTime);
				sum += share;
				busiest = std::max(busiest, share);
			}
		}
		fThreads.swap(threads);
		fLastTime = now;
		s.cores = sum;
		s.busiest = busiest * 100;
	}

	static float _MemoryOf(team_id team)
	{
		ssize_t cookie = 0;
		area_info area;
		double sum = 0;
		while (get_next_area_info(team, &cookie, &area) == B_OK)
			sum += area.ram_size;
		return sum / (1024.0 * 1024 * 1024);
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
	team_id fTeam;
	const FrameShared* fShared;
	area_id fClone;
	std::map<thread_id, bigtime_t> fThreads;
	bigtime_t fLastTime;
	bigtime_t fSearched;
	int fTicks;
	float fGpuLoad, fVramUsed, fVramTotal, fMemory;
};
#endif


static void
Format(const Stats& s, BString* lines, int& count)
{
	count = 0;
	BString line;
#ifdef FM_VITRUVIAN
	// the program line: click it, or right-click anywhere, to choose the program
	if (s.wanted[0] != 0)
		line.SetToFormat("[chosen] %s", s.wanted);
	else if (s.game)
		line.SetToFormat("[auto] %s", s.name);
	else
		line = "[auto]";
	lines[count++] = line;
#endif
	if (!s.game) {
		lines[count++] = s.wanted[0] != 0 ? "Waiting for its frames" : "No game showing frames";
		// from the system folder the layer sees no DirectX frames (see README)
#ifdef FM_VITRUVIAN
		if (access("/usr/share/vulkan/implicit_layer.d/framemeter.json", F_OK) != 0)
			lines[count++] = "The Vulkan layer is not installed";
#else
		if (access("/boot/system/add-ons/vulkan/implicit_layer.d/libframemeter.so", F_OK) == 0)
			lines[count++] = "Reinstall for home, not system";
#endif
	} else {
		line.SetToFormat("FPS %.0f   (%.1f ms)", s.fps, s.frameMs);
		lines[count++] = line;
		if (s.lowFps > 0)
			line.SetToFormat("1%% low %.0f", s.lowFps);
		else
			line = "1% low -";
		lines[count++] = line;
	}
	if (s.gpu >= 0)
		line.SetToFormat("GPU %.0f%%", s.gpu);
	else
		line = "GPU -";
	if (s.vramTotal > 0) {
		BString memory;
		memory.SetToFormat("   VRAM %.1f / %.0f GB", s.vramUsed, s.vramTotal);
		line << memory;
	}
	lines[count++] = line;
	if (s.game) {
		line.SetToFormat("CPU %.1f cores, top thread %.0f%%", s.cores, s.busiest);
		lines[count++] = line;
		line.SetToFormat("Memory %.1f GB   %ux%u", s.memory, (unsigned)s.width, (unsigned)s.height);
		lines[count++] = line;
		// 2 and 3 are the two modes that wait for the screen
		lines[count++] = s.presentMode >= 2 ? "V-sync on" : "V-sync off";
		line.SetToFormat("Limit: %s", s.limit);
		lines[count++] = line;
	}
}


class MeterView : public BView {
public:
	MeterView(BRect frame)
		:
		BView(frame, "meter", B_FOLLOW_ALL, B_WILL_DRAW)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
		SetFont(be_fixed_font);
		SetFontSize(be_plain_font->Size());
		memset(&fStats, 0, sizeof(fStats));
	}

	void SetStats(const Stats& stats)
	{
		fStats = stats;
		Invalidate();
	}

	// Drawn in one piece into the window; the content is opaque.
	virtual void Draw(BRect update)
	{
		font_height height;
		GetFontHeight(&height);
		float step = ceilf(height.ascent + height.descent + height.leading) + 1;

		PushState();
		SetLowColor(24, 24, 28);
		FillRect(Bounds(), B_SOLID_LOW);
		BString lines[8];
		int count;
		Format(fStats, lines, count);
		for (int i = 0; i < count; i++) {
			if (fStats.game && strncmp(lines[i].String(), "FPS", 3) == 0)
				SetHighColor(120, 230, 120);
			else
				SetHighColor(220, 220, 220);
			DrawString(lines[i].String(), BPoint(8, 6 + height.ascent + i * step));
		}
		PopState();
	}

	virtual void GetPreferredSize(float* width, float* height)
	{
		font_height fh;
		GetFontHeight(&fh);
		*width = ceilf(StringWidth("CPU 16.0 cores, top thread 100%")) + 16;
#ifdef FM_VITRUVIAN
		// (a long program name is cut off at the edge)
#endif
		#ifdef FM_VITRUVIAN
		*height = (ceilf(fh.ascent + fh.descent + fh.leading) + 1) * 8 + 12;
#else
		*height = (ceilf(fh.ascent + fh.descent + fh.leading) + 1) * 7 + 12;
#endif
	}

	// Drag the window by its content as well as its tab.
	virtual void MouseDown(BPoint where)
	{
#ifdef FM_VITRUVIAN
		uint32 buttons = 0;
		Window()->CurrentMessage()->FindInt32("buttons", (int32*)&buttons);
		font_height height;
		GetFontHeight(&height);
		float step = ceilf(height.ascent + height.descent + height.leading) + 1;
		if ((buttons & B_SECONDARY_MOUSE_BUTTON) != 0 || where.y < 6 + step) {
			Window()->PostMessage(kMsgPick);
			return;
		}
#endif
		fGrab = where;
		fDragging = true;
		SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
	}

	virtual void MouseMoved(BPoint where, uint32 transit, const BMessage* message)
	{
		if (fDragging)
			Window()->MoveBy(where.x - fGrab.x, where.y - fGrab.y);
	}

	virtual void MouseUp(BPoint where)
	{
		fDragging = false;
	}

private:
	Stats fStats;
	BPoint fGrab;
	bool fDragging = false;
};


static BPath
SettingsPath()
{
	BPath path;
	find_directory(B_USER_SETTINGS_DIRECTORY, &path);
	path.Append("FrameMeter_position");
	return path;
}


#ifdef FM_VITRUVIAN
static BPath
ProgramPath()
{
	BPath path;
	find_directory(B_USER_SETTINGS_DIRECTORY, &path);
	path.Append("FrameMeter_program");
	return path;
}
#endif


class MeterWindow : public BWindow {
public:
	MeterWindow()
		:
		BWindow(BRect(20, 40, 300, 160), "FrameMeter", B_TITLED_WINDOW_LOOK,
			B_FLOATING_ALL_WINDOW_FEEL, B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AVOID_FOCUS
				| B_WILL_ACCEPT_FIRST_CLICK, B_ALL_WORKSPACES)
	{
		fView = new MeterView(Bounds());
		AddChild(fView);
		float width, height;
		fView->GetPreferredSize(&width, &height);
		ResizeTo(width, height);

		FILE* file = fopen(SettingsPath().Path(), "r");
		if (file != NULL) {
			float x, y;
			if (fscanf(file, "%f %f", &x, &y) == 2
				&& BScreen().Frame().Contains(BPoint(x, y)))
				MoveTo(x, y);
			fclose(file);
		}
#ifdef FM_VITRUVIAN
		// the program chosen the last time
		FILE* chosen = fopen(ProgramPath().Path(), "r");
		if (chosen != NULL) {
			char name[64];
			if (fgets(name, sizeof(name), chosen) != NULL) {
				name[strcspn(name, "\n")] = 0;
				fSampler.SetWanted(name);
			}
			fclose(chosen);
		}
#endif
		fRunner = new BMessageRunner(BMessenger(this), new BMessage(kMsgTick), kTick);
	}

#ifdef FM_VITRUVIAN
	// A menu of the programs that show frames now, and "Automatic".
	void _ShowPicker()
	{
		std::vector<Program> programs;
		fSampler.List(programs);
		BPopUpMenu* menu = new BPopUpMenu("programs", false, false);
		BMessage* automatic = new BMessage(kMsgPick);
		automatic->AddString("name", "");
		BMenuItem* item = new BMenuItem("Automatic (the largest picture)", automatic);
		item->SetMarked(fSampler.Wanted().empty());
		menu->AddItem(item);
		menu->AddSeparatorItem();
		bool chosenListed = fSampler.Wanted().empty();
		for (size_t i = 0; i < programs.size(); i++) {
			BString label;
			label.SetToFormat("%s   %ux%u   %.0f fps   (%d)", programs[i].name, (unsigned)programs[i].width,
				(unsigned)programs[i].height, programs[i].fps, programs[i].pid);
			BMessage* pick = new BMessage(kMsgPick);
			pick->AddString("name", programs[i].name);
			item = new BMenuItem(label.String(), pick);
			if (!fSampler.Wanted().empty() && fSampler.Wanted() == programs[i].name) {
				item->SetMarked(true);
				chosenListed = true;
			}
			menu->AddItem(item);
		}
		if (!chosenListed) {
			// chosen, but not showing frames at the moment: still marked, so it can be un-chosen
			BString label;
			label.SetToFormat("%s   (not showing frames)", fSampler.Wanted().c_str());
			BMessage* pick = new BMessage(kMsgPick);
			pick->AddString("name", fSampler.Wanted().c_str());
			item = new BMenuItem(label.String(), pick);
			item->SetMarked(true);
			menu->AddItem(item);
		}
		if (programs.empty()) {
			item = new BMenuItem("No program is showing frames", NULL);
			item->SetEnabled(false);
			menu->AddItem(item);
		}
		menu->SetTargetForItems(this);
		BPoint where;
		uint32 buttons;
		fView->GetMouse(&where, &buttons);
		fView->ConvertToScreen(&where);
		menu->Go(where, true, true, true);
	}

	void _Choose(const char* name)
	{
		fSampler.SetWanted(name);
		FILE* file = fopen(ProgramPath().Path(), "w");
		if (file != NULL) {
			fprintf(file, "%s\n", name);
			fclose(file);
		}
	}
#endif

	virtual void MessageReceived(BMessage* message)
	{
#ifdef FM_VITRUVIAN
		if (message->what == kMsgPick) {
			const char* name;
			if (message->FindString("name", &name) == B_OK)
				_Choose(name);
			else
				_ShowPicker();
			return;
		}
#endif
		if (message->what != kMsgTick) {
			BWindow::MessageReceived(message);
			return;
		}
		if (IsMinimized())
			return;
		Stats stats;
		fSampler.Sample(stats);
		fView->SetStats(stats);
	}

	virtual bool QuitRequested()
	{
		FILE* file = fopen(SettingsPath().Path(), "w");
		if (file != NULL) {
			fprintf(file, "%.0f %.0f\n", Frame().left, Frame().top);
			fclose(file);
		}
		delete fRunner;
		be_app->PostMessage(B_QUIT_REQUESTED);
		return true;
	}

private:
	MeterView* fView;
	Sampler fSampler;
	BMessageRunner* fRunner;
};


class MeterApp : public BApplication {
public:
	MeterApp()
		:
		BApplication("application/x-vnd.ablyss-FrameMeter")
	{
	}

	virtual void ReadyToRun()
	{
		(new MeterWindow())->Show();
	}
};


int
main(int argc, char** argv)
{
	if (argc > 1 && strcmp(argv[1], "--print") == 0) {
		int times = argc > 2 ? atoi(argv[2]) : 0;	// 0: until stopped
		Sampler sampler;
#ifdef FM_VITRUVIAN
		// the same choice as the window's: FRAMEMETER_PROGRAM, else the one saved by the window
		const char* program = getenv("FRAMEMETER_PROGRAM");
		char saved[64];
		if (program == NULL) {
			FILE* chosen = fopen(ProgramPath().Path(), "r");
			if (chosen != NULL && fgets(saved, sizeof(saved), chosen) != NULL) {
				saved[strcspn(saved, "\n")] = 0;
				program = saved;
			}
			if (chosen != NULL)
				fclose(chosen);
		}
		if (program != NULL)
			sampler.SetWanted(program);
#endif
		for (int i = 0; times == 0 || i < times * 2; i++) {
			Stats stats;
			sampler.Sample(stats);
			if (i % 2 == 1) {
				BString lines[8];
				int count;
				Format(stats, lines, count);
				if (stats.game)
					printf("[%s] ", stats.name);
				for (int k = 0; k < count; k++)
					printf("%s%s", k > 0 ? " | " : "", lines[k].String());
				printf("\n");
				fflush(stdout);
			}
			snooze(kTick);
		}
		return 0;
	}
	MeterApp app;
	app.Run();
	return 0;
}
