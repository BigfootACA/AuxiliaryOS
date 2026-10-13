/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_LINUX_HDMIRX_H
#define _UAPI_LINUX_HDMIRX_H

#include <linux/types.h>
#include <sys/ioctl.h>

#define HDMIRX_ABI_VERSION       1U
#define HDMIRX_EDID_BLOCK_SIZE   128U
#define HDMIRX_EDID_MAX_BLOCKS   4U
#define HDMIRX_CEC_MAX_MSG_SIZE  16U
#define HDMIRX_CEC_LOG_ADDR_MASK 0x7fffU

enum hdmirx_pixel_format {
	HDMIRX_PIXEL_FORMAT_RGB888 = 0,
	HDMIRX_PIXEL_FORMAT_YUV422 = 1,
	HDMIRX_PIXEL_FORMAT_YUV444 = 2,
	HDMIRX_PIXEL_FORMAT_YUV420 = 3,
};

#define HDMIRX_STATUS_POWER_PRESENT  (1U << 0)
#define HDMIRX_STATUS_PLUGGED        (1U << 1)
#define HDMIRX_STATUS_SIGNAL_LOCKED  (1U << 2)
#define HDMIRX_STATUS_STREAMING      (1U << 3)
#define HDMIRX_STATUS_INTERLACED     (1U << 4)
#define HDMIRX_STATUS_HDMI_MODE      (1U << 5)
#define HDMIRX_STATUS_TMDS_RATIO_40  (1U << 6)
#define HDMIRX_STATUS_DMA_ERROR      (1U << 7)

struct hdmirx_timing {
	__u32 width;
	__u32 height;
	__u32 hfrontporch;
	__u32 hsync;
	__u32 hbackporch;
	__u32 vfrontporch;
	__u32 vsync;
	__u32 vbackporch;
	__u64 pixelclock_hz;
};

struct hdmirx_status {
	__u32 abi_version;
	__u32 flags;
	__u32 pixel_format;
	__u32 color_depth;
	__u32 stride_y;
	__u32 stride_uv;
	__u32 frame_size;
	__u32 buffer_count;
	__u64 sequence;
	__u64 dropped_frames;
	__u64 dma_errors;
	struct hdmirx_timing timing;
};

struct hdmirx_edid {
	__u32 blocks;
	__u32 reserved;
	__u8 data[HDMIRX_EDID_MAX_BLOCKS * HDMIRX_EDID_BLOCK_SIZE];
};

/*
 * A frame event is returned by read().  mmap() offsets refer to a fixed
 * two-buffer capture area; only frame_size bytes at the returned offset are
 * valid for the frame.
 */
struct hdmirx_frame_event {
	__u64 sequence;
	__u64 timestamp_ms;
	__u64 mmap_offset;
	__u32 buffer_index;
	__u32 frame_size;
	__u32 y_offset;
	__u32 uv_offset;
	__u32 flags;
	__u32 reserved;
};

#define HDMIRX_CEC_TX_OK          0U
#define HDMIRX_CEC_TX_NACK        1U
#define HDMIRX_CEC_TX_ARB_LOST    2U
#define HDMIRX_CEC_TX_LINE_ERROR  3U
#define HDMIRX_CEC_TX_TIMEOUT     4U

struct hdmirx_cec_message {
	__u32 len;
	__u32 status;
	__u8 msg[HDMIRX_CEC_MAX_MSG_SIZE];
};

#define HDMIRX_IOC_MAGIC          'H'
#define HDMIRX_IOC_GET_STATUS     _IOR(HDMIRX_IOC_MAGIC, 0x00, struct hdmirx_status)
#define HDMIRX_IOC_GET_EDID       _IOR(HDMIRX_IOC_MAGIC, 0x01, struct hdmirx_edid)
#define HDMIRX_IOC_SET_EDID       _IOW(HDMIRX_IOC_MAGIC, 0x02, struct hdmirx_edid)
#define HDMIRX_IOC_STREAM_ON      _IO(HDMIRX_IOC_MAGIC, 0x03)
#define HDMIRX_IOC_STREAM_OFF     _IO(HDMIRX_IOC_MAGIC, 0x04)
#define HDMIRX_IOC_CEC_SET_ADDRS  _IOW(HDMIRX_IOC_MAGIC, 0x05, __u16)
#define HDMIRX_IOC_CEC_TRANSMIT   _IOWR(HDMIRX_IOC_MAGIC, 0x06, struct hdmirx_cec_message)
#define HDMIRX_IOC_CEC_RECEIVE    _IOR(HDMIRX_IOC_MAGIC, 0x07, struct hdmirx_cec_message)

#endif
