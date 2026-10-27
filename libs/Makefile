include $(TOPDIR)/libs/berkeley-softfloat-3/Makefile
include $(TOPDIR)/libs/optimized-routines/Makefile
include $(TOPDIR)/libs/libfdt/Makefile
include $(TOPDIR)/libs/boot-fdt/Makefile
include $(TOPDIR)/libs/stb/Makefile
include $(TOPDIR)/libs/image/Makefile
include $(TOPDIR)/libs/webp/Makefile
include $(TOPDIR)/libs/jpeg-turbo/Makefile
include $(TOPDIR)/libs/giflib/Makefile
include $(TOPDIR)/libs/libpng/Makefile
include $(TOPDIR)/libs/zlib/Makefile
include $(TOPDIR)/libs/qoi/Makefile
include $(TOPDIR)/libs/uefi-decompress/Makefile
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
include $(TOPDIR)/libs/micropython/Makefile
include $(TOPDIR)/libs/script-math/Makefile
include $(TOPDIR)/libs/hivex/Makefile
include $(TOPDIR)/libs/libbcdedit/Makefile
include $(TOPDIR)/libs/compress/Makefile
include $(TOPDIR)/libs/tinycc/Makefile
include $(TOPDIR)/libs/wamr/Makefile
include $(TOPDIR)/libs/libzip/Makefile
$(O)/libs/builtin.a: $(target-libs)
target-kernel += $(O)/libs/builtin.a
target += $(O)/libs/builtin.a

.PHONY: libs-selftest
libs-selftest: mbedtls-config-selftest libfdt-selftest
	@sh $(TOPDIR)/utils/test-libs-pins.sh
ifeq ($(ARCH),arm)
libs-selftest: softfloat-selftest
endif
