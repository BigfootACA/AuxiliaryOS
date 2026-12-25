ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../..)
O ?= $(ROOT)/build-codex
MESA_SRC ?= $(O)/ref/mesa
MESA_OUT ?= $(O)/mesa-host
MESA_COMMIT := f7dd61f78f83c9ffb3dc9c980cd9b303a5ce58b1
MESA_URL := https://gitlab.freedesktop.org/mesa/mesa.git
# The files in the repository are what this version and this Mesa make, byte for byte.
GLSLANG_VERSION := 11:16.2.0
TOOL_OUT := $(O)/adreno-shaders
TOOL := $(TOOL_OUT)/compiler
SHADERS := $(ROOT)/kernel/drivers/gpu/adreno/shaders
PAINT_TARGET ?= gen8
CHIP_gen6 := 0x06030002
CHIP_gen7 := 0x07040001
CHIP_gen8 := 0x44050001
CHIP_ID := $(CHIP_$(PAINT_TARGET))
ifeq ($(CHIP_ID),)
$(error Unsupported PAINT_TARGET $(PAINT_TARGET))
endif
# paint-<op>.bin, a program's code and constants, and programs.h, how each is run
PROGRAM_DIR := $(SHADERS)$(if $(filter gen8,$(PAINT_TARGET)),,/$(PAINT_TARGET))
SYMBOL := adreno_$(if $(filter gen8,$(PAINT_TARGET)),,$(PAINT_TARGET)_)paint_
OPS := 0 1 2 3 4 6 7 8 10 11 12 13 14
PROGRAMS := $(addprefix $(TOOL_OUT)/$(PAINT_TARGET)/paint-,$(addsuffix .inc,$(OPS)))
MESA_DIRS := src include src/compiler src/compiler/nir src/freedreno \
	src/freedreno/common src/freedreno/ir3 src/freedreno/isa
TOOL_FLAGS := -std=c11 -O2 -DNDEBUG -DMESA_DEBUG=0 -D_GNU_SOURCE \
	-DHAVE_ENDIAN_H -DHAVE_PTHREAD -DHAVE_STRUCT_TIMESPEC \
	-DHAVE_GFX_COMPUTE -DHAVE_FUNC_ATTRIBUTE_PACKED -DENABLE_SHADER_CACHE \
	$(foreach p,$(MESA_DIRS),-I$(MESA_OUT)/$(p) -I$(MESA_SRC)/$(p)) \
	-I/usr/include/libdrm
MESA_LIBS := src/freedreno/ir3/libfreedreno_ir3.a src/compiler/spirv/libvtn.a \
	src/compiler/nir/libnir.a src/compiler/libcompiler.a \
	src/freedreno/common/libfreedreno_common.a \
	src/freedreno/drm/libfreedreno_drm.a src/freedreno/isa/libir3encode.a \
	src/freedreno/isa/libir3decode.a src/compiler/isaspec/libisaspec.a \
	src/util/libmesa_util.a src/util/libmesa_util_simd.a \
	src/util/blake3/libblake3.a src/c11/impl/libmesa_util_c11.a

.PHONY: all mesa-ready
all: $(PROGRAM_DIR)/programs.h

mesa-ready:
	@test -d "$(MESA_SRC)/.git" || { \
		git clone --no-checkout --depth 1 "$(MESA_URL)" "$(MESA_SRC)" && \
		git -C "$(MESA_SRC)" fetch --depth 1 origin "$(MESA_COMMIT)" && \
		git -C "$(MESA_SRC)" checkout --detach "$(MESA_COMMIT)"; }
	@test "$$(git -C "$(MESA_SRC)" rev-parse HEAD)" = "$(MESA_COMMIT)"
	@test -f "$(MESA_OUT)/build.ninja" || meson setup "$(MESA_OUT)" "$(MESA_SRC)" \
		--buildtype=release -Dplatforms=[] -Dgallium-drivers=freedreno -Dvulkan-drivers=[] \
		-Dtools=freedreno -Dglx=disabled -Degl=disabled -Dopengl=true \
		-Dgles1=disabled -Dgles2=disabled -Dllvm=disabled -Dbuild-tests=false \
		-Dvideo-codecs=[] -Dlibunwind=disabled -Dlmsensors=disabled
	ninja -j16 -C "$(MESA_OUT)" $(MESA_LIBS)

$(TOOL_OUT):
	mkdir -p $@

$(TOOL).o: $(ROOT)/utils/adreno-shaders/compiler.c $(ROOT)/utils/adreno-shaders/Makefile | mesa-ready $(TOOL_OUT)
	cc $(TOOL_FLAGS) -c $< -o $@

$(TOOL): $(TOOL).o
	c++ -o $@ $< -Wl,--start-group $(addprefix $(MESA_OUT)/,$(MESA_LIBS)) \
		-Wl,--end-group -ldrm -lz -lzstd -lelf -lexpat -lm -lpthread -ldl -lSPIRV-Tools

# Asked every time, and newer than what it made only when the version is another.
$(TOOL_OUT)/glslang-version: FORCE | $(TOOL_OUT)
	@glslangValidator --version | grep -x 'Glslang Version: $(GLSLANG_VERSION)' >$@.new || { \
		echo "glslang $(GLSLANG_VERSION) is needed to get the same programs" >&2; exit 1; }
	@cmp -s $@.new $@ || cp $@.new $@

.PHONY: FORCE
FORCE:

$(TOOL_OUT)/paint-%.spv: $(SHADERS)/paint.comp $(TOOL_OUT)/glslang-version | $(TOOL_OUT)
	glslangValidator -V --target-env vulkan1.2 -DOP=$* $< -o $@

$(TOOL_OUT)/$(PAINT_TARGET)/paint-%.inc: $(TOOL_OUT)/paint-%.spv $(TOOL)
	mkdir -p $(PROGRAM_DIR) $(TOOL_OUT)/$(PAINT_TARGET)
	$(TOOL) $< $(PROGRAM_DIR)/paint-$*.bin $@ $(SYMBOL)$* $(CHIP_ID)

$(PROGRAM_DIR)/programs.h: $(PROGRAMS)
	printf '%s\n' '/* SPDX-License-Identifier: LGPL-3.0-or-later */' \
		'/* make -f utils/adreno-shaders/Makefile PAINT_TARGET=$(PAINT_TARGET) */' >$@
	cat $(PROGRAMS) >>$@

.SECONDARY:
