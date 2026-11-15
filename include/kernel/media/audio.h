/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Native audio stream ABI shared by mtaudio, virtio-snd and the ALSA
 * compatibility layer. The PCM data ring is a shared memory file; the
 * status page carries the hardware clock and the application pointer.
 */
#ifndef _KERNEL_MEDIA_AUDIO_H
#define _KERNEL_MEDIA_AUDIO_H

#include<stdint.h>

#define AUX_AUDIO_ABI_VERSION 1U
#define AUX_AUDIO_STATUS_SIZE 128U

enum aux_audio_state{
	AUX_AUDIO_SETUP,
	AUX_AUDIO_PREPARED,
	AUX_AUDIO_RUNNING,
	AUX_AUDIO_XRUN,
	AUX_AUDIO_DRAINING,
	AUX_AUDIO_PAUSED,
	AUX_AUDIO_SUSPENDED,
	AUX_AUDIO_FAILED,
};

typedef struct aux_audio_status{
	/* cache line 0: written by the kernel */
	uint32_t seq,state;
	uint64_t hw_frames;
	uint64_t hw_mono_ns;
	uint64_t link_frames;
	uint64_t link_mono_ns;
	uint32_t xruns,delay_frames;
	uint32_t pad0[4];
	/* cache line 1: written by the application */
	uint64_t appl_frames;
	uint64_t avail_min;
	uint64_t pad1[6];
}aux_audio_status;

_Static_assert(sizeof(aux_audio_status)==AUX_AUDIO_STATUS_SIZE,
	"aux_audio_status must stay 128 bytes");

#endif
