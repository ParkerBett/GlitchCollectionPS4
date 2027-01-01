# Glitch Collection - PS4 Homebrew (OpenOrbis)
# Requires OpenOrbis PS4 Toolchain (OO_PS4_TOOLCHAIN set in environment)

ifeq ($(strip $(OO_PS4_TOOLCHAIN)),)
$(error OO_PS4_TOOLCHAIN is not set. Install OpenOrbis and set OO_PS4_TOOLCHAIN.)
endif

TARGET      := GlitchCollection
TITLE       := Glitch Collection
TITLE_ID    := GLTC00001
CONTENT_ID  := IV0000-$(TITLE_ID)_00-GLITCHCOLL000001
VERSION     := 1.00

# Normalize to forward slashes (MSYS2 make/sh will mangle backslashes).
TOOLCHAIN   := $(subst \,/,$(OO_PS4_TOOLCHAIN))
PROJDIR     := $(subst \,/,$(CURDIR))
INTDIR      := $(PROJDIR)/build
OUTPUT_DIR  := $(PROJDIR)/bin

# Compiler/Linker
CC          := clang
# Prefer the Clang+LLVM lld (supports --script/-T). MSYS2 lld may not.
LD          := C:/Clang+LLVM/bin/ld.lld.exe
PACBREW_LIBS := C:/OpenOrbis/opt/pacbrew/ps4/openorbis/usr/lib
IDIRS       := -I$(TOOLCHAIN)/include -I$(TOOLCHAIN)/include/SDL2 -I$(PROJDIR)/include -I$(PROJDIR)/source -I$(PROJDIR)/library/include
LDIRS       := -L$(TOOLCHAIN)/lib -L$(PROJDIR)/library/lib -L$(PACBREW_LIBS)
# FFmpeg (static) + SDL2. Order matters for static linking.
# FFmpeg port was built with zlib/bzip2 enabled.
AUTH_INFO   := 000000000000000000000000001C004000FF000000000080000000000000000000000000000000000000008000400040000000000000008000000000000000080040FFFF000000F000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000

LIBS        := -lc -lkernel -lSceUserService -lSceVideoOut -lSceAudioOut -lScePad -lSceSysmodule \
               -lSceIme -lScePigletv2VSH -lScePrecompiledShaders \
               -lSDL2_image -lSDL2 \
               -lavformat -lavcodec -lavutil -lswscale -lswresample \
               -ldav1d -lz -lbz2 -lSceNet -lm -lpthread

CFLAGS      := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -c \
               -isysroot $(TOOLCHAIN) -isystem $(TOOLCHAIN)/include \
               $(IDIRS) -O2 -Wall -Wno-unused-command-line-argument -D__PS4__ -D__ORBIS__ \
               -DSDL_DISABLE_IMMINTRIN_H -DSDL_DISABLE_MMINTRIN_H \
               -DSDL_DISABLE_XMMINTRIN_H -DSDL_DISABLE_EMMINTRIN_H \
               -DSDL_DISABLE_PMMINTRIN_H

# Link flags follow OpenOrbis samples (PIE + crt1.o; no crtlib.o).
LDFLAGS     := -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x --eh-frame-hdr $(LDIRS) $(LIBS) $(TOOLCHAIN)/lib/crt1.o

