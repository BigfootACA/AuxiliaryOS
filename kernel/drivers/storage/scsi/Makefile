include $(TOPDIR)/kernel/drivers/storage/scsi/usb-storage/Makefile
include $(TOPDIR)/kernel/drivers/storage/scsi/usb-uas/Makefile
include $(TOPDIR)/kernel/drivers/storage/scsi/virtio-scsi/Makefile
include $(TOPDIR)/kernel/drivers/storage/scsi/pvscsi/Makefile
include $(TOPDIR)/kernel/drivers/storage/scsi/esp/Makefile
include $(TOPDIR)/kernel/drivers/storage/scsi/sym/Makefile
include $(TOPDIR)/kernel/drivers/storage/scsi/megaraid/Makefile
include $(TOPDIR)/kernel/drivers/storage/scsi/mptsas/Makefile
include $(TOPDIR)/kernel/drivers/storage/scsi/dc390/Makefile

target-kernel-drivers-storage-scsi += $(O)/kernel/drivers/storage/scsi/core.c.o
target-kernel-drivers-storage-scsi += $(O)/kernel/drivers/storage/scsi/command.c.o
target-kernel-drivers-storage-scsi += $(O)/kernel/drivers/storage/scsi/scan.c.o
target-kernel-drivers-storage-scsi += $(O)/kernel/drivers/storage/scsi/scsi-disk.c.o
target-kernel-drivers-storage-scsi += $(O)/kernel/drivers/storage/scsi/usb-storage/builtin.a
target-kernel-drivers-storage-scsi += $(O)/kernel/drivers/storage/scsi/usb-uas/builtin.a
$(O)/kernel/drivers/storage/scsi/builtin.a: $(target-kernel-drivers-storage-scsi)
target-kernel-drivers-storage += $(O)/kernel/drivers/storage/scsi/builtin.a
