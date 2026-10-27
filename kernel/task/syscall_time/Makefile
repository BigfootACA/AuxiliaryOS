target-kernel-task-syscall_time += $(O)/kernel/task/syscall_time/realtime-clock.c.o
target-kernel-task-syscall_time += $(O)/kernel/task/syscall_time/clocks.c.o
target-kernel-task-syscall_time += $(O)/kernel/task/syscall_time/discipline.c.o
ifneq ($(filter arm64 x86_64,$(ARCH)),)
target-kernel-task-syscall_time += $(O)/kernel/task/syscall_time/timeofday64.c.o
endif
