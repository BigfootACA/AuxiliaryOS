/* SPDX-License-Identifier: GPL-2.0+ WITH Linux-syscall-note */
/*
 * The ALSA control and PCM ioctl ABI subset used by the compatibility
 * devices. Field layouts and command numbers match Linux sound/asound.h.
 */
#ifndef _LINUX_ASOUND_H
#define _LINUX_ASOUND_H

#include<stdint.h>
#include<sys/ioctl.h>
#include<time.h>

#define SNDRV_PROTOCOL_VERSION(major,minor,subminor) \
	(((major)<<16)|((minor)<<8)|(subminor))

typedef int snd_pcm_state_t;
typedef int snd_pcm_format_t;
typedef int snd_pcm_access_t;
typedef int snd_pcm_hw_param_t;
typedef int snd_ctl_elem_type_t;
typedef int snd_ctl_elem_iface_t;
typedef unsigned long snd_pcm_uframes_t;
typedef long snd_pcm_sframes_t;

#define SNDRV_PCM_ACCESS_RW_INTERLEAVED 3
#define SNDRV_PCM_ACCESS_RW_NONINTERLEAVED 4
#define SNDRV_PCM_ACCESS_MMAP_INTERLEAVED 0

#define SNDRV_PCM_FORMAT_S16_LE 2
#define SNDRV_PCM_FORMAT_S32_LE 10
#define SNDRV_PCM_FORMAT_FLOAT_LE 14

#define SNDRV_PCM_INFO_MMAP 0x00000001U
#define SNDRV_PCM_INFO_MMAP_VALID 0x00000002U
#define SNDRV_PCM_INFO_INTERLEAVED 0x00000100U
#define SNDRV_PCM_INFO_BLOCK_TRANSFER 0x00010000U
#define SNDRV_PCM_INFO_PAUSE 0x00080000U
#define SNDRV_PCM_INFO_NO_REWINDS 0x20000000U

#define SNDRV_PCM_STATE_OPEN 0
#define SNDRV_PCM_STATE_SETUP 1
#define SNDRV_PCM_STATE_PREPARED 2
#define SNDRV_PCM_STATE_RUNNING 3
#define SNDRV_PCM_STATE_XRUN 4
#define SNDRV_PCM_STATE_DRAINING 5
#define SNDRV_PCM_STATE_PAUSED 6
#define SNDRV_PCM_STATE_SUSPENDED 7
#define SNDRV_PCM_STATE_DISCONNECTED 8

#define SNDRV_PCM_STREAM_PLAYBACK 0
#define SNDRV_PCM_STREAM_CAPTURE 1

#define SNDRV_PCM_HW_PARAM_ACCESS 0
#define SNDRV_PCM_HW_PARAM_FORMAT 1
#define SNDRV_PCM_HW_PARAM_SUBFORMAT 2
#define SNDRV_PCM_HW_PARAM_FIRST_MASK SNDRV_PCM_HW_PARAM_ACCESS
#define SNDRV_PCM_HW_PARAM_LAST_MASK SNDRV_PCM_HW_PARAM_SUBFORMAT
#define SNDRV_PCM_HW_PARAM_SAMPLE_BITS 8
#define SNDRV_PCM_HW_PARAM_FRAME_BITS 9
#define SNDRV_PCM_HW_PARAM_CHANNELS 10
#define SNDRV_PCM_HW_PARAM_RATE 11
#define SNDRV_PCM_HW_PARAM_PERIOD_TIME 12
#define SNDRV_PCM_HW_PARAM_PERIOD_SIZE 13
#define SNDRV_PCM_HW_PARAM_PERIOD_BYTES 14
#define SNDRV_PCM_HW_PARAM_PERIODS 15
#define SNDRV_PCM_HW_PARAM_BUFFER_TIME 16
#define SNDRV_PCM_HW_PARAM_BUFFER_SIZE 17
#define SNDRV_PCM_HW_PARAM_BUFFER_BYTES 18
#define SNDRV_PCM_HW_PARAM_TICK_TIME 19
#define SNDRV_PCM_HW_PARAM_FIRST_INTERVAL SNDRV_PCM_HW_PARAM_SAMPLE_BITS
#define SNDRV_PCM_HW_PARAM_LAST_INTERVAL SNDRV_PCM_HW_PARAM_TICK_TIME

#define SNDRV_MASK_MAX 256

