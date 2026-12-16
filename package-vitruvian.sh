#!/bin/sh
# Builds framemeter_<version>_amd64.deb (run make -f Makefile.vitruvian first).
# The folder it assembles the package in is left in /tmp.
set -e
cd "$(dirname "$0")"
ver=$(sed -n 's/.*\([0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*\).*/\1/p' VERSION | head -1)-3
vos=$(dpkg-query -W -f='${Version}' vos)
root=$(mktemp -d)
chmod 755 "$root"
mkdir -p "$root/DEBIAN" "$root/system/apps" "$root/usr/lib/framemeter" "$root/usr/share/vulkan/implicit_layer.d" \
	"$root/usr/share/doc/framemeter" "$root/system/data/deskbar/menu/Applications"
install -m 755 out-vitruvian/FrameMeter "$root/system/apps/FrameMeter"
install -m 755 out-vitruvian/libframemeter.so "$root/usr/lib/framemeter/libframemeter.so"
install -m 644 framemeter-vitruvian.json "$root/usr/share/vulkan/implicit_layer.d/framemeter.json"
cp LICENSE README.md THIRD_PARTY.md "$root/usr/share/doc/framemeter/"
ln -s /system/apps/FrameMeter "$root/system/data/deskbar/menu/Applications/FrameMeter"
cat > "$root/DEBIAN/postinst" <<'END'
#!/bin/sh
# a .deb carries no file attributes, and icons and signatures are looked up in them: copied from the resources
resattr -O -o /system/apps/FrameMeter /system/apps/FrameMeter || true
mimeset -f /system/apps/FrameMeter || true
END
chmod 755 "$root/DEBIAN/postinst"
cat > "$root/DEBIAN/control" <<EOC
Package: framemeter
Version: $ver
Architecture: amd64
Maintainer: ablyssx74 <noreply@users.noreply.github.com>
Depends: vos (>= 0.7.0+git250), vos (<< 0.8~), libvulkan1
Section: utils
Priority: optional
Description: FrameMeter, the frame rate and load of the running game, for Vitruvian
 A small window that shows the frame rate of the running game, also for games that have no counter of their own, such as
 Windows games under Wine: frames per second, the slowest 1%, graphics card load and video memory (NVIDIA, with the
 driver's management library), processor and memory use, resolution, V-sync and what limits the frame rate. A Vulkan layer
 counts the frames, so it works with DXVK, vkd3d-proton and Vulkan games.
EOC
dpkg-deb --root-owner-group --build "$root" "framemeter_${ver}_amd64.deb"
