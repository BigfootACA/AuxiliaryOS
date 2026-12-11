# SPDX-License-Identifier: LGPL-3.0-or-later
target-kernel-dma += $(O)/kernel/dma/fence.c.o
target-kernel-dma += $(O)/kernel/dma/sync-file.c.o
target-kernel-dma += $(O)/kernel/dma/buffer.c.o
target-kernel-dma += $(O)/kernel/dma/buffer-access.c.o
target-kernel-dma += $(O)/kernel/dma/heap.c.o
target-kernel-dma += $(O)/kernel/dma/cpu-access.c.o
$(O)/kernel/dma/builtin.a: $(target-kernel-dma)
target-kernel += $(O)/kernel/dma/builtin.a
