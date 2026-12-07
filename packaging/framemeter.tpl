name			framemeter
version			@VERSION@-@REVISION@
architecture	x86_64
summary 		"Frame rate and load of the running game"
description 	"FrameMeter is a small window that shows the frame rate of the running game, also for games that have no counter of their own: frames per second, the slowest 1%, graphics card load and video memory, processor and memory use, resolution, V-sync and what limits the frame rate. A Vulkan layer counts the frames, so it works with DirectX games through DXVK or vkd3d-proton, Vulkan games and, with the Nebula driver, OpenGL."
packager		"ablyss <krisbeazley@gmail.com>"
vendor			"ablyss"
licenses {
	"MIT"
}
copyrights {
	"@YEAR@ ablyss"
}
provides {
	framemeter = @VERSION@-@REVISION@
	app:FrameMeter = @VERSION@-@REVISION@
	cmd:FrameMeter = @VERSION@-@REVISION@
}
requires {
	haiku
}
urls {
	"https://github.com/ablyssx74/FrameMeter"
}
