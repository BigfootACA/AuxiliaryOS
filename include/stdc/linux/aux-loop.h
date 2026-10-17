/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef LINUX_AUX_LOOP_H
#define LINUX_AUX_LOOP_H

#include<stdint.h>
#include<sys/ioctl.h>

#define AUX_LOOP_CONTROL_VERSION 1U
#define AUX_LOOP_PATH_MAX 1024U
#define AUX_LOOP_NAME_MAX 32U

/* The disk rejects writes. */
#define AUX_LOOP_READ_ONLY (1U<<0)

/* /dev/loop-control: attach fills @name, detach takes it. */
typedef struct aux_loop_request{
	uint32_t version;
	uint32_t flags;
	char path[AUX_LOOP_PATH_MAX];
	char name[AUX_LOOP_NAME_MAX];
}aux_loop_request;

#define AUX_LOOP_ATTACH _IOWR('L',0x60,aux_loop_request)
#define AUX_LOOP_DETACH _IOW('L',0x61,aux_loop_request)

#endif
