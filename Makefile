# -----------------------------------------------------------------------------
# PS3 Toolchain & SDK Configuration
# -----------------------------------------------------------------------------
# Varsayılan kabul: Önceden derlenmiş SDK arşivi proje ana dizinine açılır (./ps3dev).
# İsteğe bağlı olarak PS3DEV ortam değişkeni ile geçersiz kılınabilir.
# -----------------------------------------------------------------------------
export PS3DEV	?= $(CURDIR)/ps3dev
export PSL1GHT	?= $(PS3DEV)

TITLE		:= Moonlight PS3
APPID		:= MNLT00001
CONTENTID	:= UP0001-$(APPID)_00-0000000000000000
ICON0		:= ICON0.PNG
SFOXML		:= sfo.xml
SFOXML_DEBUG	:= sfo_debug.xml

SDK_REPO	:= Cruslan/ps3dev
SDK_RELEASE	?= latest
SDK_FALLBACK	:= nightly-2026-12-27
HOST_OS		:= $(shell uname -s)
HOST_ARCH	:= $(shell uname -m)

ifeq ($(HOST_OS)-$(HOST_ARCH),Linux-x86_64)
SDK_ASSET	:= ps3dev-linux-X64.tar.gz
else ifneq ($(filter Darwin-arm64 Darwin-x86_64,$(HOST_OS)-$(HOST_ARCH)),)
$(error Prebuilt $(SDK_RELEASE) SDK assets are currently published for Linux-x86_64 only; build Cruslan/ps3dev from source and export PS3DEV)
else
$(error Unsupported build host: $(HOST_OS)-$(HOST_ARCH))
endif

SDK_API_URL	:= https://api.github.com/repos/$(SDK_REPO)/releases?per_page=20
SDK_TAR		:= $(SDK_ASSET)

-include $(PS3DEV)/ppu_rules

CC		:= $(PS3DEV)/ppu/bin/ppu-gcc
RSX_CGC		?= $(PS3DEV)/bin/rsx-cgc

TARGET			:= moonlight-ps3
TARGET_DEBUG		:= $(TARGET)-debug
BUILD			:= build
TIMESTAMP		:= $(shell date +%Y%m%d_%H%M%S)
OUT_PKG			:= $(BUILD)/$(TARGET)-$(TIMESTAMP).pkg
OUT_DEBUG_PKG		:= $(BUILD)/$(TARGET)-debug-$(TIMESTAMP).pkg

CFILES			:= src/main.c src/ui.c src/video.c src/ps3_compat.c src/random.c src/net_logger.c src/openssl_compat.c src/connection.c src/input.c src/audio.c src/handshake.c src/spu_opus_bridge.c
RETAIL_OFILES		:= $(patsubst src/%.c, $(BUILD)/obj/%.o, $(CFILES))
DEBUG_OFILES		:= $(patsubst src/%.c, $(BUILD)/obj_debug/%.o, $(CFILES))

# Retail flags: -O2 -mcpu=cell -flto (no global -mstrict-align, no -fmodulo-sched)
COMMON_INCLUDES		:= -I$(PS3DEV)/ppu/include -I$(PS3DEV)/portlibs/ppu/include -I$(PS3DEV)/portlibs/ppu/include/freetype2 -I./src -I./src/spu/include -I./third_party/moonlight-common-c/src -I./third_party/opus/include -include src/openssl_compat.h
CFLAGS			:= -mcpu=cell -O2 -flto -Wall -Wextra -Werror=implicit-function-declaration -MMD -MP $(COMMON_INCLUDES)
LDFLAGS			:= -mcpu=cell -O2 -flto -Wl,--no-undefined -Wl,--as-needed

# Debug flags: -g -finstrument-functions with ps3perf profiler (no -flto to allow function instrumentation)
DEBUG_CFLAGS		:= -mcpu=cell -O2 -g -finstrument-functions -DENABLE_PS3PERF=1 -Wall -Wextra -Werror=implicit-function-declaration -MMD -MP $(COMMON_INCLUDES) -fno-lto
DEBUG_LDFLAGS		:= -mcpu=cell -g -fno-lto -Wl,--no-undefined -Wl,--as-needed

