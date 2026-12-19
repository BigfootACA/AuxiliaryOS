# Charger boot needs the platform providers behind the gauge, panel and key.
# Keep storage controllers used to fetch remote processor firmware.
target-flags-kernel-drivers += -DNORMAL_BOOT_DRIVER
charger-providers := base bus connections pci power rtc serial thermal virtio watchdog \
	remoteproc sensors soc interaction-display interaction-input-core \
	interaction-input-button interaction-input-virtio-input storage-eeprom \
	storage-block storage-mmc storage-ufs storage-scsi-core.c.o usb-core usb-dwc3 \
	usb-chipidea usb-musb usb-gadget usb-role-gpio usb-typec usb-ulpi \
	misc-sram.c.o
$(foreach provider,$(charger-providers),\
	$(eval target-flags-kernel-drivers-$(provider) += -DCHARGER_BOOT_PROVIDER))

include $(TOPDIR)/kernel/drivers/base/Makefile
include $(TOPDIR)/kernel/drivers/misc/Makefile
include $(TOPDIR)/kernel/drivers/connections/Makefile
include $(TOPDIR)/kernel/drivers/crypt/Makefile
include $(TOPDIR)/kernel/drivers/storage/Makefile
include $(TOPDIR)/kernel/drivers/soc/Makefile
include $(TOPDIR)/kernel/drivers/gpu/Makefile
include $(TOPDIR)/kernel/drivers/sensors/Makefile
include $(TOPDIR)/kernel/drivers/interaction/Makefile
include $(TOPDIR)/kernel/drivers/radio/Makefile
include $(TOPDIR)/kernel/drivers/perf/Makefile
include $(TOPDIR)/kernel/drivers/power/Makefile
include $(TOPDIR)/kernel/drivers/bus/Makefile
include $(TOPDIR)/kernel/drivers/watchdog/Makefile
include $(TOPDIR)/kernel/drivers/thermal/Makefile
include $(TOPDIR)/kernel/drivers/usb/Makefile
include $(TOPDIR)/kernel/drivers/virtio/Makefile
include $(TOPDIR)/kernel/drivers/media/Makefile
include $(TOPDIR)/kernel/drivers/sound/Makefile
include $(TOPDIR)/kernel/drivers/pci/Makefile
include $(TOPDIR)/kernel/drivers/ipack/Makefile
include $(TOPDIR)/kernel/drivers/serial/Makefile
include $(TOPDIR)/kernel/drivers/rtc/Makefile
include $(TOPDIR)/kernel/drivers/remoteproc/Makefile
include $(TOPDIR)/kernel/drivers/net/Makefile
include $(TOPDIR)/kernel/drivers/acpi.mk
$(O)/kernel/drivers/builtin.a: $(target-kernel-drivers)
target-kernel += $(O)/kernel/drivers/builtin.a
