/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * imaged is the desktop's image process: it decodes, scales and caches every
 * image the session draws, on IPCBUS at IMAGED_BUS_PATH:
 *
 *   Icon {name, size}          {width, height, stride, bytes, pixels}
 *   File {path, size}          the same, for an absolute path to an image file
 *   Stats                      {hits, misses, failures, evictions, entries,
 *                              bytes, budget}
 *
 * size is the longest side to fit the image in, 0 or left out for its
 * natural size, and animate asks for every animation frame. pixels is a
 * read-only SHM value: ARGB8888 with straight alpha, stride bytes a row and
 * bytes its exact mapped length.
 * An animated reply adds frame_count, loop_count, duration_ms and the
 * frame_offsets and frame_delays_ms arrays; each offset is relative to pixels.
 * loop_count is the total number of passes and 0 means forever.
 * Every status is 0 or a negative errno.
 *
 * The finished pixels of each cached image live in one sealed memfd, which
 * every answer for it shares. Evicting an image closes the daemon's
 * descriptor; a client that mapped the pixels keeps them until it unmaps.
 */

#ifndef AUXILIARYOS_GUI_IMAGE_PROTOCOL_H
#define AUXILIARYOS_GUI_IMAGE_PROTOCOL_H

#include<errno.h>
#include<image-decode.h>
#include<stdbool.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

#define IMAGED_BUS_PATH "/desktop/images"
#define IMAGED_NAME_MAX 256U
/* Longest side a client may ask for; 0 asks for the natural size. */
#define IMAGED_MAX_SIZE 4096U
#define IMAGED_MAX_FRAMES 256U

enum imaged_request_type{
	IMAGED_REQUEST_ICON=1,  /* name inside the icon theme */
	IMAGED_REQUEST_FILE=2,  /* absolute path to an image file */
};

/* The one 64-bit layout check shared by publisher, daemon and client. */
static inline int imaged_layout_check(
	uint64_t width,uint64_t height,uint64_t stride,uint32_t frame_count,
	uint64_t bytes,uint64_t*frame_bytes
){
	uint64_t frame,total;
	if(!width||!height||!frame_count||frame_count>IMAGED_MAX_FRAMES||
		width>IMAGE_WIDTH_LIMIT||height>IMAGE_HEIGHT_LIMIT||
		stride<(uint64_t)width*4U||stride>UINT32_MAX||
		height>SIZE_MAX/stride)return EINVAL;
	frame=stride*height;
	if(!frame||frame>IMAGE_OUTPUT_LIMIT/frame_count)return EFBIG;
	total=frame*frame_count;
	if(total>IMAGE_OUTPUT_LIMIT||bytes!=total)return EINVAL;
	if(frame_bytes)*frame_bytes=frame;
	return 0;
}

/* What a call asks for, as the daemon's cache keys it. */
struct imaged_request{
	uint32_t type;
	uint32_t size;
	bool animate;
	char name[IMAGED_NAME_MAX];
};

struct imaged_stats{
	uint64_t hits;
	uint64_t misses;
	uint64_t failures;
	uint64_t evictions;
	uint64_t entries;
	uint64_t bytes;
	uint64_t budget;
};

#ifdef __cplusplus
}
#endif

#endif
