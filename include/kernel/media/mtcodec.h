/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * QEMU mtcodec: a deterministic FWHT video codec. The stateful stream
 * starts every independent frame with mtcodec_frame_header; the stateless
 * entry keeps the same coefficients behind an explicit parameter block.
 */
#ifndef _KERNEL_MEDIA_MTCODEC_H
#define _KERNEL_MEDIA_MTCODEC_H

#include<stdint.h>
#include<stddef.h>

#define MTCODEC_MAGIC 0x54485746U
#define MTCODEC_VERSION 1U
#define MTCODEC_BLOCK 8U
#define MTCODEC_HEADER_SIZE 32U
#define MTCODEC_MAX_DIMENSION 4096U
#define MTCODEC_MAX_STREAM (16U*1024U*1024U)
/* Largest square that fits the coded stream limit at 16-bit coefficients. */
#define MTCODEC_MAX_SQUARE_DIMENSION 2896U
#define MTCODEC_PARAM_MAGIC 0x5043544dU
#define MTCODEC_PARAM_FRAME 1U
#define MTCODEC_PARAM_VERSION 1U

typedef struct mtcodec_frame_header{
	uint32_t magic,version,header_size;
	uint32_t width,height,payload_size;
	uint32_t checksum,flags;
}mtcodec_frame_header;

typedef struct mtcodec_frame_params{
	uint32_t magic,type,size,version;
	uint32_t width,height,payload_size;
	uint32_t checksum,frame_id;
	uint16_t destination_slot,reference_slot;
	uint16_t flags,reserved;
}mtcodec_frame_params;

_Static_assert(sizeof(mtcodec_frame_header)==MTCODEC_HEADER_SIZE,
	"mtcodec_frame_header must stay 32 bytes");
_Static_assert(sizeof(mtcodec_frame_params)==44,
	"mtcodec_frame_params has an ABI-fixed size");

static inline uint32_t mtcodec_payload_size(uint32_t width,uint32_t height){
	return width*height*sizeof(int16_t);
}

static inline int mtcodec_stream_size_valid(uint32_t width,uint32_t height){
	return (uint64_t)width*height<=
		(MTCODEC_MAX_STREAM-MTCODEC_HEADER_SIZE)/sizeof(int16_t);
}

static inline uint32_t mtcodec_checksum(const void*data,size_t size){
	const uint8_t*p=data;
	uint32_t hash=2166136261U;
	for(size_t i=0;i<size;i++)hash=(hash^*p++)*16777619U;
	return hash;
}

#endif
