/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _UAPI_LINUX_GPIO_H
#define _UAPI_LINUX_GPIO_H

#include<assert.h>
#include<linux/types.h>
#include<sys/ioctl.h>

#define GPIO_MAX_NAME_SIZE 32
#define GPIO_V2_LINES_MAX 64
#define GPIO_V2_LINE_NUM_ATTRS_MAX 10

struct gpiochip_info{
	char name[GPIO_MAX_NAME_SIZE];
	char label[GPIO_MAX_NAME_SIZE];
	__u32 lines;
};

enum gpio_v2_line_flag{
	GPIO_V2_LINE_FLAG_USED=1ULL<<0,
	GPIO_V2_LINE_FLAG_ACTIVE_LOW=1ULL<<1,
	GPIO_V2_LINE_FLAG_INPUT=1ULL<<2,
	GPIO_V2_LINE_FLAG_OUTPUT=1ULL<<3,
	GPIO_V2_LINE_FLAG_EDGE_RISING=1ULL<<4,
	GPIO_V2_LINE_FLAG_EDGE_FALLING=1ULL<<5,
	GPIO_V2_LINE_FLAG_OPEN_DRAIN=1ULL<<6,
	GPIO_V2_LINE_FLAG_OPEN_SOURCE=1ULL<<7,
	GPIO_V2_LINE_FLAG_BIAS_PULL_UP=1ULL<<8,
	GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN=1ULL<<9,
	GPIO_V2_LINE_FLAG_BIAS_DISABLED=1ULL<<10,
	GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME=1ULL<<11,
	GPIO_V2_LINE_FLAG_EVENT_CLOCK_HTE=1ULL<<12,
};

struct gpio_v2_line_values{
	__aligned_u64 bits;
	__aligned_u64 mask;
};

enum gpio_v2_line_attr_id{
	GPIO_V2_LINE_ATTR_ID_FLAGS=1,
	GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES=2,
	GPIO_V2_LINE_ATTR_ID_DEBOUNCE=3,
};

struct gpio_v2_line_attribute{
	__u32 id;
	__u32 padding;
	union{
		__aligned_u64 flags;
		__aligned_u64 values;
		__u32 debounce_period_us;
	};
};

struct gpio_v2_line_config_attribute{
	struct gpio_v2_line_attribute attr;
	__aligned_u64 mask;
};

struct gpio_v2_line_config{
	__aligned_u64 flags;
	__u32 num_attrs;
	__u32 padding[5];
	struct gpio_v2_line_config_attribute attrs[GPIO_V2_LINE_NUM_ATTRS_MAX];
};

struct gpio_v2_line_request{
	__u32 offsets[GPIO_V2_LINES_MAX];
	char consumer[GPIO_MAX_NAME_SIZE];
	struct gpio_v2_line_config config;
	__u32 num_lines;
	__u32 event_buffer_size;
	__u32 padding[5];
	__s32 fd;
};

struct gpio_v2_line_info{
	char name[GPIO_MAX_NAME_SIZE];
	char consumer[GPIO_MAX_NAME_SIZE];
	__u32 offset;
	__u32 num_attrs;
	__aligned_u64 flags;
	struct gpio_v2_line_attribute attrs[GPIO_V2_LINE_NUM_ATTRS_MAX];
	__u32 padding[4];
};

enum gpio_v2_line_changed_type{
	GPIO_V2_LINE_CHANGED_REQUESTED=1,
	GPIO_V2_LINE_CHANGED_RELEASED=2,
	GPIO_V2_LINE_CHANGED_CONFIG=3,
};

struct gpio_v2_line_info_changed{
	struct gpio_v2_line_info info;
	__aligned_u64 timestamp_ns;
	__u32 event_type;
	__u32 padding[5];
};

enum gpio_v2_line_event_id{
	GPIO_V2_LINE_EVENT_RISING_EDGE=1,
	GPIO_V2_LINE_EVENT_FALLING_EDGE=2,
};

struct gpio_v2_line_event{
	__aligned_u64 timestamp_ns;
	__u32 id;
	__u32 offset;
	__u32 seqno;
	__u32 line_seqno;
	__u32 padding[6];
};

