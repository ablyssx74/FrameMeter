# FrameMeter: build on 64-bit Haiku with `make`, and make the package with `make package`.
# The one place a release changes is the VERSION file.
#
# The GPU figures need the NVIDIA headers and static libraries of a Nebula (nvidia-haiku) build:
#	make NEBULA=/path/to/nebula/prefix/develop
NEBULA ?= /boot/home/Claude/nebula/prefix/develop
H = $(NEBULA)/headers
NVINC = -I$(H)/nvrm-sdk/common -I$(H)/nvrm-sdk/nvidia -I$(H)/nvrm-cpp-sdk/nvidia
NVLIB = $(NEBULA)/lib/libnvrm-client-cpp.a $(NEBULA)/lib/libnvrm-common.a
CXXFLAGS = -O2 -Wall

VERSION := $(shell sed -n 's/.*\([0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*\).*/\1/p' VERSION | head -1)
V_MAJOR := $(word 1,$(subst ., ,$(VERSION)))
V_MIDDLE := $(word 2,$(subst ., ,$(VERSION)))
V_MINOR := $(word 3,$(subst ., ,$(VERSION)))
REVISION ?= 1
PACKAGE_DIR = build/package
PACKAGE = framemeter-$(VERSION)-$(REVISION)-x86_64.hpkg

all: libframemeter.so FrameMeter

libframemeter.so: layer.cpp shared.h
	$(CXX) $(CXXFLAGS) -shared -fPIC layer.cpp -o $@

FrameMeter: framemeter.cpp shared.h FrameMeter.rsrc
	$(CXX) $(CXXFLAGS) $(NVINC) framemeter.cpp -o $@ $(NVLIB) -lbe
	xres -o $@ FrameMeter.rsrc
	mimeset -f $@

# the version fields are filled in from VERSION
FrameMeter.rsrc: FrameMeter.rdef VERSION
	sed -e 's/@V_MAJOR@/$(V_MAJOR)/' -e 's/@V_MIDDLE@/$(V_MIDDLE)/' -e 's/@V_MINOR@/$(V_MINOR)/' \
		-e 's/@VERSION@/$(VERSION)/' $< > FrameMeter.version.rdef
	rc -o $@ FrameMeter.version.rdef

package: all
	rm -rf $(PACKAGE_DIR)
	mkdir -p $(PACKAGE_DIR)/apps $(PACKAGE_DIR)/bin $(PACKAGE_DIR)/data/deskbar/menu/Applications \
		$(PACKAGE_DIR)/add-ons/vulkan/implicit_layer.d $(PACKAGE_DIR)/documentation/packages/framemeter
	cp FrameMeter $(PACKAGE_DIR)/apps/FrameMeter
	ln -s ../apps/FrameMeter $(PACKAGE_DIR)/bin/FrameMeter
	ln -s ../../../../apps/FrameMeter $(PACKAGE_DIR)/data/deskbar/menu/Applications/FrameMeter
	# Install this for home: the loader stacks the layers in the order it finds them, and it searches home first. From
	# the system folder the layer ends up below Nebula's window layer and sees no frame of a DirectX game.
	cp libframemeter.so framemeter.json $(PACKAGE_DIR)/add-ons/vulkan/implicit_layer.d/
	cp LICENSE README.md THIRD_PARTY.md $(PACKAGE_DIR)/documentation/packages/framemeter/
	sed -e 's/@VERSION@/$(VERSION)/g' -e 's/@REVISION@/$(REVISION)/g' -e 's/@YEAR@/$(shell date +%Y)/' \
		packaging/framemeter.tpl > $(PACKAGE_DIR)/.PackageInfo
	rm -f build/$(PACKAGE)
	package create -C $(PACKAGE_DIR) build/$(PACKAGE)
	@echo "built build/$(PACKAGE)"

clean:
	rm -rf libframemeter.so FrameMeter FrameMeter.rsrc FrameMeter.version.rdef build

.PHONY: all package clean
