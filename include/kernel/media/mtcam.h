/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MEDIA_MTCAM_H
#define _KERNEL_MEDIA_MTCAM_H
#include<stdint.h>

#define MTCAM_MAX_STREAMS 8
#define MTCAM_RESULT_SIZE 64

typedef struct mtcam_result{
	uint32_t request_id,sequence;
	uint64_t sof_ns;
	uint32_t exposure_applied,analog_gain_q8,digital_gain_q8;
	uint32_t frame_duration_ns,dropped;
	uint32_t streams,reserved[6];
}mtcam_result;

_Static_assert(sizeof(mtcam_result)<=MTCAM_RESULT_SIZE,
	"mtcam_result must fit its meta slot");

#endif
