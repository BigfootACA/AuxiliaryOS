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
production-mac-policy-sources := $(TOPDIR)/data/security/00-classes.te \
	$(TOPDIR)/data/security/policy/10-base.te \
	$(TOPDIR)/data/security/policy/20-service-common.te \
	$(TOPDIR)/data/security/policy/30-confd.te \
	$(TOPDIR)/data/security/policy/40-network.te \
	$(TOPDIR)/data/security/policy/50-sshd.te \
	$(TOPDIR)/data/security/policy/60-httpd.te \
	$(TOPDIR)/data/security/policy/70-adb.te \
	$(TOPDIR)/data/security/policy/80-logd.te
mac-policy-sources := $(production-mac-policy-sources)
ifeq ($(TEST_FIXTURES),1)
mac-policy-sources += $(TOPDIR)/data/security/policy/90-test-fixtures.te
else ifneq ($(strip $(MAC_POLICY_TEST_KEY)),)
mac-policy-sources += $(TOPDIR)/data/security/policy/90-test-fixtures.te
endif
mac-policy-options-stamp := $(O)/.mac-policy-options
$(mac-policy-options-stamp): .FORCE
	@mkdir -p $(@D)
	@printf '%s\n' 'TEST_FIXTURES=$(TEST_FIXTURES)' \
		'MAC_POLICY_TEST_KEY=$(MAC_POLICY_TEST_KEY)' > $@.new
	@if [ -f $@ ]&&cmp -s $@.new $@;then rm -f $@.new;else mv -f $@.new $@;fi
$(O)/security/policy.bin $(O)/include/generated/mac-classes.h &: $(mac-policy-sources) $(O)/utils/secpolc $(mac-policy-options-stamp)
	@mkdir -p $(O)/security $(O)/include/generated
	$(O)/utils/secpolc -o $(O)/security/policy.bin \
		--header $(O)/include/generated/mac-classes.h $(mac-policy-sources)

$(O)/security/production-policy.bin: $(production-mac-policy-sources) $(O)/utils/secpolc
	@mkdir -p $(@D)
	$(O)/utils/secpolc -o $@ $(production-mac-policy-sources)
mac-policy-production-selftest: $(O)/security/production-policy.bin
	@python3 -B $(TOPDIR)/utils/test-mac-policy.py $<
.PHONY: mac-policy-production-selftest
$(O)/kernel/security/mac/state.c.o: $(O)/include/generated/mac-classes.h
ifeq ($(CONFIG_FULL_SELFTEST),y)
ifeq ($(TEST_FIXTURES),1)
target-kernel-security += $(O)/kernel/security/test.c.o
target-kernel-security += $(O)/kernel/security/mac/test.c.o
target-kernel-security += $(O)/kernel/security/mac/update-test.c.o
target-kernel-security += $(O)/kernel/security/mac/object-test.c.o
target-kernel-security += $(O)/kernel/security/mac/avc-test.c.o
target-kernel-security += $(O)/kernel/security/mac/service-test.c.o
target-kernel-security += $(O)/kernel/security/mac/vfs-test.c.o
endif
endif
target-kernel-security += $(O)/kernel/security/seccomp/filter.c.o
target-kernel-security += $(O)/kernel/security/seccomp/core.c.o
target-kernel-security += $(O)/kernel/security/seccomp/entry.c.o
$(O)/kernel/security/builtin.a: $(target-kernel-security)
target-kernel += $(O)/kernel/security/builtin.a
