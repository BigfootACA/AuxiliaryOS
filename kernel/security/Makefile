target-kernel-security += $(O)/kernel/security/core.c.o
target-kernel-security += $(O)/kernel/security/audit.c.o
target-kernel-security += $(O)/kernel/security/commoncap.c.o
target-kernel-security += $(O)/kernel/security/cred.c.o
target-kernel-security += $(O)/kernel/security/inode.c.o
target-kernel-security += $(O)/kernel/security/read-file.c.o
target-kernel-security += $(O)/kernel/security/attrs.c.o
target-kernel-security += $(O)/kernel/security/syscalls.c.o
target-kernel-security += $(O)/kernel/security/object.c.o
target-kernel-security += $(O)/kernel/security/mac/policy.c.o
target-kernel-security += $(O)/kernel/security/mac/context.c.o
target-kernel-security += $(O)/kernel/security/mac/expression.c.o
target-kernel-security += $(O)/kernel/security/mac/hash.c.o
target-kernel-security += $(O)/kernel/security/subject.c.o
target-kernel-security += $(O)/kernel/security/mac/state.c.o
target-kernel-security += $(O)/kernel/security/mac/avc.c.o
target-kernel-security += $(O)/kernel/security/mac/module.c.o
target-kernel-security += $(O)/kernel/security/mac/file.c.o
target-kernel-security += $(O)/kernel/security/mac/task.c.o
target-kernel-security += $(O)/kernel/security/mac/ipcbus.c.o
target-kernel-security += $(O)/kernel/security/mac/socket.c.o
target-kernel-security += $(O)/kernel/security/mac/system.c.o
target-kernel-security += $(O)/kernel/security/mac/object.c.o
mac-policy-sources := $(TOPDIR)/data/security/00-classes.te \
	$(sort $(wildcard $(TOPDIR)/data/security/policy/*.te))
$(O)/security/policy.bin $(O)/include/generated/mac-classes.h &: $(mac-policy-sources) $(O)/utils/secpolc
	@mkdir -p $(O)/security $(O)/include/generated
	$(O)/utils/secpolc -o $(O)/security/policy.bin \
		--header $(O)/include/generated/mac-classes.h $(mac-policy-sources)
$(O)/kernel/security/mac/state.c.o: $(O)/include/generated/mac-classes.h
ifeq ($(CONFIG_FULL_SELFTEST),y)
ifeq ($(TEST_FIXTURES),1)
target-kernel-security += $(O)/kernel/security/test.c.o
target-kernel-security += $(O)/kernel/security/mac/test.c.o
target-kernel-security += $(O)/kernel/security/mac/update-test.c.o
target-kernel-security += $(O)/kernel/security/mac/object-test.c.o
target-kernel-security += $(O)/kernel/security/mac/avc-test.c.o
endif
endif
target-kernel-security += $(O)/kernel/security/seccomp/filter.c.o
target-kernel-security += $(O)/kernel/security/seccomp/core.c.o
target-kernel-security += $(O)/kernel/security/seccomp/entry.c.o
$(O)/kernel/security/builtin.a: $(target-kernel-security)
target-kernel += $(O)/kernel/security/builtin.a
