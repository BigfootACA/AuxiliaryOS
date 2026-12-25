# libmkfs: public formatter and filesystem backend policy.

target-user-libmkfs += $(O)/user/libmkfs/api.c.o
target-user-libmkfs += $(O)/user/libmkfs/disk.c.o
target-user-libmkfs += $(O)/user/libmkfs/exfat.c.o
target-user-libmkfs += $(O)/user/libmkfs/exfat-upcase.S.o
$(O)/user/libmkfs/exfat-upcase.S.o: $(TOPDIR)/user/libmkfs/exfat-upcase.bin
target-user-libmkfs += $(O)/user/libmkfs/f2fs.c.o
target-user-libmkfs += $(O)/user/libmkfs/ext4-checksum.c.o
target-user-libmkfs += $(O)/user/libmkfs/ext4-format.c.o
target-user-libmkfs += $(O)/user/libmkfs/ext4-grow.c.o
target-user-libmkfs += $(O)/user/libmkfs/ext4-resize-inode.c.o
target-flags-user-libmkfs.so += -Wl,-soname,libmkfs.so
target-flags-user-libmkfs += -fPIC -DUSER -I$(TOPDIR)/user/libmkfs

$(O)/user/libmkfs.so: $(target-user-libmkfs) $(O)/user/libext4.so $(O)/user/libc.so
target-user += $(O)/user/libmkfs.stripped.so

$(O)/user/mkfs-api-selftest.elf: $(O)/user/libmkfs/api-test.c.o $(O)/user/libmkfs.so
target-user += $(O)/user/mkfs-api-selftest.stripped.elf

$(O)/user/mkfs-grow-selftest.elf: $(O)/user/libmkfs/ext4-grow-test.c.o $(O)/user/libmkfs.so $(O)/user/libext4.so

$(O)/user/mkfs-format-selftest.elf: $(O)/user/libmkfs/ext4-format-test.c.o $(O)/user/libmkfs.so $(O)/user/libext4.so
target-user += $(O)/user/mkfs-format-selftest.stripped.elf
