target-libs-libtsm := $(patsubst $(TOPDIR)/%.c,$(O)/%.c.o,$(sort $(wildcard $(TOPDIR)/libs/libtsm/src/tsm/*.c)))
target-libs-libtsm += $(O)/libs/libtsm/src/shared/shl-htable.c.o
target-libs-libtsm += $(O)/libs/libtsm/external/wcwidth/wcwidth.c.o

target-flags-libs-libtsm += \
	-fPIC -DUSER \
	-I$(TOPDIR)/libs/libtsm/src/tsm \
	-I$(TOPDIR)/libs/libtsm/src/shared \
	-I$(TOPDIR)/libs/libtsm/external \
	-Wno-unused-parameter \
	-Wno-implicit-fallthrough \
	$(call gcc-only,-Wno-old-style-declaration)

target-flags-user-libtsm.so += -Wl,-soname,libtsm.so -Wl,--hash-style=sysv
$(O)/user/libtsm.so: $(target-libs-libtsm) $(O)/user/libc.so
target-user += $(O)/user/libtsm.stripped.so
