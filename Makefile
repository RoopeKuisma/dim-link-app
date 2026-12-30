# DIM Link — Native ARMv7 WinCE 7 Homebrew App for Volvo SPA IHU 3.2 + 12.3" DIM
export PATH := /opt/homebrew/opt/llvm/bin:/opt/homebrew/opt/lld/bin:$(PATH)
IHU_DUMP ?= ../ihu-emmc-dump
SDK      := $(IHU_DUMP)/sdk
PY       := python3
CC       := clang
CXX      := clang++
LD       := lld-link

EXE      := build/dimlink.exe
PKG      := build/pkg
VER      := $(shell sed -n 's/^VersionName *= *\([^ ;]*\).*/\1/p' app.conf)

CFLAGS   := --target=thumbv7-pc-windows-msvc -mcpu=cortex-a15 -mthumb -mfpu=vfpv4-d16 \
  -mno-unaligned-access -fno-vectorize -fno-slp-vectorize -mno-movt -O2 -ffreestanding -fno-builtin \
  -fno-stack-protector -mno-stack-arg-probe -fshort-wchar -Wall -Wno-unused-function \
  -I$(SDK)/include -Idevice -Ihost

OBJ     := $(addprefix build/,host.o dim_bridge.o dim_plane.o vcm_exp.o rt64.o crt0.o ihulib.o entry.o)
QTLIB   := build/lib/libihu_qt.a build/lib/Qt5Core.lib build/lib/Qt5Gui.lib build/lib/Qt5Quick.lib
BASELIB := $(SDK)/lib/libihu_coredll.a $(SDK)/lib/coredll.lib

.DEFAULT_GOAL := vbf

build:
	mkdir -p build build/lib build/vbf

$(SDK)/lib/coredll.lib:
	PATH="/opt/homebrew/opt/lld/bin:$$PATH" $(MAKE) -C $(SDK) libs

build/lib/libihu_qt.a: host/qt.imports | build
	PATH="/opt/homebrew/opt/lld/bin:$$PATH" $(PY) $(SDK)/tools/ihu-cxximports.py $< --lib build/lib --tmp build/tmp

build/host.o: host/host.cpp host/qt51.h device/dim_bridge.h $(SDK)/lib/coredll.lib | build
	$(CXX) $(CFLAGS) -std=c++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics -c $< -o $@

build/dim_bridge.o: device/dim_bridge.c device/dim_bridge.h device/dim_plane.h device/vcm_exp.h $(SDK)/lib/coredll.lib | build
	$(CC) $(CFLAGS) -c $< -o $@

build/dim_plane.o: device/dim_plane.c device/dim_plane.h device/dim_bridge.h $(SDK)/lib/coredll.lib | build
	$(CC) $(CFLAGS) -c $< -o $@

build/vcm_exp.o: device/vcm_exp.c device/vcm_exp.h device/dim_bridge.h $(SDK)/lib/coredll.lib | build
	$(CC) $(CFLAGS) -c $< -o $@

build/rt64.o: host/rt64.c | build
	$(CC) $(CFLAGS) -c $< -o $@

build/crt0.o: $(SDK)/crt/crt0.c | build
	$(CC) $(CFLAGS) -c $< -o $@

build/ihulib.o: $(SDK)/crt/ihulib.c | build
	$(CC) $(CFLAGS) -c $< -o $@

build/entry.o: $(SDK)/crt/entry.s | build
	$(CC) --target=thumbv7-pc-windows-msvc -c $< -o $@

$(EXE): $(OBJ) $(QTLIB) $(SDK)/lib/coredll.lib
	$(LD) /machine:arm /filealign:0x1000 /subsystem:windows /entry:ihu_arm_entry /nodefaultlib /base:0x10000 /Brepro \
	  /merge:.rdata=.data /out:$@ $(OBJ) $(QTLIB) $(BASELIB)
	$(PY) $(SDK)/tools/ihu-cefix.py $@
	$(PY) $(SDK)/tools/ihu-check.py $@

icons/tile.png: icons/make-icons.py
	cd icons && (python3 -c "import PIL" 2>/dev/null && python3 make-icons.py || uv run --no-project --with pillow python3 make-icons.py)

pkg: $(EXE) icons/tile.png qml/main.qml qml/Button.qml app.conf LICENSE NOTICE.txt
	rm -rf $(PKG) && mkdir -p $(PKG)/qml
	cp $(EXE) $(PKG)/dimlink.exe
	cp icons/app_pane.png icons/icon.png icons/mini.png icons/tile.png LICENSE NOTICE.txt $(PKG)/
	cp qml/main.qml qml/Button.qml $(PKG)/qml/
	$(PY) $(IHU_DUMP)/tools/ihu-manifest.py app.conf $(PKG)
	@echo "Package ready in $(PKG)"

vbf: pkg
	mkdir -p build/vbf packages
	$(PY) $(IHU_DUMP)/tools/deploy-vbf.py pack $(PKG) build/vbf --app-version $(VER) --sw-version AA
	cp build/vbf/*.vbf packages/0x000000D6-$(VER).vbf
	@ls -lh build/vbf packages

clean:
	rm -rf build
