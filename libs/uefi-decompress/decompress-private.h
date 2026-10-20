/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Based on EDK2 MdePkg/Library/BaseUefiDecompressLib, Intel2006-2019/Apple2008-2009. */

#ifndef UEFI_DECOMPRESS_PRIVATE_H
#define UEFI_DECOMPRESS_PRIVATE_H

#include<uefi-decompress.h>
#include<stdbool.h>
#include<string.h>
#include<errno.h>

#define UEFI_DECODE_BITS 32U
#define UEFI_DECODE_CODES 510U
#define UEFI_DECODE_EXTRA 19U
#define UEFI_DECODE_POSITIONS 31U
#define UEFI_DECODE_NODES (2*UEFI_DECODE_CODES-1)
#define UEFI_DECODE_IO_SIZE 256U

typedef struct uefi_decode_state{
	uefi_decompress_io io;
	uint32_t compressed;
	uint32_t original;
	size_t input_at;
	size_t cache_at;
	size_t cache_size;
	size_t output_at;
	size_t pending;
	uint64_t consumed;
	uint32_t bits;
	uint32_t sub_bits;
	unsigned sub_count;
	uint16_t block;
	unsigned position_bits;
	int error;
	uint16_t left[UEFI_DECODE_NODES];
	uint16_t right[UEFI_DECODE_NODES];
	uint8_t code_length[UEFI_DECODE_CODES];
	uint8_t position_length[UEFI_DECODE_POSITIONS];
	uint16_t code_table[4096];
	uint16_t position_table[256];
	uint8_t input[UEFI_DECODE_IO_SIZE];
	uint8_t output[UEFI_DECODE_IO_SIZE];
}uefi_decode_state;

extern void uefi_decode_fill(uefi_decode_state*state,unsigned count);
extern void uefi_decode_drop(uefi_decode_state*state,unsigned count);
extern uint32_t uefi_decode_bits(uefi_decode_state*state,unsigned count);
extern int uefi_decode_table(uefi_decode_state*state,unsigned symbols,const uint8_t*length,unsigned width,uint16_t*table);
extern unsigned uefi_decode_symbol(uefi_decode_state*state,unsigned symbols,const uint8_t*length,unsigned width,const uint16_t*table);
extern void uefi_decode_position_lengths(uefi_decode_state*state,unsigned symbols,unsigned bits,unsigned special);
extern unsigned uefi_decode_character(uefi_decode_state*state);

#endif
