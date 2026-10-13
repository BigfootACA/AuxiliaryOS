target-kernel-task-signal += $(O)/kernel/task/signal/core.c.o
target-kernel-task-signal += $(O)/kernel/task/signal/delivery.c.o
ifeq ($(ARCH),arm64)
target-kernel-task-signal += $(O)/kernel/task/signal/frame-aarch64.c.o
else ifeq ($(ARCH),arm)
target-kernel-task-signal += $(O)/kernel/task/signal/frame-arm.c.o
endif
