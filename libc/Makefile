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
# PIC so the same objects can be linked into user libc.so.
target-flags-libc += -fPIC
$(O)/libc/builtin.a: $(target-libc)
target-kernel += $(O)/libc/builtin.a
target += $(O)/libc/builtin.a