RETAIL_LIBS		:= -Wl,--whole-archive -L./third_party/moonlight-common-c -lmoonlight-common-c -Wl,--no-whole-archive -L$(PS3DEV)/ppu/lib -L$(PS3DEV)/portlibs/ppu/lib -L./third_party/opus -lopus -lfreetype -lfont3d -ltiny3d -lvdec -lsysmodule -lsysutil -lio -lrsx -lgcm_sys -lnet -lnetctl -laudio -lcurl -lpolarssl -llv2 -lrt -lm -lz
DEBUG_LIBS		:= -Wl,--whole-archive -L./third_party/moonlight-common-c -lmoonlight-common-c -Wl,--no-whole-archive -L$(PS3DEV)/ppu/lib -L$(PS3DEV)/portlibs/ppu/lib -L./third_party/opus -lopus -lfreetype -lfont3d -ltiny3d -lvdec -lsysmodule -lsysutil -lio -lrsx -lgcm_sys -lnet -lnetctl -laudio -lcurl -lpolarssl -llv2 -lrt -lm -lz -lps3perf

BUILDDIR		:= $(CURDIR)/$(BUILD)

# Default target: builds Retail Release PKG
all: pkg

LIBCOMMON		:= third_party/moonlight-common-c/libmoonlight-common-c.a
LIBOPUS			:= third_party/opus/libopus.a
SPU_RETAIL_OBJ		:= $(BUILD)/spu_opus_retail.bin.o
SPU_DEBUG_OBJ		:= $(BUILD)/spu_opus_debug.bin.o

$(SPU_RETAIL_OBJ): FORCE
	@mkdir -p $(BUILD)
	$(MAKE) -C src/spu clean
	$(MAKE) -C src/spu ENABLE_PS3PERF=0 PS3DEV=$(abspath $(PS3DEV))
	cp src/spu/spu_opus.bin.o $(SPU_RETAIL_OBJ)

$(SPU_DEBUG_OBJ): FORCE
	@mkdir -p $(BUILD)
	$(MAKE) -C src/spu clean
	$(MAKE) -C src/spu ENABLE_PS3PERF=1 PS3DEV=$(abspath $(PS3DEV))
	cp src/spu/spu_opus.bin.o $(SPU_DEBUG_OBJ)

$(LIBCOMMON): FORCE
	$(MAKE) -C third_party/moonlight-common-c -f Makefile.ps3 PS3DEV=$(abspath $(PS3DEV)) CC=$(abspath $(PS3DEV))/ppu/bin/ppu-gcc AR=$(abspath $(PS3DEV))/ppu/bin/ppu-ar

$(LIBOPUS): FORCE
	CFLAGS="-mcpu=cell -O2 -Wall -fno-lto -DHAVE_LRINTF -DUSE_ALLOCA" $(MAKE) -C third_party/opus -f Makefile.unix CC=$(abspath $(PS3DEV))/ppu/bin/ppu-gcc AR=$(abspath $(PS3DEV))/ppu/bin/ppu-ar RANLIB=$(abspath $(PS3DEV))/ppu/bin/ppu-ranlib lib

$(TARGET).elf: $(RETAIL_OFILES) $(SPU_RETAIL_OBJ) $(LIBCOMMON) $(LIBOPUS)
	$(CC) $(RETAIL_OFILES) $(SPU_RETAIL_OBJ) $(LDFLAGS) $(RETAIL_LIBS) -o $@

$(TARGET_DEBUG).elf: check_debug_deps $(DEBUG_OFILES) $(SPU_DEBUG_OBJ) $(LIBCOMMON) $(LIBOPUS)
	$(CC) $(DEBUG_OFILES) $(SPU_DEBUG_OBJ) $(DEBUG_LDFLAGS) $(DEBUG_LIBS) -o $@

-include $(RETAIL_OFILES:.o=.d)
-include $(DEBUG_OFILES:.o=.d)

$(BUILD)/obj/%.o: src/%.c
	@mkdir -p $(BUILD)/obj
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/obj_debug/%.o: src/%.c
	@mkdir -p $(BUILD)/obj_debug
	$(CC) $(DEBUG_CFLAGS) -c $< -o $@

# Build only Retail Release PKG
pkg: $(OUT_PKG)
	@echo "=========================================================="
	@echo "Retail Package successfully generated:"
	@echo "  [Release Package] $(OUT_PKG)"
	@echo "=========================================================="

