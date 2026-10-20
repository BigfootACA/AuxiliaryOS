target-libs-uefi-decompress += $(O)/libs/uefi-decompress/bitstream.c.o
target-libs-uefi-decompress += $(O)/libs/uefi-decompress/huffman.c.o
target-libs-uefi-decompress += $(O)/libs/uefi-decompress/decode.c.o
target-flags-libs-uefi-decompress += -fPIC
$(O)/libs/uefi-decompress/builtin.a: $(target-libs-uefi-decompress)
target-libs += $(O)/libs/uefi-decompress/builtin.a
