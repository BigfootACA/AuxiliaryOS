# libmkfs: public formatter and filesystem backend policy.

target-user-libmkfs += $(O)/user/libmkfs/api.c.o
target-user-libmkfs += $(O)/user/libmkfs/disk.c.o
target-user-libmkfs += $(O)/user/libmkfs/exfat.c.o
target-user-libmkfs += $(O)/user/libmkfs/f2fs.c.o
target-user-libmkfs += $(O)/user/libmkfs/ext4-checksum.c.o
target-flags-user-libmkfs.so += -Wl,-soname,libmkfs.so
target-flags-user-libmkfs += -fPIC -DUSER -I$(TOPDIR)/user/libmkfs

$(O)/user/libmkfs.so: $(target-user-libmkfs) $(O)/user/libc.so
target-user += $(O)/user/libmkfs.stripped.so

$(O)/user/mkfs-api-selftest.elf: $(O)/user/libmkfs/api-test.c.o $(O)/user/libmkfs.so
target-user += $(O)/user/mkfs-api-selftest.stripped.elf