#define GPIOLINE_FLAG_KERNEL          (1UL<<0)
#define GPIOLINE_FLAG_IS_OUT          (1UL<<1)
#define GPIOLINE_FLAG_ACTIVE_LOW      (1UL<<2)
#define GPIOLINE_FLAG_OPEN_DRAIN      (1UL<<3)
#define GPIOLINE_FLAG_OPEN_SOURCE     (1UL<<4)
#define GPIOLINE_FLAG_BIAS_PULL_UP    (1UL<<5)
#define GPIOLINE_FLAG_BIAS_PULL_DOWN  (1UL<<6)
#define GPIOLINE_FLAG_BIAS_DISABLE    (1UL<<7)

struct gpioline_info{
	__u32 line_offset;
	__u32 flags;
	char name[GPIO_MAX_NAME_SIZE];
	char consumer[GPIO_MAX_NAME_SIZE];
};

enum{
	GPIOLINE_CHANGED_REQUESTED=1,
	GPIOLINE_CHANGED_RELEASED,
	GPIOLINE_CHANGED_CONFIG,
};

struct gpioline_info_changed{
	struct gpioline_info info;
	__u64 timestamp;
	__u32 event_type;
	__u32 padding[5];
};

#define GPIOHANDLES_MAX 64
#define GPIOHANDLE_REQUEST_INPUT          (1UL<<0)
#define GPIOHANDLE_REQUEST_OUTPUT         (1UL<<1)
#define GPIOHANDLE_REQUEST_ACTIVE_LOW     (1UL<<2)
#define GPIOHANDLE_REQUEST_OPEN_DRAIN     (1UL<<3)
#define GPIOHANDLE_REQUEST_OPEN_SOURCE    (1UL<<4)
#define GPIOHANDLE_REQUEST_BIAS_PULL_UP   (1UL<<5)
#define GPIOHANDLE_REQUEST_BIAS_PULL_DOWN (1UL<<6)
#define GPIOHANDLE_REQUEST_BIAS_DISABLE   (1UL<<7)

struct gpiohandle_request{
	__u32 lineoffsets[GPIOHANDLES_MAX];
	__u32 flags;
	__u8 default_values[GPIOHANDLES_MAX];
	char consumer_label[GPIO_MAX_NAME_SIZE];
	__u32 lines;
	int fd;
};

struct gpiohandle_config{
	__u32 flags;
	__u8 default_values[GPIOHANDLES_MAX];
	__u32 padding[4];
};

struct gpiohandle_data{
	__u8 values[GPIOHANDLES_MAX];
};

#define GPIOEVENT_REQUEST_RISING_EDGE  (1UL<<0)
#define GPIOEVENT_REQUEST_FALLING_EDGE (1UL<<1)
#define GPIOEVENT_REQUEST_BOTH_EDGES \
	(GPIOEVENT_REQUEST_RISING_EDGE|GPIOEVENT_REQUEST_FALLING_EDGE)

struct gpioevent_request{
	__u32 lineoffset;
	__u32 handleflags;
	__u32 eventflags;
	char consumer_label[GPIO_MAX_NAME_SIZE];
	int fd;
};

#define GPIOEVENT_EVENT_RISING_EDGE  0x01
#define GPIOEVENT_EVENT_FALLING_EDGE 0x02

struct gpioevent_data{
	__u64 timestamp;
	__u32 id;
};

#define GPIO_GET_CHIPINFO_IOCTL \
	_IOR(0xB4,0x01,struct gpiochip_info)
#define GPIO_GET_LINEINFO_IOCTL \
	_IOWR(0xB4,0x02,struct gpioline_info)
#define GPIO_GET_LINEHANDLE_IOCTL \
	_IOWR(0xB4,0x03,struct gpiohandle_request)
#define GPIO_GET_LINEEVENT_IOCTL \
	_IOWR(0xB4,0x04,struct gpioevent_request)
#define GPIO_V2_GET_LINEINFO_IOCTL \
	_IOWR(0xB4,0x05,struct gpio_v2_line_info)
#define GPIO_V2_GET_LINEINFO_WATCH_IOCTL \
	_IOWR(0xB4,0x06,struct gpio_v2_line_info)
#define GPIO_V2_GET_LINE_IOCTL \
	_IOWR(0xB4,0x07,struct gpio_v2_line_request)
#define GPIOHANDLE_GET_LINE_VALUES_IOCTL \
	_IOWR(0xB4,0x08,struct gpiohandle_data)
#define GPIOHANDLE_SET_LINE_VALUES_IOCTL \
	_IOWR(0xB4,0x09,struct gpiohandle_data)
#define GPIOHANDLE_SET_CONFIG_IOCTL \
	_IOWR(0xB4,0x0A,struct gpiohandle_config)
