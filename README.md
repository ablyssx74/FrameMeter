# FrameMeter

A small window for Haiku and RenkuOS that shows the frame rate of the running game, also for games that have no
counter of their own, such as Windows games under Wine.

| line | what it shows |
|---|---|
| FPS | frames per second over the last second, and the average time of one frame |
| 1% low | the frame rate of the slowest 1% of the frames of the last 10 seconds |
| GPU, VRAM | how busy the graphics card is, and the video memory in use (all programs) |
| CPU | processor cores the game is using, and its busiest thread |
| Memory | the game's memory, and the size of its picture |
| V-sync | whether the program asks for its frames to wait for the screen |
| Limit | a guess at what holds the frame rate back: GPU, one processor thread, or V-sync |

## What it works with

- DirectX games under Wine with DXVK or vkd3d-proton, and Vulkan games and programs.
- OpenGL programs when the Nebula driver is installed, since its OpenGL goes through Vulkan.
- The GPU and VRAM lines need an NVIDIA card with Nebula; without it they show `-`.
- Not counted: programs that draw without Vulkan (such as Wine's own Direct3D without Nebula), and the desktop's
  own programs (hDesktop, Deskbar, Tracker, app_server).

## Install

**Install the package for home, not for the whole system**, or DirectX games are not counted:

    pkgman install --home framemeter-<version>-x86_64.hpkg

or copy the file into `~/config/packages`. Then open **FrameMeter** from the Deskbar menu under
Applications (or type `FrameMeter`). **Start games after installing:** programs that were already running are not
counted until they are restarted.

**Choosing the program (Vitruvian):** the window picks the program with the largest picture by itself. To measure another one,
click the first line of the window (or right-click anywhere in it): a menu lists the programs showing frames, with their
picture size and frame rate; choose one, or "Automatic". The choice is remembered, by the program's name (for a Wine game its
.exe), so it works again the next time the game is started.

The window stays above other windows. Drag it anywhere; it remembers the place. With several programs showing frames,
it follows the one with the largest picture.

`FrameMeter --print` writes the same figures to the Terminal once a second.

## On Vitruvian

The `vitruvian` branch builds for [Vitruvian](https://github.com/VitruvianOS/Vitruvian) on Debian (`make -f Makefile.vitruvian`,
then `./package-vitruvian.sh`). The window is the same; underneath it is Linux: the Vulkan layer is a plain Linux library, found by
the Vulkan loader from `/usr/share/vulkan/implicit_layer.d`, and each game it is loaded in keeps its frame times in
`/dev/shm/framemeter-<pid>`. Processor and memory come from `/proc`, and the graphics card from NVIDIA's management library
(`libnvidia-ml.so.1`, with the NVIDIA driver); without it the GPU and VRAM lines show `-`. Start games after installing.

## How it works

The package installs a Vulkan layer (`add-ons/vulkan/implicit_layer.d`) that is loaded into every Vulkan program. All
it does is note the time of each frame in a shared memory area that the window reads. In a test program it made no
measurable difference to the frame rate, with the window open or closed.

To keep it out of a program, start that program with `FRAMEMETER_OFF=1`. A game's anti-cheat system could object to a
layer; none has been tested for that on purpose.

## Build

On 64-bit Haiku or RenkuOS, with the headers and static libraries of a
[Nebula](https://github.com/ablyssx74/nvidia-haiku) build:

    make NEBULA=/path/to/nebula/prefix/develop
    make package NEBULA=/path/to/nebula/prefix/develop

## License

MIT, see [LICENSE](LICENSE). Code from others: [THIRD_PARTY.md](THIRD_PARTY.md).
