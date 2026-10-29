uefi-decompress-objects := $(O)/kernel/lib/uefi-decompress/bitstream.c.o \
	$(O)/kernel/lib/uefi-decompress/huffman.c.o \
	$(O)/kernel/lib/uefi-decompress/decode.c.o

$(O)/kernel/lib/uefi-decompress/builtin.a: $(uefi-decompress-objects)
target-kernel-lib += $(O)/kernel/lib/uefi-decompress/builtin.a