struct snd_mask{
	uint32_t bits[(SNDRV_MASK_MAX+31)/32];
};

struct snd_interval{
	unsigned int min,max;
	unsigned int openmin:1,openmax:1,integer:1,empty:1;
};

struct snd_pcm_info{
	unsigned int device,subdevice;
	int stream,card;
	unsigned char id[64];
	unsigned char name[80];
	unsigned char subname[32];
	int dev_class,dev_subclass;
	unsigned int subdevices_count,subdevices_avail;
	unsigned char pad1[16];
	unsigned char reserved[64];
};

struct snd_pcm_hw_params{
	unsigned int flags;
	struct snd_mask masks[SNDRV_PCM_HW_PARAM_LAST_MASK-
		SNDRV_PCM_HW_PARAM_FIRST_MASK+1];
	struct snd_mask mres[5];
	struct snd_interval intervals[SNDRV_PCM_HW_PARAM_LAST_INTERVAL-
		SNDRV_PCM_HW_PARAM_FIRST_INTERVAL+1];
	struct snd_interval ires[9];
	unsigned int rmask,cmask,info,msbits,rate_num,rate_den;
	snd_pcm_uframes_t fifo_size;
	unsigned char sync[16];
	unsigned char reserved[48];
};

struct snd_pcm_sw_params{
	int tstamp_mode;
	unsigned int period_step,sleep_min;
	snd_pcm_uframes_t avail_min,xfer_align,start_threshold;
	snd_pcm_uframes_t stop_threshold,silence_threshold,silence_size;
	snd_pcm_uframes_t boundary;
	unsigned int proto,tstamp_type;
	unsigned char reserved[56];
};

typedef struct{unsigned char pad[sizeof(int64_t)-sizeof(int)];}__time_pad;

struct snd_pcm_status{
	snd_pcm_state_t state;
	__time_pad pad1;
	struct timespec trigger_tstamp;
	struct timespec tstamp;
	snd_pcm_uframes_t appl_ptr,hw_ptr;
	snd_pcm_sframes_t delay;
	snd_pcm_uframes_t avail,avail_max,overrange;
	snd_pcm_state_t suspended_state;
	uint32_t audio_tstamp_data;
	struct timespec audio_tstamp,driver_tstamp;
	uint32_t audio_tstamp_accuracy;
	unsigned char reserved[52-2*sizeof(struct timespec)];
};

struct snd_pcm_channel_info{
	unsigned int channel;
	int64_t offset;
	unsigned int first,step;
};

struct snd_xferi{
	snd_pcm_sframes_t result;
	void*buf;
	snd_pcm_uframes_t frames;
};

struct snd_xfern{
	snd_pcm_sframes_t result;
	void**bufs;
	snd_pcm_uframes_t frames;
};

struct snd_pcm_mmap_status{
	snd_pcm_state_t state;
	int pad1;
	snd_pcm_uframes_t hw_ptr;
	struct timespec tstamp;
	snd_pcm_state_t suspended_state;
	struct timespec audio_tstamp;
};

struct snd_pcm_mmap_control{
	snd_pcm_uframes_t appl_ptr,avail_min;
};

struct snd_pcm_sync_ptr{
	unsigned int flags;
	union{struct snd_pcm_mmap_status status;unsigned char reserved[64];}s;
	union{struct snd_pcm_mmap_control control;unsigned char reserved[64];}c;
};

struct snd_ctl_card_info{
	int card,pad;
	unsigned char id[16],driver[16],name[32],longname[80];
	unsigned char reserved_[16],mixername[80],components[128];
};

#define SNDRV_CTL_ELEM_TYPE_BOOLEAN 1
#define SNDRV_CTL_ELEM_TYPE_INTEGER 2
#define SNDRV_CTL_ELEM_IFACE_MIXER 2
#define SNDRV_CTL_ELEM_ACCESS_READ (1U<<0)
#define SNDRV_CTL_ELEM_ACCESS_WRITE (1U<<1)
#define SNDRV_CTL_ELEM_ACCESS_READWRITE \
	(SNDRV_CTL_ELEM_ACCESS_READ|SNDRV_CTL_ELEM_ACCESS_WRITE)
#define SNDRV_CTL_ELEM_ID_NAME_MAXLEN 44

struct snd_ctl_elem_id{
	unsigned int numid;
	snd_ctl_elem_iface_t iface;
	unsigned int device,subdevice;
	unsigned char name[SNDRV_CTL_ELEM_ID_NAME_MAXLEN];
	unsigned int index;
};

