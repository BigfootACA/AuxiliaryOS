include $(TOPDIR)/kernel/fs/core/Makefile
include $(TOPDIR)/kernel/fs/crypto/Makefile
include $(TOPDIR)/kernel/fs/kifs/Makefile
include $(TOPDIR)/kernel/fs/procfs/Makefile
include $(TOPDIR)/kernel/fs/tmpfs/Makefile
include $(TOPDIR)/kernel/fs/devtmpfs/Makefile
include $(TOPDIR)/kernel/fs/sysfs/Makefile
include $(TOPDIR)/kernel/fs/cgroup/Makefile
include $(TOPDIR)/kernel/fs/cpio/Makefile
include $(TOPDIR)/kernel/fs/pipe/Makefile
include $(if $(CONFIG_FAT_FS),$(TOPDIR)/kernel/fs/fat/Makefile)
include $(if $(CONFIG_EXT4_FS),$(TOPDIR)/kernel/fs/ext4/Makefile)
include $(TOPDIR)/kernel/fs/optical/Makefile
include $(if $(CONFIG_ISO9660_FS),$(TOPDIR)/kernel/fs/iso9660/Makefile)
include $(if $(CONFIG_EROFS_FS),$(TOPDIR)/kernel/fs/erofs/Makefile)
include $(if $(CONFIG_EXFAT_FS),$(TOPDIR)/kernel/fs/exfat/Makefile)
include $(if $(CONFIG_NTFS_FS),$(TOPDIR)/kernel/fs/ntfs/Makefile)
include $(if $(CONFIG_F2FS_FS),$(TOPDIR)/kernel/fs/f2fs/Makefile)
include $(if $(CONFIG_UDF_FS),$(TOPDIR)/kernel/fs/udf/Makefile)
include $(if $(CONFIG_9P_FS),$(TOPDIR)/kernel/fs/9p/Makefile)
include $(if $(CONFIG_VIRTIO_FS),$(TOPDIR)/kernel/fs/virtio-fs/Makefile)
include $(if $(CONFIG_FUSE_FS),$(TOPDIR)/kernel/fs/fuse/Makefile)
include $(if $(CONFIG_ZIP_FS),$(TOPDIR)/kernel/fs/zipfs/Makefile)
$(O)/kernel/fs/builtin.a: $(target-kernel-fs)
target-kernel += $(O)/kernel/fs/builtin.a
