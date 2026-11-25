target-kernel-network += $(O)/kernel/network/wireguard/device.c.o
target-kernel-network += $(O)/kernel/network/wireguard/noise.c.o
target-kernel-network += $(O)/kernel/network/wireguard/bus.c.o
target-kernel-network += $(O)/kernel/network/wireguard/monocypher.c.o

target-flags-kernel-network-wireguard += -I$(TOPDIR)/libs/monocypher/upstream/src
wg-monocypher-flags := -include $(TOPDIR)/libs/monocypher/compat.h
ifeq ($(ARCH),arm64)
wg-monocypher-flags += -mgeneral-regs-only
endif

$(O)/kernel/network/wireguard/monocypher.c.o: $(TOPDIR)/libs/monocypher/upstream/src/monocypher.c \
	$(TOPDIR)/libs/monocypher/compat.h $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) $(wg-monocypher-flags) -MMD -c $< -o $@
