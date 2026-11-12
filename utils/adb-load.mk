# SPDX-License-Identifier: LGPL-3.0-or-later
# make -f Makefile -f utils/adb-load.mk O=... adb-load
$(O)/user/adb-load.c.o: $(TOPDIR)/utils/adb-load.c $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) $(target-flags-user) -c $< -o $@

$(O)/user/adb-load.elf: $(O)/user/adb-load.c.o

.PHONY: adb-load
adb-load: $(O)/user/adb-load.elf