#define GPIO_GET_LINEINFO_WATCH_IOCTL \
	_IOWR(0xB4,0x0B,struct gpioline_info)
#define GPIO_GET_LINEINFO_UNWATCH_IOCTL \
	_IOWR(0xB4,0x0C,__u32)
#define GPIO_V2_LINE_SET_CONFIG_IOCTL \
	_IOWR(0xB4,0x0D,struct gpio_v2_line_config)
#define GPIO_V2_LINE_GET_VALUES_IOCTL \
	_IOWR(0xB4,0x0E,struct gpio_v2_line_values)
#define GPIO_V2_LINE_SET_VALUES_IOCTL \
	_IOWR(0xB4,0x0F,struct gpio_v2_line_values)

static_assert(sizeof(struct gpiochip_info)==68,"gpiochip_info ABI size");
static_assert(sizeof(struct gpio_v2_line_values)==16,"gpio v2 values ABI size");
static_assert(sizeof(struct gpio_v2_line_config)==272,"gpio v2 config ABI size");
static_assert(sizeof(struct gpio_v2_line_request)==592,"gpio v2 request ABI size");
static_assert(sizeof(struct gpio_v2_line_info)==256,"gpio v2 info ABI size");
static_assert(sizeof(struct gpio_v2_line_info_changed)==288,"gpio v2 changed ABI size");
static_assert(sizeof(struct gpio_v2_line_event)==48,"gpio v2 event ABI size");
static_assert(sizeof(struct gpioline_info)==72,"gpio v1 line info ABI size");
static_assert(sizeof(struct gpioline_info_changed)==104,"gpio v1 changed ABI size");
static_assert(sizeof(struct gpiohandle_request)==364,"gpio v1 request ABI size");
static_assert(sizeof(struct gpiohandle_config)==84,"gpio v1 config ABI size");
static_assert(sizeof(struct gpiohandle_data)==64,"gpio v1 values ABI size");
static_assert(sizeof(struct gpioevent_request)==48,"gpio v1 event request ABI size");
static_assert(sizeof(struct gpioevent_data)==16,"gpio v1 event ABI size");
static_assert(GPIO_GET_CHIPINFO_IOCTL==0x8044b401UL,"GPIO chip info ioctl mismatch");
static_assert(GPIO_GET_LINEINFO_IOCTL==0xc048b402UL,"GPIO v1 line info ioctl mismatch");
static_assert(GPIO_GET_LINEHANDLE_IOCTL==0xc16cb403UL,"GPIO v1 request ioctl mismatch");
static_assert(GPIO_GET_LINEEVENT_IOCTL==0xc030b404UL,"GPIO v1 event ioctl mismatch");
static_assert(GPIO_V2_GET_LINEINFO_IOCTL==0xc100b405UL,"GPIO v2 line info ioctl mismatch");
static_assert(GPIO_V2_GET_LINEINFO_WATCH_IOCTL==0xc100b406UL,
	"GPIO v2 watch ioctl mismatch");
static_assert(GPIO_V2_GET_LINE_IOCTL==0xc250b407UL,"GPIO v2 request ioctl mismatch");
static_assert(GPIOHANDLE_GET_LINE_VALUES_IOCTL==0xc040b408UL,
	"GPIO v1 get values ioctl mismatch");
static_assert(GPIOHANDLE_SET_LINE_VALUES_IOCTL==0xc040b409UL,
	"GPIO v1 set values ioctl mismatch");
static_assert(GPIOHANDLE_SET_CONFIG_IOCTL==0xc054b40aUL,
	"GPIO v1 set config ioctl mismatch");
static_assert(GPIO_GET_LINEINFO_WATCH_IOCTL==0xc048b40bUL,
	"GPIO v1 watch ioctl mismatch");
static_assert(GPIO_GET_LINEINFO_UNWATCH_IOCTL==0xc004b40cUL,
	"GPIO unwatch ioctl mismatch");
static_assert(GPIO_V2_LINE_SET_CONFIG_IOCTL==0xc110b40dUL,
	"GPIO v2 set config ioctl mismatch");
static_assert(GPIO_V2_LINE_GET_VALUES_IOCTL==0xc010b40eUL,
	"GPIO v2 get values ioctl mismatch");
static_assert(GPIO_V2_LINE_SET_VALUES_IOCTL==0xc010b40fUL,
	"GPIO v2 set values ioctl mismatch");

#endif
