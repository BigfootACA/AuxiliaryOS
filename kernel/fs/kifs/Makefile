$(O)/kernel/fs/kifs/builtin.S.o: \
	$(O)/user/esysmgr.stripped.elf \
	$(O)/user/ktest.stripped.elf \
	$(O)/user/ktools.stripped.elf \
	$(O)/user/sh.stripped.elf \
	$(O)/user/toolbox.stripped.elf \
	$(O)/user/ldso.stripped.elf \
	$(O)/user/libc.stripped.so \
	$(O)/user/libyaml.stripped.so \
	$(O)/user/libcjson.stripped.so \
	$(TOPDIR)/user/esysmgr/units/getty.yaml \
	$(TOPDIR)/user/esysmgr/units/ktest.yaml \
	$(TOPDIR)/user/esysmgr/units/ktest-run.yaml
target-flags-kernel-fs-kifs += -DOUTDIR=$(O) -DUNITDIR=$(TOPDIR)/user/esysmgr/units
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/builtin.S.o
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/kifs.c.o
$(O)/kernel/fs/kifs/builtin.a: $(target-kernel-fs-kifs)
target-kernel-fs += $(O)/kernel/fs/kifs/builtin.a
