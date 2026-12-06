target-kernel-security += $(O)/kernel/security/core.c.o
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
ifeq ($(CONFIG_FULL_SELFTEST),y)
ifeq ($(TEST_FIXTURES),1)
target-kernel-security += $(O)/kernel/security/test.c.o
endif
endif
target-kernel-security += $(O)/kernel/security/seccomp/filter.c.o
target-kernel-security += $(O)/kernel/security/seccomp/core.c.o
target-kernel-security += $(O)/kernel/security/seccomp/entry.c.o
$(O)/kernel/security/builtin.a: $(target-kernel-security)
target-kernel += $(O)/kernel/security/builtin.a
