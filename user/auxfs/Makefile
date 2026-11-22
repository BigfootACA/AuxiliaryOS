target-user-auxfs += $(O)/user/auxfs/main.c.o
target-user-auxfs += $(O)/user/auxfs/floor.c.o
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

target-user-auxfs-floor-selftest := $(O)/user/auxfs/tests/floor.c.o
ifneq ($(wildcard $(TOPDIR)/user/auxfs/floor.c),)
target-user-auxfs-floor-selftest += $(O)/user/auxfs/floor.c.o
target-flags-user-auxfs-tests-floor.c.o += -DAUXFS_FLOOR_TEST_SPLIT_READER
else
target-user-auxfs-floor-selftest += \
	$(O)/user/auxfs/catalog.c.o \
	$(O)/user/auxfs/files.c.o \
	$(O)/user/auxfs/provider.c.o \
	$(O)/user/auxfs/transport.c.o \
	$(O)/user/auxfs/fuse.c.o \
	$(O)/user/auxfs/reply.c.o \
	$(O)/user/auxfs/mount-proxy.c.o
endif
target-user-auxfs-floor-selftest += \
	$(O)/user/libauxinstall.a $(O)/libs/monocypher/builtin.a
$(O)/user/auxfs-floor-selftest.elf: $(target-user-auxfs-floor-selftest) \
	$(O)/user/libc.so
target-user += $(O)/user/auxfs-floor-selftest.elf
target-user += $(O)/user/auxfs-floor-selftest.stripped.elf

target-user-auxfs-fuse-selftest += $(O)/user/auxfs/tests/fuse-reply.c.o
target-user-auxfs-fuse-selftest += $(O)/user/auxfs/reply.c.o
$(O)/user/auxfs-fuse-selftest.elf: $(target-user-auxfs-fuse-selftest) \
	$(O)/user/libc.so

auxfs-mount-proxy-test-flags := \
	-DAUXINSTALL_MOUNT_ENDPOINT=\"auxfs.mount-proxy.selftest\"
target-flags-user-auxfs-tests-mount-proxy.c.o += $(auxfs-mount-proxy-test-flags)
target-flags-user-auxfs-tests-mount-proxy-impl.c.o += $(auxfs-mount-proxy-test-flags)
target-user-auxfs-mount-proxy-selftest += \
	$(O)/user/auxfs/tests/mount-proxy.c.o
target-user-auxfs-mount-proxy-selftest += $(O)/user/auxfs/tests/mount-proxy-impl.c.o
$(O)/user/auxfs-mount-proxy-selftest.elf: \
	$(target-user-auxfs-mount-proxy-selftest) $(O)/user/libc.so

target-user-auxfs-catalog-selftest += $(O)/user/auxfs/tests/catalog.c.o
target-user-auxfs-catalog-selftest += $(O)/user/auxfs/catalog.c.o
$(O)/user/auxfs-catalog-selftest.elf: \
	$(target-user-auxfs-catalog-selftest) $(O)/user/libc.so \
	$(O)/user/libauxinstall.a $(O)/libs/monocypher/builtin.a

target-user-auxfs-files-selftest += $(O)/user/auxfs/tests/files.c.o
target-user-auxfs-files-selftest += $(O)/user/auxfs/catalog.c.o
target-user-auxfs-files-selftest += $(O)/user/auxfs/files.c.o
$(O)/user/auxfs-files-selftest.elf: \
	$(target-user-auxfs-files-selftest) $(O)/user/libc.so \
	$(O)/user/libauxinstall.a $(O)/libs/monocypher/builtin.a

target-user-auxfs-transport-selftest += $(O)/user/auxfs/tests/transport.c.o
target-user-auxfs-transport-selftest += $(O)/user/auxfs/transport.c.o
$(O)/user/auxfs-transport-selftest.elf: \
	$(target-user-auxfs-transport-selftest) $(O)/user/libc.so

target-user-auxfs-provider-selftest := \
	$(O)/user/auxfs/tests/provider.c.o \
	$(O)/user/auxfs/provider.c.o \
	$(O)/user/auxfs/catalog.c.o \
	$(O)/user/auxfs/files.c.o \
	$(O)/user/auxfs/transport.c.o
target-flags-user-auxfs-provider.c.o += -fno-lto
target-flags-user-auxfs-tests-provider.c.o += \
	-I$(TOPDIR)/libs/monocypher/upstream/src \
	-I$(TOPDIR)/libs/monocypher/upstream/src/optional
$(O)/user/auxfs/tests/provider.c.o: $(O)/include/auxinstall-vectors.h
$(O)/user/auxfs-provider-selftest.elf: $(target-user-auxfs-provider-selftest) \
	$(O)/user/libc.so $(O)/user/libauxinstall.a \
	$(O)/libs/monocypher/builtin.a
target-flags-user-auxfs-provider-selftest.elf += \
	-Wl,--wrap=aux_install_wipe
target-user += $(O)/user/auxfs-provider-selftest.stripped.elf
