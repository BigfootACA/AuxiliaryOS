# SPDX-License-Identifier: LGPL-3.0-or-later
compress-format-src := core.c

ifeq ($(CONFIG_COMPRESS_DEFLATE),y)
compress-format-src += deflate.c
compress-need-zlib := y
endif
ifeq ($(CONFIG_COMPRESS_ZLIB),y)
compress-format-src += zlib.c
compress-need-zlib := y
endif
ifeq ($(CONFIG_COMPRESS_GZIP),y)
compress-format-src += gzip.c
compress-need-zlib := y
endif
ifeq ($(CONFIG_COMPRESS_XZ),y)
compress-format-src += xz.c
compress-need-lzma := y
endif
ifeq ($(CONFIG_COMPRESS_LZMA),y)
compress-format-src += lzma.c
compress-need-lzma := y
endif
ifeq ($(CONFIG_COMPRESS_BZIP2),y)
compress-format-src += bzip2.c
compress-need-bzip2 := y
endif
ifeq ($(CONFIG_COMPRESS_LZ4),y)
compress-format-src += lz4.c
compress-need-lz4 := y
endif
ifeq ($(CONFIG_COMPRESS_LZ4_LEGACY),y)
compress-format-src += lz4-legacy.c
compress-need-lz4 := y
endif
ifeq ($(CONFIG_COMPRESS_ZSTD),y)
compress-format-src += zstd.c
compress-need-zstd := y
endif

compress-zlib-adapter-src := glue.c
compress-lzma-adapter-src := glue.c lzma-glue.c shim.c crc.c
compress-lzma-src := Alloc.c Bcj2.c Bra.c Bra86.c Delta.c Lzma2Dec.c LzmaDec.c \
	Sha256.c Xz.c XzCrc64.c XzCrc64Opt.c XzDec.c
ifeq ($(ARCH),x86_64)
compress-lzma-src += CpuArch.c
endif
compress-bzip2-adapter-src := glue.c
compress-bzip2-kernel-local-src := decode.c
compress-bzip2-kernel-src := crctable.c decompress.c randtable.c
compress-bzip2-user-src := blocksort.c bzlib.c compress.c crctable.c decompress.c \
	huffman.c randtable.c
compress-zlib-kernel-src := upstream/adler32.c upstream/crc32.c \
	upstream/deflate.c upstream/inflate.c upstream/inffast.c \
	upstream/inftrees.c upstream/trees.c upstream/zutil.c
compress-zlib-user-src := upstream/adler32.c upstream/crc32.c \
	upstream/deflate.c upstream/inflate.c upstream/inffast.c \
	upstream/inftrees.c upstream/trees.c upstream/zutil.c
compress-lz4-src := lz4.c lz4frame.c lz4hc.c xxhash.c
compress-zstd-common-src := $(notdir $(wildcard $(TOPDIR)/libs/zstd/upstream/lib/common/*.c))
compress-zstd-decompress-src := $(notdir $(wildcard $(TOPDIR)/libs/zstd/upstream/lib/decompress/*.c))
