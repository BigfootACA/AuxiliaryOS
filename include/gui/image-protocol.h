/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * imaged is the desktop's image process: it decodes, scales and caches every
 * image the session draws, on IPCBUS at IMAGED_BUS_PATH:
 *
 *   Icon {name, size}          {width, height, stride, pixels}
 *   File {path, size}          the same, for an absolute path to an image file
 *   Stats                      {hits, misses, failures, evictions, entries,
 *                              bytes, budget}
 *
 * size is the longest side to fit the image in, 0 or left out for its
 * natural size. pixels is a read-only SHM value: ARGB8888 with straight
 * alpha, stride bytes a row. Every status is 0 or a negative errno.
 *
 * The finished pixels of each cached image live in one sealed memfd, which
 * every answer for it shares. Evicting an image closes the daemon's
 * descriptor; a client that mapped the pixels keeps them until it unmaps.
 */

#ifndef AUXILIARYOS_GUI_IMAGE_PROTOCOL_H
#define AUXILIARYOS_GUI_IMAGE_PROTOCOL_H

#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

#define IMAGED_BUS_PATH "/desktop/images"
#define IMAGED_NAME_MAX 256U
/* Longest side a client may ask for; 0 asks for the natural size. */
#define IMAGED_MAX_SIZE 4096U

enum imaged_request_type{
	IMAGED_REQUEST_ICON=1,  /* name inside the icon theme */
	IMAGED_REQUEST_FILE=2,  /* absolute path to an image file */
};

/* What a call asks for, as the daemon's cache keys it. */
struct imaged_request{
	uint32_t type;
	uint32_t size;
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
