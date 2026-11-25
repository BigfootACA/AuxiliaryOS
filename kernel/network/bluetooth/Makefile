target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/hci_core.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/hci_peripheral.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/hci_sync.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/hci_event.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/hci_conn.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/hci_bus.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/hci_acl.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/l2cap_core.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/smp_crypto.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/smp.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/smp_peripheral.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/mgmt.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/hid_profile.c.o
target-kernel-network-bluetooth += $(O)/kernel/network/bluetooth/profile_transport.c.o
$(O)/kernel/network/bluetooth/smp_crypto.c.o: $(TOPDIR)/kernel/network/bluetooth/smp_crypto.c $(TOPDIR)/kernel/network/bluetooth/Makefile $(O)/include/config.h $(build-options-stamp)
	@mkdir -p $(@D)
	$(CC) $(default-incs) $(default-ccflags) $(default-cflags) -MMD -c $< -o $@
$(O)/kernel/network/bluetooth/builtin.a: $(target-kernel-network-bluetooth)
target-kernel-network += $(O)/kernel/network/bluetooth/builtin.a
