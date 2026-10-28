required-symbols += linux_head
required-symbols += mm_mmu_init mm_mmu_update mmu_map_virt_to_phy
default-qemu-flags += -kernel $(O)/kernel.kern
default-qemu-flags += -initrd $(O)/initramfs.cpio
default-qemu-flags += -append "loglevel=6"
target-qemu += $(O)/kernel.kern $(O)/initramfs.cpio
