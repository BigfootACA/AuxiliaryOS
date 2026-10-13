$(O)/kernel/fs/kifs/builtin.S.o: \
	$(O)/user/kinit.stripped.elf \
	$(O)/user/ktest.stripped.elf \
	$(O)/user/ktools.stripped.elf \
	$(O)/user/sh.stripped.elf \
	$(O)/user/toolbox.stripped.elf \
	$(O)/user/ldso.stripped.elf \
	$(O)/user/libc.stripped.so
target-flags-kernel-fs-kifs += -DOUTDIR=$(O)
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/builtin.S.o
target-kernel-fs-kifs += $(O)/kernel/fs/kifs/kifs.c.o
$(O)/kernel/fs/kifs/builtin.a: $(target-kernel-fs-kifs)
target-kernel-fs += $(O)/kernel/fs/kifs/builtin.a
