# Mini-XML 3.3 from simple-init, with config/construct adapters and fd read
# status reporting, as a shared library for userspace.

target-libs-mxml := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(sort $(wildcard $(TOPDIR)/libs/mxml/mxml-*.c)))
$(O)/libs/mxml/builtin.a: $(target-libs-mxml)

target-flags-libs-mxml += \
	-fPIC \
	-DUSER \
	-I$(TOPDIR)/libs/mxml \
	-Wno-unused-parameter \
	-Wno-sign-compare \
	-Wno-implicit-fallthrough \
	-Wno-undef
# Reading a file keeps a 4 KiB buffer on the stack (thread default 256 KiB),
# so like stb's GIF loader it is built outside LTO with a matching stack bound.
target-flags-libs-mxml += -fno-lto $(call stack-limit,16384)

target-flags-user-libmxml.so += \
	-Wl,-soname,libmxml.so \
	-Wl,--hash-style=sysv

$(O)/user/libmxml.so: $(target-libs-mxml) $(O)/user/libc.so
target-user += $(O)/user/libmxml.stripped.so
