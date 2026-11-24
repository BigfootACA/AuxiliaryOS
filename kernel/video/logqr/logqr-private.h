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
#define LOGQR_AUTO_DELAY_MS 5000U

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
/*
 * When automatic entry fires: a fixed delay after the kernel finishes boot,
 * but never later than the cap (the boot may never complete). Pass UINT64_MAX
 * for a boot that has not completed.
 */
uint64_t logqr_auto_deadline(uint64_t cap_ms,uint64_t boot_completed_ms);

#ifdef CONFIG_SELFTEST
typedef struct logqr_test_progress{
	uint32_t id;
	uint16_t next;
	uint64_t frames;
}logqr_test_progress;

extern int logqr_test_enter(void);
extern int logqr_test_frame(void);
extern int logqr_test_exit(void);
extern logqr_test_progress logqr_test_get_progress(void);
#endif

#endif
