include $(if $(CONFIG_ATA),$(TOPDIR)/kernel/drivers/storage/ata/Makefile)
include $(TOPDIR)/kernel/drivers/storage/block/Makefile
include $(if $(CONFIG_VDISK),$(TOPDIR)/kernel/drivers/storage/vdisk/Makefile)
include $(TOPDIR)/kernel/drivers/storage/dm/Makefile
target-kernel-drivers-storage += $(O)/kernel/drivers/storage/userdata-keymint-runtime.c.o
include $(TOPDIR)/kernel/drivers/storage/eeprom/Makefile
include $(if $(CONFIG_MMC),$(TOPDIR)/kernel/drivers/storage/mmc/Makefile)
include $(if $(CONFIG_MTD),$(TOPDIR)/kernel/drivers/storage/mtd/Makefile)
include $(if $(CONFIG_BLK_DEV_NVME),$(TOPDIR)/kernel/drivers/storage/nvme/Makefile)
include $(TOPDIR)/kernel/drivers/storage/scsi/Makefile
include $(if $(CONFIG_UFS),$(TOPDIR)/kernel/drivers/storage/ufs/Makefile)
target-kernel-drivers-storage += $(O)/kernel/drivers/storage/rpmb.c.o
target-kernel-drivers-storage += $(O)/kernel/drivers/storage/userdata-key.c.o
target-kernel-drivers-storage += $(O)/kernel/drivers/storage/userdata-key-provision.c.o
$(O)/kernel/drivers/storage/builtin.a: $(target-kernel-drivers-storage)
target-kernel-drivers += $(O)/kernel/drivers/storage/builtin.a
