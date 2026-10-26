include $(TOPDIR)/kernel/ipc/ipcbus/Makefile
target-kernel-ipc += $(target-kernel-ipc-ipcbus)
target-kernel-ipc += $(O)/kernel/ipc/kconf.c.o
target-kernel-ipc += $(O)/kernel/ipc/kobject-bus.c.o
target-kernel-ipc += $(O)/kernel/ipc/uevent.c.o
$(O)/kernel/ipc/builtin.a: $(target-kernel-ipc)
target-kernel += $(O)/kernel/ipc/builtin.a
