include $(TOPDIR)/kernel/virt/core/Makefile
include $(TOPDIR)/kernel/virt/devices/Makefile
target-kernel-virt += $(target-kernel-virt-core)
ifeq ($(ARCH),arm64)
include $(TOPDIR)/kernel/virt/arm64/Makefile
target-kernel-virt += $(target-kernel-virt-arm64)
include $(TOPDIR)/kernel/virt/kvm/Makefile
target-kernel-virt += $(target-kernel-virt-kvm)
include $(TOPDIR)/kernel/virt/gunyah/Makefile
target-kernel-virt += $(target-kernel-virt-gunyah)
endif
$(O)/kernel/virt/builtin.a: $(target-kernel-virt)
target-kernel += $(O)/kernel/virt/builtin.a
