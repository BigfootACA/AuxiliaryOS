include $(TOPDIR)/libs/berkeley-softfloat-3/Makefile
include $(TOPDIR)/libs/optimized-routines/Makefile
include $(TOPDIR)/libs/libfdt/Makefile
include $(TOPDIR)/libs/stb/Makefile
include $(TOPDIR)/libs/webp/Makefile
include $(TOPDIR)/libs/jpeg-turbo/Makefile
include $(TOPDIR)/libs/giflib/Makefile
include $(TOPDIR)/libs/libpng/Makefile
include $(TOPDIR)/libs/zlib/Makefile
include $(TOPDIR)/libs/qoi/Makefile
include $(TOPDIR)/libs/mbedtls/Makefile
include $(TOPDIR)/libs/monocypher/Makefile
include $(TOPDIR)/libs/freetype2/Makefile
include $(TOPDIR)/libs/nanosvg/Makefile
include $(TOPDIR)/libs/lvgl/Makefile
include $(TOPDIR)/libs/libyaml/Makefile
include $(TOPDIR)/libs/cjson/Makefile
include $(TOPDIR)/libs/mxml/Makefile
include $(TOPDIR)/libs/libtsm/Makefile
include $(TOPDIR)/libs/quickjs/Makefile
include $(TOPDIR)/libs/lua/Makefile
ifeq ($(CONFIG_SCRIPT_MICROPYTHON),y)
include $(TOPDIR)/libs/micropython/Makefile
endif
include $(TOPDIR)/libs/hivex/Makefile
include $(TOPDIR)/libs/tinycc/Makefile
include $(TOPDIR)/libs/wamr/Makefile
include $(TOPDIR)/libs/libzip/Makefile
include $(TOPDIR)/libs/acpica/Makefile
libs-output-vars := target-libs $(filter target-libs-%,$(.VARIABLES)) \
	$(filter %-objects,$(.VARIABLES))
libs-output-targets := $(sort $(foreach var,$(libs-output-vars),$($(var))))
libs-generated-targets := $(filter %.o %.a %.d %.so,$(libs-output-targets))
libs-normalized-targets := $(if $(libs-generated-targets),$(shell realpath -m -- $(libs-generated-targets)))
libs-stray-targets := $(filter-out $(build-dir-real)/%,$(libs-normalized-targets))
ifneq ($(libs-stray-targets),)
$(error libs: generated targets must stay under O: $(libs-stray-targets))
endif
libs-object-targets := $(filter $(O)/libs/%.o,$(libs-generated-targets))
.PRECIOUS: $(libs-object-targets)
$(TOPDIR)/libs/%.o libs/%.o: $(O)/libs/%.o ;
$(TOPDIR)/libs/%.a libs/%.a: $(O)/libs/%.a ;
$(O)/libs/builtin.a: $(target-libs)
target-kernel += $(O)/libs/builtin.a
target += $(O)/libs/builtin.a

.PHONY: libs-selftest out-of-tree-selftest
libs-selftest: mbedtls-config-selftest libfdt-selftest out-of-tree-selftest
	@sh $(TOPDIR)/utils/test-libs-pins.sh
out-of-tree-selftest:
	@$(TOPDIR)/utils/test-out-of-tree-build.sh
ifeq ($(ARCH),arm)
libs-selftest: softfloat-selftest
endif
