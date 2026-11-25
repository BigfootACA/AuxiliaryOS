target-kernel-network += $(O)/kernel/network/loopback.c.o
target-kernel-network += $(O)/kernel/network/ethernet.c.o
target-kernel-network += $(O)/kernel/network/gro.c.o
target-kernel-network += $(O)/kernel/network/inet.c.o
target-kernel-network += $(O)/kernel/network/net_namespace.c.o
target-kernel-network += $(O)/kernel/network/random.c.o
include $(TOPDIR)/kernel/network/netdevice/Makefile
include $(TOPDIR)/kernel/network/socket/Makefile
include $(TOPDIR)/kernel/network/packet/Makefile
include $(TOPDIR)/kernel/network/ipv4/Makefile
include $(TOPDIR)/kernel/network/ipv6/Makefile
include $(TOPDIR)/kernel/network/udp/Makefile
include $(TOPDIR)/kernel/network/tcp/Makefile
target-kernel-network += $(O)/kernel/network/inet_ioctl.c.o
include $(TOPDIR)/kernel/network/arp/Makefile
include $(TOPDIR)/kernel/network/link/Makefile
include $(TOPDIR)/kernel/network/unix/Makefile
include $(TOPDIR)/kernel/network/vsock/Makefile
include $(TOPDIR)/kernel/network/can/Makefile
include $(TOPDIR)/kernel/network/alg/Makefile
include $(TOPDIR)/kernel/network/qrtr/Makefile
include $(TOPDIR)/kernel/network/wireless/Makefile
include $(TOPDIR)/kernel/network/ipcbus/Makefile
include $(TOPDIR)/kernel/network/wireguard/Makefile
include $(TOPDIR)/kernel/network/mac80211/Makefile
include $(TOPDIR)/kernel/network/bluetooth/Makefile
include $(TOPDIR)/kernel/network/switchdev/Makefile
$(O)/kernel/network/builtin.a: $(target-kernel-network)
target-kernel += $(O)/kernel/network/builtin.a
network-normal-boot := arp bluetooth can ipv4 ipv6 link mac80211 netdevice packet \
	switchdev tcp udp vsock wireless loopback.c.o
$(foreach subsystem,$(network-normal-boot),\
	$(eval target-flags-kernel-network-$(subsystem) += -DNORMAL_BOOT_DRIVER))
