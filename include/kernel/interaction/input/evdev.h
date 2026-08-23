/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_EVDEV_H
#define _KERNEL_EVDEV_H
#include<stdint.h>
#include<sys/ioctl.h>

/* Linux input-event ABI (time is kept in microseconds for compatibility). */
typedef struct evdev_event evdev_event;
typedef struct evdev_id evdev_id;
typedef struct evdev_absinfo evdev_absinfo;
typedef struct evdev_keymap_entry evdev_keymap_entry;
typedef struct evdev_mask evdev_mask;
typedef struct evdev_ff_effect evdev_ff_effect;
struct evdev_id{
	uint16_t bustype;
	uint16_t vendor;
	uint16_t product;
	uint16_t version;
};
struct evdev_event{
#if __SIZEOF_LONG__==8
	int64_t tv_sec;
	int64_t tv_usec;
#else
	int32_t tv_sec;
	int32_t tv_usec;
#endif
	uint16_t type;
	uint16_t code;
	int32_t value;
};
#define EV_VERSION 0x010001
#define EVIOCGVERSION _IOR('E',0x01,int)
#define EVIOCGID      _IOR('E',0x02,evdev_id)
#define EVIOCGREP     _IOR('E',0x03,unsigned int[2])
#define EVIOCSREP     _IOW('E',0x03,unsigned int[2])
#define EVIOCGKEYCODE _IOR('E',0x04,unsigned int[2])
#define EVIOCSKEYCODE _IOW('E',0x04,unsigned int[2])
#define EVIOCGNAME(len) _IOC(_IOC_READ,'E',0x06,(len))
#define EVIOCGPHYS(len) _IOC(_IOC_READ,'E',0x07,(len))
#define EVIOCGUNIQ(len) _IOC(_IOC_READ,'E',0x08,(len))
#define EVIOCGPROP(len) _IOC(_IOC_READ,'E',0x09,(len))
#define EVIOCGMTSLOTS(len) _IOC(_IOC_READ,'E',0x0a,(len))
#define EVIOCGKEY(len) _IOC(_IOC_READ,'E',0x18,(len))
#define EVIOCGLED(len) _IOC(_IOC_READ,'E',0x19,(len))
#define EVIOCGSND(len) _IOC(_IOC_READ,'E',0x1a,(len))
#define EVIOCGSW(len) _IOC(_IOC_READ,'E',0x1b,(len))
#define EVIOCGBIT(ev,len) _IOC(_IOC_READ,'E',0x20+(ev),(len))
#define EVIOCGABS(abs) _IOR('E',0x40+(abs),evdev_absinfo)
#define EVIOCSABS(abs) _IOW('E',0xc0+(abs),evdev_absinfo)
#define EVIOCSFF _IOW('E',0x80,evdev_ff_effect)
#define EVIOCRMFF _IOW('E',0x81,int)
#define EVIOCGEFFECTS _IOR('E',0x84,int)
#define EVIOCGRAB _IOW('E',0x90,int)
#define EVIOCREVOKE _IOW('E',0x91,int)
#define EVIOCGMASK _IOR('E',0x92,evdev_mask)
#define EVIOCSMASK _IOW('E',0x93,evdev_mask)
#define EVIOCSCLOCKID _IOW('E',0xa0,int)

struct evdev_absinfo{
	int32_t value;
	int32_t minimum;
	int32_t maximum;
	int32_t fuzz;
	int32_t flat;
	int32_t resolution;
};

struct evdev_keymap_entry{
	uint8_t flags;
	uint8_t len;
	uint16_t index;
	uint32_t keycode;
	uint8_t scancode[32];
};

#define INPUT_KEYMAP_BY_INDEX BIT(0)
#define EVIOCGKEYCODE_V2 _IOR('E',0x04,evdev_keymap_entry)
#define EVIOCSKEYCODE_V2 _IOW('E',0x04,evdev_keymap_entry)

struct evdev_mask{
	uint32_t type;
	uint32_t codes_size;
	uint64_t codes_ptr;
};

struct evdev_ff_trigger{
	uint16_t button;
	uint16_t interval;
};

struct evdev_ff_replay{
	uint16_t length;
	uint16_t delay;
};

struct evdev_ff_envelope{
	uint16_t attack_length;
	uint16_t attack_level;
	uint16_t fade_length;
	uint16_t fade_level;
};

struct evdev_ff_constant_effect{
	int16_t level;
	struct evdev_ff_envelope envelope;
};

struct evdev_ff_ramp_effect{
	int16_t start_level;
	int16_t end_level;
	struct evdev_ff_envelope envelope;
};

struct evdev_ff_condition_effect{
	uint16_t right_saturation;
	uint16_t left_saturation;
	int16_t right_coeff;
	int16_t left_coeff;
	uint16_t deadband;
	int16_t center;
};

struct evdev_ff_periodic_effect{
	uint16_t waveform;
	uint16_t period;
	int16_t magnitude;
	int16_t offset;
	uint16_t phase;
	struct evdev_ff_envelope envelope;
	uint32_t custom_len;
	int16_t*custom_data;
};

struct evdev_ff_rumble_effect{
	uint16_t strong_magnitude;
	uint16_t weak_magnitude;
};

struct evdev_ff_haptic_effect{
	uint16_t hid_usage;
	uint16_t vendor_id;
	uint8_t vendor_waveform_page;
	uint16_t intensity;
	uint16_t repeat_count;
	uint16_t retrigger_period;
};

struct evdev_ff_effect{
	uint16_t type;
	int16_t id;
	uint16_t direction;
	struct evdev_ff_trigger trigger;
	struct evdev_ff_replay replay;
	union{
		struct evdev_ff_constant_effect constant;
		struct evdev_ff_ramp_effect ramp;
		struct evdev_ff_periodic_effect periodic;
		struct evdev_ff_condition_effect condition[2];
		struct evdev_ff_rumble_effect rumble;
		struct evdev_ff_haptic_effect haptic;
	}u;
};

static_assert(sizeof(evdev_id)==8,"Linux input_id ABI mismatch");
static_assert(sizeof(evdev_absinfo)==24,"Linux input_absinfo ABI mismatch");
static_assert(sizeof(evdev_event)==(__SIZEOF_LONG__==8?24:16),"Linux input_event ABI mismatch");
static_assert(sizeof(evdev_keymap_entry)==40,"Linux input_keymap_entry ABI mismatch");
static_assert(sizeof(evdev_mask)==16,"Linux input_mask ABI mismatch");

extern int evdev_init(void);

#endif