struct snd_ctl_elem_list{
	unsigned int offset,space,used,count;
	struct snd_ctl_elem_id*pids;
	unsigned char reserved[50];
};

struct snd_ctl_elem_info{
	struct snd_ctl_elem_id id;
	snd_ctl_elem_type_t type;
	unsigned int access,count;
	int32_t owner;
	union{
		struct{long min,max,step;}integer;
		struct{long long min,max,step;}integer64;
		struct{
			unsigned int items,item;
			char name[64];
			uint64_t names_ptr;
			unsigned int names_length;
		}enumerated;
		unsigned char reserved[128];
	}value;
	unsigned char reserved[64];
};

struct snd_ctl_elem_value{
	struct snd_ctl_elem_id id;
	unsigned int indirect:1;
	union{
		union{long value[128];long*value_ptr;}integer;
		union{long long value[64];long long*value_ptr;}integer64;
		union{unsigned int item[128];unsigned int*item_ptr;}enumerated;
		union{unsigned char data[512];unsigned char*data_ptr;}bytes;
	}value;
	unsigned char reserved[128];
};

struct snd_ctl_tlv{
	unsigned int numid,length;
	unsigned int tlv[];
};

#define SNDRV_PCM_IOCTL_PVERSION _IOR('A',0x00,int)
#define SNDRV_PCM_IOCTL_INFO _IOR('A',0x01,struct snd_pcm_info)
#define SNDRV_PCM_IOCTL_HW_REFINE _IOWR('A',0x10,struct snd_pcm_hw_params)
#define SNDRV_PCM_IOCTL_HW_PARAMS _IOWR('A',0x11,struct snd_pcm_hw_params)
#define SNDRV_PCM_IOCTL_HW_FREE _IO('A',0x12)
#define SNDRV_PCM_IOCTL_SW_PARAMS _IOWR('A',0x13,struct snd_pcm_sw_params)
#define SNDRV_PCM_IOCTL_STATUS _IOR('A',0x20,struct snd_pcm_status)
#define SNDRV_PCM_IOCTL_DELAY _IOR('A',0x21,snd_pcm_sframes_t)
#define SNDRV_PCM_IOCTL_HWSYNC _IO('A',0x22)
#define SNDRV_PCM_IOCTL_SYNC_PTR _IOWR('A',0x23,struct snd_pcm_sync_ptr)
#define SNDRV_PCM_IOCTL_STATUS_EXT _IOWR('A',0x24,struct snd_pcm_status)
#define SNDRV_PCM_IOCTL_CHANNEL_INFO _IOR('A',0x32,struct snd_pcm_channel_info)
#define SNDRV_PCM_IOCTL_PREPARE _IO('A',0x40)
#define SNDRV_PCM_IOCTL_RESET _IO('A',0x41)
#define SNDRV_PCM_IOCTL_START _IO('A',0x42)
#define SNDRV_PCM_IOCTL_DROP _IO('A',0x43)
#define SNDRV_PCM_IOCTL_DRAIN _IO('A',0x44)
#define SNDRV_PCM_IOCTL_PAUSE _IOW('A',0x45,int)
#define SNDRV_PCM_IOCTL_RESUME _IO('A',0x47)
#define SNDRV_PCM_IOCTL_WRITEI_FRAMES _IOW('A',0x50,struct snd_xferi)
#define SNDRV_PCM_IOCTL_READI_FRAMES _IOR('A',0x51,struct snd_xferi)

#define SNDRV_CTL_IOCTL_PVERSION _IOR('U',0x00,int)
#define SNDRV_CTL_IOCTL_CARD_INFO _IOR('U',0x01,struct snd_ctl_card_info)
#define SNDRV_CTL_IOCTL_ELEM_LIST _IOWR('U',0x10,struct snd_ctl_elem_list)
#define SNDRV_CTL_IOCTL_ELEM_INFO _IOWR('U',0x11,struct snd_ctl_elem_info)
#define SNDRV_CTL_IOCTL_ELEM_READ _IOWR('U',0x12,struct snd_ctl_elem_value)
#define SNDRV_CTL_IOCTL_ELEM_WRITE _IOWR('U',0x13,struct snd_ctl_elem_value)
#define SNDRV_CTL_IOCTL_SUBSCRIBE_EVENTS _IOWR('U',0x16,int)
#define SNDRV_CTL_IOCTL_PCM_NEXT_DEVICE _IOR('U',0x30,int)
#define SNDRV_CTL_IOCTL_PCM_INFO _IOWR('U',0x31,struct snd_pcm_info)
#define SNDRV_CTL_IOCTL_PCM_PREFER_SUBDEVICE _IOW('U',0x32,int)

