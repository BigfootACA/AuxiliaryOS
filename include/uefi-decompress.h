/* SPDX-License-Identifier: BSD-2-Clause-Patent */

#ifndef UEFI_DECOMPRESS_H
#define UEFI_DECOMPRESS_H

#include<stddef.h>
#include<stdint.h>

typedef enum uefi_compression_format{
	UEFI_COMPRESSION=1,
	TIANO_COMPRESSION=2,
}uefi_compression_format;

/* Offsets are relative to the full compressed stream (including its8-byte
 * header), or to the uncompressed destination. Zero means IO success. */
typedef struct uefi_decompress_io{
	void*context;
	int(*read_source)(void*context,size_t offset,void*data,size_t size);
	int(*read_destination)(void*context,size_t offset,void*data,size_t size);
	int(*write_destination)(void*context,size_t offset,const void*data,size_t size);
}uefi_decompress_io;

extern size_t uefi_decompress_scratch_size(void);
/* Only the first8 bytes are read; source_size is the complete available span. */
extern int uefi_decompress_info(const uint8_t header[8],size_t source_size,size_t*destination_size);
/* No allocation, global state or recursion. Scratch may be unaligned and must
 * remain private to this call; input/output contents are never trusted state. */
extern int uefi_decompress_run(
	const uefi_decompress_io*io,size_t source_size,size_t destination_size,
	uefi_compression_format format,void*scratch,size_t scratch_size
);

#endif
