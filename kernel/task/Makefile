target-kernel-task += $(O)/kernel/task/init.c.o
include $(TOPDIR)/kernel/task/sched/Makefile
target-kernel-task += $(target-kernel-task-sched)
target-kernel-task += $(O)/kernel/task/wait.c.o
target-kernel-task += $(O)/kernel/task/sync.c.o
target-kernel-task += $(O)/kernel/task/user.c.o
target-kernel-task += $(O)/kernel/task/fd.c.o
target-kernel-task += $(O)/kernel/task/signal.c.o
target-kernel-task += $(O)/kernel/task/syscall_file.c.o
target-kernel-task += $(O)/kernel/task/syscall_signal.c.o
target-kernel-task += $(O)/kernel/task/syscall_time.c.o
target-kernel-task += $(O)/kernel/task/syscall_poll.c.o
target-kernel-task += $(O)/kernel/task/syscall_epoll.c.o
target-kernel-task += $(O)/kernel/task/syscall_system.c.o
target-kernel-task += $(O)/kernel/task/syscall_socket.c.o
target-kernel-task += $(O)/kernel/task/syscall.c.o
target-kernel-task += $(O)/kernel/task/selftest.c.o
$(O)/kernel/task/builtin.a: $(target-kernel-task)
target-kernel += $(O)/kernel/task/builtin.a
