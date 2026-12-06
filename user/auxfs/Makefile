target-user-auxfs += $(O)/user/auxfs/main.c.o
target-user-auxfs += $(O)/user/auxfs/catalog.c.o
target-user-auxfs += $(O)/user/auxfs/files.c.o
target-user-auxfs += $(O)/user/auxfs/provider.c.o
target-user-auxfs += $(O)/user/auxfs/transport.c.o
target-user-auxfs += $(O)/user/auxfs/fuse.c.o
target-user-auxfs += $(O)/user/auxfs/reply.c.o
target-user-auxfs += $(O)/user/auxfs/mount-proxy.c.o
target-flags-user-auxfs.elf += -fno-inline
target-flags-user-libauxinstall-manifest.c.o += -fno-lto
$(O)/user/auxfs.elf: $(target-user-auxfs) $(O)/user/libc.so \
	$(O)/user/libauxinstall.a $(O)/libs/monocypher/builtin.a
target-user += $(O)/user/auxfs.stripped.elf

target-user-auxfs-fuse-selftest += $(O)/user/auxfs/tests/fuse-reply.c.o
target-user-auxfs-fuse-selftest += $(O)/user/auxfs/reply.c.o
$(O)/user/auxfs-fuse-selftest.elf: $(target-user-auxfs-fuse-selftest) \
	$(O)/user/libc.so

target-user-auxfs-mount-proxy-selftest += \
	$(O)/user/auxfs/tests/mount-proxy.c.o
target-user-auxfs-mount-proxy-selftest += $(O)/user/auxfs/mount-proxy.c.o
$(O)/user/auxfs-mount-proxy-selftest.elf: \
	$(target-user-auxfs-mount-proxy-selftest) $(O)/user/libc.so
