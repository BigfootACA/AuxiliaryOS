target-user-ktest += $(O)/user/ktest/main.c.o
target-user-ktest += $(O)/user/ktest/ipcbus.c.o
target-user-ktest += $(O)/user/ktools/ipcbus-common.c.o
target-user-ktest += $(O)/user/ktest/threads.c.o
target-user-ktest += $(O)/user/ktest/creds.c.o
target-user-ktest += $(O)/user/ktest/fsperm.c.o
target-user-ktest += $(O)/user/ktest/fuse.c.o
target-user-ktest += $(O)/user/ktest/fuse-regress.c.o
target-user-ktest += $(O)/user/ktest/fuse-review.c.o
target-user-ktest += $(O)/user/ktest/procctl.c.o
target-user-ktest += $(O)/user/ktest/cgroup.c.o
target-user-ktest += $(O)/user/ktest/esysmgr.c.o
target-user-ktest += $(O)/user/ktest/link.c.o
target-user-ktest += $(O)/user/ktest/console.c.o
target-user-ktest += $(O)/user/ktest/boot.c.o
target-user-ktest += $(O)/user/ktest/shcmdsubst.c.o
target-user-ktest += $(O)/user/ktest/tls-schedule.c.o
ifeq ($(ARCH),x86_64)
target-user-ktest += $(O)/user/ktest/x86-context.c.o
endif
$(O)/user/ktest.elf: $(target-user-ktest) $(O)/user/libfuse/hello.c.o $(O)/user/libfuse3.so
target-user += $(O)/user/ktest.stripped.elf