# Source files
CFILES      := $(wildcard $(PROJDIR)/source/*.c)
OBJS        := $(patsubst $(PROJDIR)/source/%.c,$(INTDIR)/%.o,$(CFILES))
# Software AV1 decoder registration (FFmpeg's native av1 decoder is hwaccel-only on PS4).
EXTRA_OBJS  := $(INTDIR)/dav1d_wrap.o
DAV1D_INC   := -I$(PROJDIR)/third_party/ffmpeg_patch/include -I$(PROJDIR)/third_party/ffmpeg_patch/include/libavcodec -I$(PROJDIR)/third_party/ffmpeg_patch/include/libavutil

# OpenOrbis CRT objects (paths may vary by toolchain version)
CRT1        := $(TOOLCHAIN)/lib/crt1.o
CRTLIB      := $(TOOLCHAIN)/lib/crtlib.o

# Tools (platform-specific names)
ifeq ($(OS),Windows_NT)
CREATE_FSELF := $(TOOLCHAIN)/bin/windows/create-fself.exe
CREATE_GP4   := $(TOOLCHAIN)/bin/windows/create-gp4.exe
PKG_TOOL     := $(TOOLCHAIN)/bin/windows/PkgTool.Core.exe
MAKESFO      := $(TOOLCHAIN)/bin/windows/PkgTool.Core.exe
else
CREATE_FSELF := $(TOOLCHAIN)/bin/linux/create-fself
CREATE_GP4   := $(TOOLCHAIN)/bin/linux/create-gp4
PKG_TOOL     := $(TOOLCHAIN)/bin/linux/PkgTool.Core
MAKESFO      := $(TOOLCHAIN)/bin/linux/PkgTool.Core
endif

.PHONY: all clean dirs eboot pkg

all: eboot

dirs:
	@mkdir -p $(INTDIR)
	@mkdir -p $(OUTPUT_DIR)

$(INTDIR)/%.o: $(PROJDIR)/source/%.c | dirs
	$(CC) $(CFLAGS) -o $@ $<

$(INTDIR)/dav1d_wrap.o: $(PROJDIR)/third_party/ffmpeg_patch/libdav1d.c | dirs
	$(CC) $(CFLAGS) $(DAV1D_INC) "-DNULL_IF_CONFIG_SMALL(x)=x" -Wno-switch -o $@ $<

$(INTDIR)/$(TARGET).elf: $(OBJS) $(EXTRA_OBJS)
	$(LD) $(OBJS) $(EXTRA_OBJS) -o $@ $(LDFLAGS)

$(OUTPUT_DIR)/eboot.bin: $(INTDIR)/$(TARGET).elf
	$(CREATE_FSELF) -in=$< -out=$(INTDIR)/eboot.oelf --eboot=$(OUTPUT_DIR)/eboot.bin --paid 0x3800000000000035 --authinfo "$(AUTH_INFO)"

eboot: dirs $(OUTPUT_DIR)/eboot.bin
	@echo "Built: $(OUTPUT_DIR)/eboot.bin"

# Package build (best-effort; requires param.sfo in sce_sys/).
# You can generate param.sfo with OpenOrbis PkgTool.Core, e.g.:
#   PkgTool.Core sfo_new sce_sys/param.sfo
#   PkgTool.Core sfo_setentry sce_sys/param.sfo APP_TYPE --type Integer --maxsize 4 --value 1
#   PkgTool.Core sfo_setentry sce_sys/param.sfo APP_VER  --type Utf8 --maxsize 8 --value "01.00"
#   PkgTool.Core sfo_setentry sce_sys/param.sfo ATTRIBUTE --type Integer --maxsize 4 --value 0
#   PkgTool.Core sfo_setentry sce_sys/param.sfo CATEGORY --type Utf8 --maxsize 4 --value "gd"
#   PkgTool.Core sfo_setentry sce_sys/param.sfo CONTENT_ID --type Utf8 --maxsize 48 --value "$(CONTENT_ID)"
#   PkgTool.Core sfo_setentry sce_sys/param.sfo DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
#   PkgTool.Core sfo_setentry sce_sys/param.sfo SYSTEM_VER --type Integer --maxsize 4 --value 0
#   PkgTool.Core sfo_setentry sce_sys/param.sfo TITLE --type Utf8 --maxsize 128 --value "$(TITLE)"
#   PkgTool.Core sfo_setentry sce_sys/param.sfo TITLE_ID --type Utf8 --maxsize 12 --value "$(TITLE_ID)"
#   PkgTool.Core sfo_setentry sce_sys/param.sfo VERSION --type Utf8 --maxsize 8 --value "$(VERSION)"
pkg: $(OUTPUT_DIR)/eboot.bin
	@echo "Preparing package layout..."
	@mkdir -p $(INTDIR)/pkg/sce_sys
	@mkdir -p $(INTDIR)/pkg/assets
	@mkdir -p $(INTDIR)/pkg/sce_module
	@cp -r $(PROJDIR)/assets/* $(INTDIR)/pkg/assets/
	@cp $(OUTPUT_DIR)/eboot.bin $(INTDIR)/pkg/eboot.bin
	@if [ -f "$(PROJDIR)/sce_sys/param.sfo" ]; then cp "$(PROJDIR)/sce_sys/param.sfo" "$(INTDIR)/pkg/sce_sys/param.sfo"; else echo "ERROR: sce_sys/param.sfo missing. See Makefile comments."; exit 1; fi
	$(PKG_TOOL) sfo_setentry $(INTDIR)/pkg/sce_sys/param.sfo CATEGORY --type Utf8 --maxsize 4 --value gde
	$(PKG_TOOL) sfo_setentry $(INTDIR)/pkg/sce_sys/param.sfo FORMAT --type Utf8 --maxsize 4 --value obs
	$(PKG_TOOL) sfo_setentry $(INTDIR)/pkg/sce_sys/param.sfo SYSTEM_VER --type Integer --maxsize 4 --value 1020
	@if [ -f "$(PROJDIR)/sce_sys/icon0.png" ]; then cp "$(PROJDIR)/sce_sys/icon0.png" "$(INTDIR)/pkg/sce_sys/icon0.png"; fi
	@if [ -f "$(PROJDIR)/sce_sys/pic0.png" ]; then cp "$(PROJDIR)/sce_sys/pic0.png" "$(INTDIR)/pkg/sce_sys/pic0.png"; fi
	@if [ -d "$(PROJDIR)/sce_module" ]; then cp -r $(PROJDIR)/sce_module/* $(INTDIR)/pkg/sce_module/ 2>/dev/null || true; fi
	powershell -ExecutionPolicy Bypass -File "$(PROJDIR)/tools/gen_gp4.ps1" -PkgDir "$(INTDIR)/pkg" -OutGp4 "$(INTDIR)/pkg.gp4" -ContentId "$(CONTENT_ID)"
	$(PKG_TOOL) pkg_build $(INTDIR)/pkg.gp4 $(OUTPUT_DIR)
	@echo "Package build complete (check $(OUTPUT_DIR))."

clean:
	rm -rf $(INTDIR) $(OUTPUT_DIR)
