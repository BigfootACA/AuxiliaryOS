jpeg-turbo-src := \
	$(addprefix $(TOPDIR)/libs/jpeg-turbo/upstream/src/, \
		jcomapi.c jdapimin.c jdarith.c jdatasrc.c jdhuff.c jdinput.c \
		jdmarker.c jdmaster.c jdphuff.c jerror.c jaricom.c jdlhuff.c \
	jmemmgr.c jmemnobs.c jpeg_nbits.c) \
	$(addprefix $(TOPDIR)/libs/jpeg-turbo/upstream/src/wrapper/, \
		jdapistd-8.c jdcoefct-8.c jdcolor-8.c jddctmgr-8.c \
		jddiffct-8.c jdlossls-8.c jdmainct-8.c jdmerge-8.c \
		jdpostct-8.c jdsample-8.c jidctflt-8.c jidctfst-8.c \
		jidctint-8.c jidctred-8.c jquant1-8.c jquant2-8.c \
		jutils-8.c)
ifeq ($(ARCH),arm64)
jpeg-turbo-simd-src := \
	$(addprefix $(TOPDIR)/libs/jpeg-turbo/upstream/simd/, \
		jsimd.c \
		$(addprefix arm/, $(notdir $(filter-out %ext-neon.c,$(wildcard \
			$(TOPDIR)/libs/jpeg-turbo/upstream/simd/arm/*-neon.c)))) \
		$(addprefix arm/aarch64/, $(notdir $(filter-out %ext-neon.c,$(wildcard \
			$(TOPDIR)/libs/jpeg-turbo/upstream/simd/arm/aarch64/*.c)))))
else
jpeg-turbo-simd-src :=
endif
jpeg-turbo-objects := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(jpeg-turbo-src) \
	$(jpeg-turbo-simd-src) $(TOPDIR)/libs/jpeg-turbo/decode-stubs.c)

target-flags-libs-jpeg-turbo += -DUSER -I$(TOPDIR)/libs/jpeg-turbo/config \
	-I$(TOPDIR)/libs/jpeg-turbo/upstream/src \
	-I$(TOPDIR)/libs/jpeg-turbo/upstream/simd \
	-I$(TOPDIR)/libs/jpeg-turbo/upstream/simd/arm \
	-isystem $(shell $(CC) -print-file-name=include) -fPIC -fno-lto \
	-ffunction-sections -fdata-sections \
	-DNO_GETENV -Wno-unused-function -Wno-unused-parameter \
	-Wno-sign-compare -Wno-missing-field-initializers $(stack-unlimited)

$(O)/libs/jpeg-turbo/builtin.a: $(jpeg-turbo-objects)
