# hivex 1.3.24, the C library with a small local iconv adapter.
target-libs-hivex := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(sort $(wildcard $(TOPDIR)/libs/hivex/lib/*.c)))
target-libs-hivex += $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(sort $(wildcard $(TOPDIR)/libs/hivex/gnulib/lib/*.c)))
target-libs-hivex += $(O)/libs/hivex/compat/iconv.c.o

target-flags-libs-hivex += \
	-fPIC \
	-DUSER \
	-I$(TOPDIR)/libs/hivex \
	-I$(TOPDIR)/libs/hivex/include \
	-I$(TOPDIR)/libs/hivex/lib \
	-I$(TOPDIR)/libs/hivex/gnulib/lib \
	-I$(TOPDIR)/libs/hivex/compat \
	-include $(TOPDIR)/libs/hivex/config.h \
	-Wno-unused-parameter \
	-Wno-sign-compare \
	-Wno-strict-overflow

target-flags-libs-hivex-lib += -Wno-undef
target-flags-libs-hivex-gnulib-lib += -Wno-undef

target-flags-user-libhivex.so += \
	-Wl,-soname,libhivex.so \
	-Wl,--hash-style=sysv

$(O)/user/libhivex.so: $(target-libs-hivex) $(O)/user/libc.so
target-user += $(O)/user/libhivex.stripped.so