# Dependency verification for Autonomous Debug & Profiler PKG
check_debug_deps:
	@if [ ! -f "$(PS3DEV)/portlibs/ppu/lib/libps3perf.a" ] || [ ! -f "$(PS3DEV)/portlibs/ppu/include/ps3perf.h" ] || [ ! -f "$(PS3DEV)/spu/lib/libps3perf_spu.a" ]; then \
		echo "=========================================================="; \
		echo "HATA: 'debugpkg' hedefi icin PS3-Debug-Toolkit gereklidir."; \
		echo "Gerekli kutuphaneler ($(PS3DEV)/portlibs/ppu/lib/libps3perf.a) bulunamadi."; \
		echo "Lutfen PS3-Debug-Toolkit projesini kurun veya sadece standart 'make' / 'make pkg' calistirin."; \
		echo "=========================================================="; \
		exit 1; \
	fi

# Build only Autonomous Debug & Profiler PKG (Optional)
debugpkg: check_debug_deps $(OUT_DEBUG_PKG)
	@echo "=========================================================="
	@echo "Debug Package successfully generated:"
	@echo "  [Debug Package]   $(OUT_DEBUG_PKG)"
	@echo "=========================================================="

# 1: Standard Retail Release PKG Recipe
$(OUT_PKG): $(TARGET).elf
	mkdir -p $(BUILD)/pkg/USRDIR
	$(PS3DEV)/ppu/bin/ppu-strip $(TARGET).elf -o $(BUILD)/$(TARGET).elf
	$(PS3DEV)/bin/sprxlinker $(BUILD)/$(TARGET).elf
	@echo "Signing Release EBOOT.BIN with Retail NPDRM..."
	$(PS3DEV)/bin/make_self_npdrm $(BUILD)/$(TARGET).elf $(BUILD)/pkg/USRDIR/EBOOT.BIN $(CONTENTID)
	$(PS3DEV)/bin/fself $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).fake.self
	$(PS3DEV)/bin/sfo --fromxml $(SFOXML) $(BUILD)/pkg/PARAM.SFO
	cp $(ICON0) $(BUILD)/pkg/ICON0.PNG || true
	$(PS3DEV)/bin/pkg --contentid $(CONTENTID) $(BUILD)/pkg/ $(OUT_PKG)

# 2: Autonomous Debug & Profiler PKG Recipe
$(OUT_DEBUG_PKG): $(TARGET_DEBUG).elf
	mkdir -p $(BUILD)/pkg_debug/USRDIR
	cp $(TARGET_DEBUG).elf $(BUILD)/$(TARGET_DEBUG).unstripped.elf
	$(PS3DEV)/ppu/bin/ppu-strip $(TARGET_DEBUG).elf -o $(BUILD)/$(TARGET_DEBUG).elf
	$(PS3DEV)/bin/sprxlinker $(BUILD)/$(TARGET_DEBUG).elf
	@echo "Signing Debug EBOOT.BIN with Retail NPDRM..."
	$(PS3DEV)/bin/make_self_npdrm $(BUILD)/$(TARGET_DEBUG).elf $(BUILD)/pkg_debug/USRDIR/EBOOT.BIN $(CONTENTID)
	$(PS3DEV)/bin/fself $(BUILD)/$(TARGET_DEBUG).elf $(BUILD)/$(TARGET_DEBUG).fake.self
	$(PS3DEV)/bin/sfo --fromxml $(SFOXML_DEBUG) $(BUILD)/pkg_debug/PARAM.SFO
	cp $(ICON0) $(BUILD)/pkg_debug/ICON0.PNG || true
	$(PS3DEV)/bin/pkg --contentid $(CONTENTID) $(BUILD)/pkg_debug/ $(OUT_DEBUG_PKG)

