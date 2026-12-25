target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/super.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/checkpoint.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/node.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/dir.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/compress.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/transaction.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/recover.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/write-table.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/write-segment.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/write-node.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/write-data.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/write-pack.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/write-owner.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/write-geometry.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/write-vfs.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/namespace.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/contents.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/resize-layout.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/resize.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/unicode.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/utf8-norm.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/utf8data.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/utf8data.S.o
$(O)/kernel/fs/f2fs/utf8data.S.o: $(TOPDIR)/kernel/fs/f2fs/utf8data.bin
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/shrink-guard.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/shrink-journal.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/shrink-recover.c.o
target-kernel-fs-f2fs += $(O)/kernel/fs/f2fs/shrink-verify.c.o
# F2FS is linked into the small selftest kernel. Keep its resident image
# footprint bounded; the full filesystem tests still exercise the same code.
target-flags-kernel-fs-f2fs += -Os
$(O)/kernel/fs/f2fs/builtin.a: $(target-kernel-fs-f2fs)
target-kernel-fs += $(O)/kernel/fs/f2fs/builtin.a
