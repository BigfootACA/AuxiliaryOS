target-kernel-kexec-linux += $(O)/kernel/kexec/linux/status.c.o
target-kernel-kexec-linux += $(O)/kernel/kexec/linux/object.c.o
ifeq ($(ARCH),arm64)
target-kernel-kexec-linux += $(O)/kernel/kexec/linux/manager.c.o
target-kernel-kexec-linux += $(O)/kernel/kexec/linux/uapi.c.o
target-kernel-kexec-linux += $(O)/kernel/kexec/linux/buffers.c.o
target-kernel-kexec-linux += $(O)/kernel/kexec/linux/segments.c.o
target-kernel-kexec-linux += $(O)/kernel/kexec/linux/layout.c.o
target-kernel-kexec-linux += $(O)/kernel/kexec/linux/file.c.o
target-kernel-kexec-linux += $(O)/kernel/kexec/linux/arm64-backend.c.o
else
target-kernel-kexec-linux += $(O)/kernel/kexec/linux/unsupported.c.o
endif
$(O)/kernel/kexec/linux/builtin.a: $(target-kernel-kexec-linux)
target-kernel-kexec += $(O)/kernel/kexec/linux/builtin.a
