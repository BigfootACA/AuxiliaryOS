target-kernel-uefi-providers += $(O)/kernel/uefi/providers/core.c.o
target-kernel-uefi-providers += $(O)/kernel/uefi/providers/handoff.c.o
target-kernel-uefi-providers += $(O)/kernel/uefi/providers/arguments.c.o
target-kernel-uefi-providers += $(O)/kernel/uefi/providers/invocation.c.o
target-kernel-uefi-providers += $(O)/kernel/uefi/providers/discovery.c.o
include $(TOPDIR)/kernel/uefi/providers/block/Makefile
include $(TOPDIR)/kernel/uefi/providers/filesystem/Makefile
include $(TOPDIR)/kernel/uefi/providers/console/Makefile
include $(TOPDIR)/kernel/uefi/providers/input/Makefile
include $(TOPDIR)/kernel/uefi/providers/display/Makefile
include $(TOPDIR)/kernel/uefi/providers/hii/Makefile
include $(TOPDIR)/kernel/uefi/providers/rng/Makefile
include $(TOPDIR)/kernel/uefi/providers/smbios/Makefile
include $(TOPDIR)/kernel/uefi/providers/hash2/Makefile
include $(TOPDIR)/kernel/uefi/providers/hash/Makefile
include $(TOPDIR)/kernel/uefi/providers/reset-notification/Makefile
include $(TOPDIR)/kernel/uefi/providers/memory-attribute/Makefile
include $(TOPDIR)/kernel/uefi/providers/firmware-volume/Makefile
include $(TOPDIR)/kernel/uefi/providers/decompress/Makefile
include $(TOPDIR)/kernel/uefi/providers/dxe/Makefile
include $(TOPDIR)/kernel/uefi/providers/security/Makefile
include $(TOPDIR)/kernel/uefi/providers/metronome/Makefile
include $(TOPDIR)/kernel/uefi/providers/cpu-arch/Makefile
include $(TOPDIR)/kernel/uefi/providers/timer/Makefile
include $(TOPDIR)/kernel/uefi/providers/timestamp/Makefile
include $(TOPDIR)/kernel/uefi/providers/initrd/Makefile
include $(TOPDIR)/kernel/uefi/providers/dt-fixup/Makefile
include $(TOPDIR)/kernel/uefi/providers/tcg2/Makefile
include $(TOPDIR)/kernel/uefi/providers/bluetooth-hc/Makefile
include $(TOPDIR)/kernel/uefi/providers/bluetooth-config/Makefile
include $(TOPDIR)/kernel/uefi/providers/bluetooth-io/Makefile
include $(TOPDIR)/kernel/uefi/providers/bluetooth-attribute/Makefile
include $(TOPDIR)/kernel/uefi/providers/unicode-collation/Makefile
include $(TOPDIR)/kernel/uefi/providers/mp-services/Makefile
include $(TOPDIR)/kernel/uefi/providers/wifi/Makefile
include $(TOPDIR)/kernel/uefi/providers/network/Makefile
include $(TOPDIR)/kernel/uefi/providers/device-path/Makefile
$(O)/kernel/uefi/providers/builtin.a: $(target-kernel-uefi-providers)
target-kernel-uefi += $(O)/kernel/uefi/providers/builtin.a
