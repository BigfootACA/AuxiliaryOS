# vhdmap: map a VHDX on a mounted f2fs volume to a device mapper disk.
target-user-vhdmap += $(O)/user/vhdmap/main.c.o
target-user-vhdmap += $(O)/user/vhdmap/vhdx.c.o
target-user-vhdmap += $(O)/user/vhdmap/follow.c.o
target-user-vhdmap += $(O)/user/libconf.so
ifeq ($(TEST_FIXTURES),1)
target-user-vhdmap += $(O)/user/vhdmap/selftest.c.o
target-flags-user-vhdmap += -DVHDMAP_SELFTEST
endif

$(O)/user/vhdmap.elf: $(target-user-vhdmap)
target-user += $(O)/user/vhdmap.stripped.elf
