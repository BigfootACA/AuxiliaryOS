target-kernel-task += $(O)/kernel/task/init.c.o
target-kernel-task += $(O)/kernel/task/environment.c.o
target-kernel-task += $(O)/kernel/task/fs.c.o
include $(TOPDIR)/kernel/task/sched/Makefile
target-kernel-task += $(target-kernel-task-sched)
target-kernel-task += $(O)/kernel/task/wait.c.o
target-kernel-task += $(O)/kernel/task/sync.c.o
target-kernel-task += $(O)/kernel/task/rwsem.c.o
target-kernel-task += $(O)/kernel/task/wait-bit.c.o
include $(TOPDIR)/kernel/task/user/Makefile
target-kernel-task += $(target-kernel-task-user)
target-kernel-task += $(O)/kernel/task/fd.c.o
target-kernel-task += $(O)/kernel/task/pidfd.c.o
target-kernel-task += $(O)/kernel/task/perm.c.o
target-kernel-task += $(O)/kernel/task/perm-acl.c.o
target-kernel-task += $(O)/kernel/task/ktimer.c.o
target-kernel-task += $(O)/kernel/task/kthread.c.o
target-kernel-task += $(O)/kernel/task/workqueue.c.o
target-kernel-task += $(O)/kernel/task/tombstone.c.o
include $(TOPDIR)/kernel/task/syscall_event/Makefile
target-kernel-task += $(target-kernel-task-syscall_event)
include $(TOPDIR)/kernel/task/signal/Makefile
target-kernel-task += $(target-kernel-task-signal)
include $(TOPDIR)/kernel/task/syscall_file/Makefile
target-kernel-task += $(target-kernel-task-syscall_file)
target-kernel-task += $(O)/kernel/task/syscall_signal.c.o
include $(TOPDIR)/kernel/task/syscall_time/Makefile
target-kernel-task += $(target-kernel-task-syscall_time)
target-kernel-task += $(O)/kernel/task/syscall_resource.c.o
include $(TOPDIR)/kernel/task/syscall_poll/Makefile
target-kernel-task += $(target-kernel-task-syscall_poll)
include $(TOPDIR)/kernel/task/syscall_epoll/Makefile
target-kernel-task += $(target-kernel-task-syscall_epoll)
target-kernel-task += $(O)/kernel/task/syscall_system.c.o
target-kernel-task += $(O)/kernel/task/syscall_random.c.o
target-kernel-task += $(O)/kernel/task/syscall_futex.c.o
include $(TOPDIR)/kernel/task/syscall_socket/Makefile
target-kernel-task += $(target-kernel-task-syscall_socket)
include $(TOPDIR)/kernel/task/syscall/Makefile
target-kernel-task += $(target-kernel-task-syscall)
$(O)/kernel/task/builtin.a: $(target-kernel-task)
target-kernel += $(O)/kernel/task/builtin.a
