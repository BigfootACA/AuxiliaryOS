webp-sources := \
	$(wildcard $(TOPDIR)/libs/webp/upstream/src/dec/*.c) \
	$(wildcard $(TOPDIR)/libs/webp/upstream/src/demux/*.c) \
	$(addprefix $(TOPDIR)/libs/webp/upstream/src/dsp/, \
		alpha_processing.c alpha_processing_neon.c cpu.c dec.c \
		dec_clip_tables.c dec_neon.c filters.c filters_neon.c lossless.c \
		lossless_neon.c rescaler.c rescaler_neon.c upsampling.c \
		upsampling_neon.c yuv.c yuv_neon.c) \
	$(addprefix $(TOPDIR)/libs/webp/upstream/src/utils/, \
		bit_reader_utils.c color_cache_utils.c filters_utils.c \
		huffman_utils.c palette.c quant_levels_dec_utils.c random_utils.c \
		rescaler_utils.c thread_utils.c utils.c)
webp-objects := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(webp-sources))
ifeq ($(ARCH),x86_64)
webp-sse2 := alpha_processing dec filters lossless rescaler upsampling yuv
webp-objects += $(addprefix $(O)/libs/webp/upstream/src/dsp/,$(addsuffix _sse2.c.o,$(webp-sse2)))
endif

target-flags-libs-webp += -I$(TOPDIR)/libs/webp/upstream \
	-I$(TOPDIR)/libs/webp/upstream/src \
	-isystem $(shell $(CC) -print-file-name=include) -fPIC \
	-include $(TOPDIR)/libs/webp/aux-prefix.h \
	-Wno-unused-function -Wno-unused-parameter -Wno-unused-variable \
	-Wno-missing-field-initializers -Wno-array-bounds \
	$(stack-unlimited) -fno-lto

$(O)/libs/webp/builtin.a: $(webp-objects)
