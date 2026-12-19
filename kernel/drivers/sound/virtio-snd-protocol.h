/* SPDX-License-Identifier: BSD-3-Clause */
/* VirtIO sound device protocol, from Linux include/uapi/linux/virtio_snd.h. */
#ifndef _VIRTIO_SND_PROTOCOL_H
#define _VIRTIO_SND_PROTOCOL_H

#include<stdint.h>

#define VIRTIO_ID_SOUND 25U

struct virtio_snd_config{
	uint32_t jacks,streams,chmaps,controls;
};

enum{
	VIRTIO_SND_VQ_CONTROL,
	VIRTIO_SND_VQ_EVENT,
	VIRTIO_SND_VQ_TX,
	VIRTIO_SND_VQ_RX,
	VIRTIO_SND_VQ_MAX,
};

enum{
	VIRTIO_SND_D_OUTPUT,
	VIRTIO_SND_D_INPUT,
};

enum{
	VIRTIO_SND_R_JACK_INFO=1,
	VIRTIO_SND_R_PCM_INFO=0x0100,
	VIRTIO_SND_R_PCM_SET_PARAMS,
	VIRTIO_SND_R_PCM_PREPARE,
	VIRTIO_SND_R_PCM_RELEASE,
	VIRTIO_SND_R_PCM_START,
	VIRTIO_SND_R_PCM_STOP,
	VIRTIO_SND_R_CHMAP_INFO=0x0200,
	VIRTIO_SND_R_CTL_INFO=0x0300,
};

enum{
	VIRTIO_SND_EVT_JACK_CONNECTED=0x1000,
	VIRTIO_SND_EVT_JACK_DISCONNECTED,
	VIRTIO_SND_EVT_PCM_PERIOD_ELAPSED=0x1100,
	VIRTIO_SND_EVT_PCM_XRUN,
};

enum{
	VIRTIO_SND_S_OK=0x8000,
	VIRTIO_SND_S_BAD_MSG,
	VIRTIO_SND_S_NOT_SUPP,
	VIRTIO_SND_S_IO_ERR,
};

enum{
	VIRTIO_SND_PCM_FMT_S16=5,
};

enum{
	VIRTIO_SND_PCM_RATE_5512,
	VIRTIO_SND_PCM_RATE_8000,
	VIRTIO_SND_PCM_RATE_11025,
	VIRTIO_SND_PCM_RATE_16000,
	VIRTIO_SND_PCM_RATE_22050,
	VIRTIO_SND_PCM_RATE_32000,
	VIRTIO_SND_PCM_RATE_44100,
	VIRTIO_SND_PCM_RATE_48000,
	VIRTIO_SND_PCM_RATE_64000,
	VIRTIO_SND_PCM_RATE_88200,
	VIRTIO_SND_PCM_RATE_96000,
	VIRTIO_SND_PCM_RATE_176400,
	VIRTIO_SND_PCM_RATE_192000,
	VIRTIO_SND_PCM_RATE_384000,
};

struct virtio_snd_hdr{uint32_t code;};

struct virtio_snd_query_info{
	struct virtio_snd_hdr hdr;
	uint32_t start_id,count,size;
};

struct virtio_snd_info{uint32_t hda_fn_nid;};

struct virtio_snd_jack_info{
	struct virtio_snd_info hdr;
	uint32_t features,hda_reg_defconf,hda_reg_caps;
	uint8_t connected,padding[7];
};

struct virtio_snd_pcm_hdr{
	struct virtio_snd_hdr hdr;
	uint32_t stream_id;
};

struct virtio_snd_pcm_info{
	struct virtio_snd_info hdr;
	uint32_t features;
	uint64_t formats,rates;
	uint8_t direction,channels_min,channels_max,padding[5];
};

struct virtio_snd_pcm_set_params{
	struct virtio_snd_pcm_hdr hdr;
	uint32_t buffer_bytes,period_bytes,features;
	uint8_t channels,format,rate,padding;
};

struct virtio_snd_pcm_xfer{uint32_t stream_id;};

struct virtio_snd_pcm_status{
	uint32_t status,latency_bytes;
};

struct virtio_snd_event{
	struct virtio_snd_hdr hdr;
	uint32_t data;
};

_Static_assert(sizeof(struct virtio_snd_config)==16,"virtio snd config");
_Static_assert(sizeof(struct virtio_snd_query_info)==16,"virtio snd query");
_Static_assert(sizeof(struct virtio_snd_jack_info)==24,"virtio snd jack info");
_Static_assert(sizeof(struct virtio_snd_pcm_info)==32,"virtio snd pcm info");
_Static_assert(sizeof(struct virtio_snd_pcm_set_params)==24,
	"virtio snd set params");
_Static_assert(sizeof(struct virtio_snd_pcm_status)==8,
	"virtio snd pcm status");

#endif