clean:
	@echo "Cleaning build artifacts and temporary files safely..."
	@mkdir -p .trash
	gio trash src/*.o src/*.d $(TARGET).elf $(TARGET).self $(TARGET).fake.self $(TARGET_DEBUG).elf $(TARGET).pkg 2>/dev/null || mv src/*.o src/*.d $(TARGET).elf $(TARGET).self $(TARGET).fake.self $(TARGET_DEBUG).elf $(TARGET).pkg .trash/ 2>/dev/null || true
	gio trash $(BUILD) 2>/dev/null || mv $(BUILD) .trash/build_trash_$$$$ 2>/dev/null || true
	$(MAKE) -C third_party/moonlight-common-c -f Makefile.ps3 clean CC=$(abspath $(PS3DEV))/ppu/bin/ppu-gcc AR=$(abspath $(PS3DEV))/ppu/bin/ppu-ar 2>/dev/null || true
	$(MAKE) -C third_party/opus -f Makefile.unix clean 2>/dev/null || true
	$(MAKE) -C src/spu clean 2>/dev/null || true

prepare:
	@if [ -L ps3dev ] || [ -h ps3dev ]; then \
		echo "=========================================================="; \
		echo "[prepare] Uyari: './ps3dev' bir sembolik baglantidir (-> $$(readlink ps3dev))."; \
		echo "[prepare] Ozel SDK baglantisi korundu; indirme ve ayiklama islemi atlandi."; \
		echo "=========================================================="; \
		exit 0; \
	elif [ -d ps3dev ]; then \
		echo "=========================================================="; \
		echo "[prepare] Bilgi: './ps3dev' dizini zaten mevcut."; \
		echo "[prepare] SDK hazir durumda; indirme ve ayiklama islemi atlandi."; \
		echo "=========================================================="; \
		exit 0; \
	fi; \
	RELEASE_TAG="$(SDK_RELEASE)"; \
	if [ "$$RELEASE_TAG" = "latest" ]; then \
		RELEASE_TAG=$$(curl --fail --location --silent --show-error "$(SDK_API_URL)" 2>/dev/null | \
			python3 -c 'import json,sys; asset=sys.argv[1]; rels=[r for r in json.load(sys.stdin) if not r.get("draft") and any(a.get("name")==asset for a in r.get("assets",[]))]; rels.sort(key=lambda r: r.get("published_at",""), reverse=True); print(rels[0]["tag_name"] if rels else "")' "$(SDK_ASSET)" 2>/dev/null); \
		if [ -z "$$RELEASE_TAG" ]; then \
			echo "[prepare] Uyari: En son surum GitHub API uzerinden cozumlenemedi; $(SDK_FALLBACK) kullaniliyor."; \
			RELEASE_TAG="$(SDK_FALLBACK)"; \
		fi; \
	fi; \
	SDK_URL="https://github.com/$(SDK_REPO)/releases/download/$$RELEASE_TAG/$(SDK_ASSET)"; \
	echo "Downloading PS3 SDK ($$RELEASE_TAG) from $$SDK_URL..."; \
	curl --fail --location --progress-bar --output $(SDK_TAR).tmp "$$SDK_URL" || { \
		echo "[prepare] Hata: SDK indirilemedi ($$SDK_URL)."; \
		gio trash $(SDK_TAR).tmp 2>/dev/null || true; \
		exit 1; \
	}; \
	mv $(SDK_TAR).tmp $(SDK_TAR); \
	echo "Extracting PS3 SDK to project directory..."; \
	tar -xzf $(SDK_TAR) -C . || { \
		echo "[prepare] Hata: SDK arsivi acilamadi."; \
		gio trash $(SDK_TAR) 2>/dev/null || true; \
		exit 1; \
	}; \
	echo "Cleaning up archive..."; \
	gio trash $(SDK_TAR) 2>/dev/null || true; \
	echo "=========================================================="; \
	echo "PS3 SDK environment successfully set up in ./ps3dev."; \
	echo "Target release: $$RELEASE_TAG"; \
	echo "Project is ready to build. Run 'make' to compile."; \
	echo "=========================================================="

# Recompile Cg shaders with rsx-cgc (-bin) and regenerate src/cas_shaders.h
shaders:
	$(RSX_CGC) -profile rsx_vp -bin -o src/shaders/hd_cas_quad_vp.vp src/shaders/hd_cas_quad_vp.cg
	$(RSX_CGC) -profile rsx_vp -bin -o src/shaders/sd_cas_quad_vp.vp src/shaders/sd_cas_quad_vp.cg
	$(RSX_CGC) -profile rsx_fp -O3 -bin -o src/shaders/hd_cas_upscale_fp.fp src/shaders/hd_cas_upscale_fp.cg
	$(RSX_CGC) -profile rsx_fp -O3 -bin -o src/shaders/hd_box_downscale_fp.fp src/shaders/hd_box_downscale_fp.cg
	$(RSX_CGC) -profile rsx_fp -O3 -bin -o src/shaders/sd_cas_upscale_fp.fp src/shaders/sd_cas_upscale_fp.cg
	$(RSX_CGC) -profile rsx_fp -O3 -bin -o src/shaders/sd_box_downscale_fp.fp src/shaders/sd_box_downscale_fp.cg
	python3 src/shaders/gen_cas_shaders.py src/cas_shaders.h

.PHONY: all clean pkg debugpkg check_debug_deps prepare shaders FORCE
