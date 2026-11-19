# libmkfs: public formatter and filesystem backend policy.

target-user-libmkfs += $(O)/user/libmkfs/mkfs.c.o
target-flags-user-libmkfs.so += -Wl,-soname,libmkfs.so
target-flags-user-libmkfs += -fPIC -DUSER -I$(TOPDIR)/user/libmkfs

$(O)/user/libmkfs.so: $(target-user-libmkfs) $(O)/user/libc.so
target-user += $(O)/user/libmkfs.stripped.so
