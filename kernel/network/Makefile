target-kernel-network += $(O)/kernel/network/netdevice.c.o
target-kernel-network += $(O)/kernel/network/loopback.c.o
target-kernel-network += $(O)/kernel/network/ethernet.c.o
target-kernel-network += $(O)/kernel/network/socket.c.o
target-kernel-network += $(O)/kernel/network/packet.c.o
target-kernel-network += $(O)/kernel/network/ipv4.c.o
target-kernel-network += $(O)/kernel/network/inet_ioctl.c.o
target-kernel-network += $(O)/kernel/network/arp.c.o
target-kernel-network += $(O)/kernel/network/dhcp.c.o
target-kernel-network += $(O)/kernel/network/unix.c.o
target-kernel-network += $(O)/kernel/network/selftest.c.o
include $(TOPDIR)/kernel/network/can/Makefile
include $(TOPDIR)/kernel/network/switchdev/Makefile
$(O)/kernel/network/builtin.a: $(target-kernel-network)
target-kernel += $(O)/kernel/network/builtin.a