#define SNDRV_CTL_VERSION SNDRV_PROTOCOL_VERSION(2,0,10)
#define SNDRV_PCM_VERSION SNDRV_PROTOCOL_VERSION(2,0,16)

/*
 * Linux UAPI include/uapi/sound/asound.h ABI sizes and ioctl encodings.
 * Fixed-width structs (no long/pointer fields whose size changes layout)
 * match identically on LP64 and ILP32 with 64-bit struct timespec.
 */
_Static_assert(sizeof(struct snd_pcm_info)==288,"snd_pcm_info ABI");
_Static_assert(sizeof(struct snd_pcm_sync_ptr)==136,"snd_pcm_sync_ptr ABI");
_Static_assert(sizeof(struct snd_ctl_card_info)==376,"snd_ctl_card_info ABI");
_Static_assert(sizeof(struct snd_ctl_elem_id)==64,"snd_ctl_elem_id ABI");
_Static_assert(sizeof(struct snd_ctl_elem_info)==272,"snd_ctl_elem_info ABI");
_Static_assert(SNDRV_PCM_IOCTL_INFO==0x81204101UL,
	"snd_pcm_info ioctl");
_Static_assert(SNDRV_CTL_IOCTL_CARD_INFO==0x81785501UL,
	"snd_ctl_card_info ioctl");
#if __SIZEOF_LONG__ == 8
/* LP64 Linux UAPI sound/asound.h (8-byte long/snd_pcm_uframes_t/pointers). */
_Static_assert(sizeof(struct snd_pcm_hw_params)==608,"snd_pcm_hw_params ABI");
_Static_assert(sizeof(struct snd_pcm_sw_params)==136,"snd_pcm_sw_params ABI");
_Static_assert(sizeof(struct snd_pcm_status)==152,"snd_pcm_status ABI");
_Static_assert(sizeof(struct snd_xferi)==24,"snd_xferi ABI");
_Static_assert(sizeof(struct snd_ctl_elem_list)==80,"snd_ctl_elem_list ABI");
_Static_assert(sizeof(struct snd_ctl_elem_value)==1224,
	"snd_ctl_elem_value ABI");
_Static_assert(SNDRV_PCM_IOCTL_HW_PARAMS==0xc2604111UL,
	"snd_pcm_hw_params ioctl");
#else
/*
 * ILP32 + 64-bit time_t (16-byte struct timespec per include/stdc/time.h,
 * 4-byte long/snd_pcm_uframes_t/pointers) Linux UAPI sound/asound.h layout:
 *   snd_pcm_hw_params:  608 - 4 (fifo_size) = 604 (_IOWR('A',0x11,604)=0xc25c4111)
 *   snd_pcm_sw_params:  12 + 7*4 + 8 + 56 = 104
 *   snd_pcm_status:     8 + 2*16 + 6*4 + 8 + 2*16 + 4 + 20 = 128
 *   snd_xferi:          3*4 = 12
 *   snd_ctl_elem_list:  16 + 4 + 50 + 2 pad = 72
 *   snd_ctl_elem_value: 64 + 4 + 4 pad + 512 + 128 = 712
 */
_Static_assert(sizeof(struct snd_pcm_hw_params)==604,"snd_pcm_hw_params ABI");
_Static_assert(sizeof(struct snd_pcm_sw_params)==104,"snd_pcm_sw_params ABI");
_Static_assert(sizeof(struct snd_pcm_status)==128,"snd_pcm_status ABI");
_Static_assert(sizeof(struct snd_xferi)==12,"snd_xferi ABI");
_Static_assert(sizeof(struct snd_ctl_elem_list)==72,"snd_ctl_elem_list ABI");
_Static_assert(sizeof(struct snd_ctl_elem_value)==712,
	"snd_ctl_elem_value ABI");
_Static_assert(SNDRV_PCM_IOCTL_HW_PARAMS==0xc25c4111UL,
	"snd_pcm_hw_params ioctl");
#endif

#endif
