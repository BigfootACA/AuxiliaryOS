include $(TOPDIR)/libc/crypt/Makefile
include $(TOPDIR)/libc/ctype/Makefile
include $(TOPDIR)/libc/error/Makefile
include $(TOPDIR)/libc/extend/Makefile
include $(TOPDIR)/libc/memory/Makefile
include $(TOPDIR)/libc/multibyte/Makefile
include $(TOPDIR)/libc/print/Makefile
include $(TOPDIR)/libc/regex/Makefile
include $(TOPDIR)/libc/string/Makefile
target-libc += $(O)/libc/implement.c.o
target-libc += $(O)/libc/libgcc.c.o
target-libc += $(O)/libc/udivti3.c.o
# PIC so the same objects can be linked into user libc.so.
target-flags-libc += -fPIC
# Static libgcc helpers stay hidden behind an LTO shared-library link.
ifneq ($(filter arm arm64,$(ARCH)),)
target-flags-libc += -fno-lto
endif
ifeq ($(TOOLCHAIN_HALF_FLOAT_STUBS),1)
target-flags-libc-libgcc.c.o += -DTOOLCHAIN_HALF_FLOAT_STUBS
endif
$(O)/libc/builtin.a: $(target-libc)
target-kernel += $(O)/libc/builtin.a
target += $(O)/libc/builtin.a
