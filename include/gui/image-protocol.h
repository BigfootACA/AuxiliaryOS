/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * imaged is the desktop's image process: it decodes, scales and caches every
 * image the session draws. The finished pixels of each cached image live in
 * one System V shared memory segment; a reply names that segment and the
 * client attaches it read-only. One request is one connection: the client
 * sends an imaged_request and reads an imaged_reply.
 *
 * Evicting an image removes its segment id (IPC_RMID). A client that already
 * attached keeps its pixels until it detaches; one that had not attached yet
 * gets EINVAL from shmat() and asks again.
 */

#ifndef AUXILIARYOS_GUI_IMAGE_PROTOCOL_H
#define AUXILIARYOS_GUI_IMAGE_PROTOCOL_H

#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

#define IMAGED_SOCKET_DEFAULT "/tmp/imaged.sock"
#define IMAGED_PROTOCOL_VERSION 1U
#define IMAGED_NAME_MAX 256U
#define IMAGED_FORMAT_ARGB8888 0U
/* Longest side a client may ask for; 0 asks for the natural size. */
#define IMAGED_MAX_SIZE 4096U

enum imaged_request_type{
	IMAGED_REQUEST_ICON=1,  /* name inside the icon theme */
	IMAGED_REQUEST_FILE=2,  /* absolute path to an image file */
	IMAGED_REQUEST_STATS=3, /* reply is followed by struct imaged_stats */
};

struct imaged_request{
	uint32_t version;
	uint32_t type;
	uint32_t size;
	uint32_t reserved;
	char name[IMAGED_NAME_MAX];
};

struct imaged_reply{
	uint32_t version;
	int32_t error;          /* 0, or the errno the request failed with */
	int32_t segment;        /* System V shared memory id of the pixels */
	uint32_t format;
	uint32_t width;
	uint32_t height;
	uint32_t stride;        /* bytes per row */
	uint32_t reserved;
	uint64_t bytes;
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
