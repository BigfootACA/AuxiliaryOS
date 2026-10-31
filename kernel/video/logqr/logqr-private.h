/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_VIDEO_LOGQR_PRIVATE_H
#define _KERNEL_VIDEO_LOGQR_PRIVATE_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define LOGQR_BLOCK_SIZE 700U
#define LOGQR_HEADER_SIZE 32U
#define LOGQR_QR_VERSION 25
#define LOGQR_DEGREE_MAX 7U

typedef struct logqr_stream{
	uint8_t*compressed;
	size_t compressed_size;
	uint8_t*blocks;
	uint16_t source_count;
	uint16_t parity_count;
	uint16_t block_count;
	uint8_t degree;
	uint32_t session_id;
	uint32_t total_crc32;
}logqr_stream;

typedef struct logqr_power_state{
	uint64_t first_press_ms;
	unsigned presses;
	bool consume_release;
}logqr_power_state;

uint8_t logqr_parity_degree(uint16_t source_count);
void logqr_select_blocks(uint32_t session,uint16_t parity,uint16_t source_count,
	uint8_t degree,uint16_t*selected);
int logqr_stream_build(const void*payload,size_t length,uint32_t session,
	logqr_stream*stream);
void logqr_stream_free(logqr_stream*stream);
int logqr_frame_build(const logqr_stream*stream,uint16_t index,
	uint8_t*frame,size_t frame_size);
size_t logqr_base64url_encode(const uint8_t*source,size_t length,char*out);
bool logqr_power_event(logqr_power_state*state,uint64_t now_ms,bool pressed,
	bool active,bool*consume,bool*toggle);
int logqr_snapshot_build(void**payload,size_t*length);

#endif
