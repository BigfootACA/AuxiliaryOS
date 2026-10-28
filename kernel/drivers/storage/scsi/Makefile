include $(if $(CONFIG_SCSI_USB),$(TOPDIR)/kernel/drivers/storage/scsi/usb-storage/Makefile)
include $(if $(CONFIG_SCSI_USB),$(TOPDIR)/kernel/drivers/storage/scsi/usb-uas/Makefile)
include $(if $(CONFIG_SCSI_VIRTIO),$(TOPDIR)/kernel/drivers/storage/scsi/virtio-scsi/Makefile)
include $(if $(CONFIG_SCSI_PVSCSI),$(TOPDIR)/kernel/drivers/storage/scsi/pvscsi/Makefile)
include $(if $(CONFIG_SCSI_ESP),$(TOPDIR)/kernel/drivers/storage/scsi/esp/Makefile)
include $(if $(CONFIG_SCSI_SYM),$(TOPDIR)/kernel/drivers/storage/scsi/sym/Makefile)
include $(if $(CONFIG_SCSI_MEGARAID),$(TOPDIR)/kernel/drivers/storage/scsi/megaraid/Makefile)
include $(if $(CONFIG_SCSI_MPTSAS),$(TOPDIR)/kernel/drivers/storage/scsi/mptsas/Makefile)
include $(if $(CONFIG_SCSI_DC390),$(TOPDIR)/kernel/drivers/storage/scsi/dc390/Makefile)

target-kernel-drivers-storage-scsi += $(O)/kernel/drivers/storage/scsi/core.c.o
target-kernel-drivers-storage-scsi += $(O)/kernel/drivers/storage/scsi/command.c.o
target-kernel-drivers-storage-scsi += $(O)/kernel/drivers/storage/scsi/readonly.c.o
target-kernel-drivers-storage-scsi += $(O)/kernel/drivers/storage/scsi/scan.c.o
target-kernel-drivers-storage-scsi += $(O)/kernel/drivers/storage/scsi/scsi-disk.c.o
obj-y :=
obj-$(CONFIG_SCSI_USB) += usb-storage/builtin.a usb-uas/builtin.a
target-kernel-drivers-storage-scsi += $(addprefix $(O)/kernel/drivers/storage/scsi/,$(obj-y))
$(O)/kernel/drivers/storage/scsi/builtin.a: $(target-kernel-drivers-storage-scsi)
target-kernel-drivers-storage += $(O)/kernel/drivers/storage/scsi/builtin.a
