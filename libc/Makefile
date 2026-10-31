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
target-libc += $(O)/libc/udivti3.c.o
ifneq ($(filter riscv32,$(ARCH)),)
target-libc += $(O)/libc/libgcc.c.o
endif
# PIC so the same objects can be linked into user libc.so.
target-flags-libc += -fPIC
# Static libgcc helpers stay hidden behind an LTO shared-library link.
ifneq ($(filter arm arm64,$(ARCH)),)
target-flags-libc += -fno-lto
endif
$(O)/libc/builtin.a: $(target-libc)
target-kernel += $(O)/libc/builtin.a
target += $(O)/libc/builtin.a
