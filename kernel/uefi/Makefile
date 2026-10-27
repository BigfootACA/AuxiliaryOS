include $(TOPDIR)/kernel/uefi/lib/Makefile
include $(TOPDIR)/kernel/uefi/loader/Makefile
include $(TOPDIR)/kernel/uefi/runtime/Makefile
ifneq ($(ARCH),x86_64)
include $(TOPDIR)/kernel/uefi/domain/Makefile
include $(TOPDIR)/kernel/uefi/dxe/Makefile
include $(TOPDIR)/kernel/uefi/protocols/Makefile
include $(TOPDIR)/kernel/uefi/providers/Makefile
include $(TOPDIR)/kernel/uefi/execution/Makefile
include $(TOPDIR)/kernel/uefi/retained/Makefile
endif
$(O)/kernel/uefi/builtin.a: $(target-kernel-uefi)
target-kernel += $(O)/kernel/uefi/builtin.a
