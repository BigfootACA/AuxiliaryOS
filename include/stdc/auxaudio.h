/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Audio stream ABI shared by the kernel audio core, audiod and its clients.
 * A shared client ring has a fixed header followed by interleaved PCM.
 */
#ifndef _AUXAUDIO_H
#define _AUXAUDIO_H

#include<stdint.h>

#define AUX_AUDIO_ABI_VERSION 1U
#define AUX_AUDIO_STATUS_SIZE 128U
#define AUX_AUDIO_RING_MAGIC 0x41554431U
#define AUX_AUDIO_RING_HEADER_SIZE 64U

#define AUX_AUDIO_MAX_CHANNELS 8U
#define AUX_AUDIO_MAX_RATE 192000U
#define AUX_AUDIO_MIN_RATE 8000U
#define AUX_AUDIO_MAX_PERIOD_FRAMES 65536U
#define AUX_AUDIO_MAX_PERIODS 16U
#define AUX_AUDIO_MAX_BUFFER_FRAMES 65536U
#define AUX_AUDIO_MAX_RING_BYTES (4U*1024U*1024U)
#define AUX_AUDIO_MAX_CLIENTS 32U

enum aux_audio_state{
	AUX_AUDIO_SETUP,
	AUX_AUDIO_PREPARED,
	AUX_AUDIO_RUNNING,
	AUX_AUDIO_XRUN,
	AUX_AUDIO_DRAINING,
	AUX_AUDIO_PAUSED,
	AUX_AUDIO_SUSPENDED,
	AUX_AUDIO_FAILED,
	AUX_AUDIO_CLOSED,
};

typedef struct aux_audio_status{
	/* cache line 0: written by the kernel or audiod */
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

/*
 * A shared stream's ring begins with this header.  An exclusive stream is
 * the raw kernel PCM buffer: take its geometry from the OpenStream reply,
 * not from a header.
 */
typedef struct aux_audio_ring{
	uint32_t magic,abi_version;
	uint32_t header_size,frame_bytes;
	uint32_t capacity_frames,read_index;
	uint32_t write_index,state;
	uint32_t dropped,xruns;
	uint32_t pad0[6];
	/* interleaved PCM follows at header_size */
}aux_audio_ring;

_Static_assert(sizeof(aux_audio_status)==AUX_AUDIO_STATUS_SIZE,
	"aux_audio_status must stay 128 bytes");
_Static_assert(sizeof(aux_audio_ring)==AUX_AUDIO_RING_HEADER_SIZE,
	"aux_audio_ring must stay 64 bytes");

#endif
