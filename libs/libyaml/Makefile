# libyaml 0.2.5, unmodified but for src/config.h, as a shared library for userspace.

target-libs-libyaml := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(sort $(wildcard $(TOPDIR)/libs/libyaml/upstream/src/*.c)))

target-flags-libs-libyaml += \
	-fPIC \
	-DUSER \
	-DHAVE_CONFIG_H=1 \
	-I$(TOPDIR)/libs/libyaml/upstream/include \
	-I$(TOPDIR)/libs/libyaml/upstream/src \
	-iquote$(TOPDIR)/libs/libyaml/src \
	-Wno-unused-parameter \
	-Wno-unused-value \
	-Wno-sign-compare \
	-Wno-implicit-fallthrough

target-flags-user-libyaml.so += \
	-Wl,-soname,libyaml.so \
	-Wl,--hash-style=sysv

$(O)/user/libyaml.so: $(target-libs-libyaml) $(O)/user/libc.so
target-user += $(O)/user/libyaml.stripped.so
