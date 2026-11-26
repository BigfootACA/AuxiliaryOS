/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_DRIVERS_MEDIA_SNPS_HDMIRX_SNPS_HDMIRX_H
#define KERNEL_DRIVERS_MEDIA_SNPS_HDMIRX_SNPS_HDMIRX_H

#define TAG "snps-hdmirx"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<poll.h>
#include<list.h>
#include<libfdt.h>
#include<linux/hdmirx.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/poll.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/core/regmap.h>
#include<kernel/connections/gpio.h>
#include<kernel/core/irq.h>
#include<kernel/soc/dma.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/mm/vma.h>
#include<platform.h>

#define FIELD_SHIFT(_mask) ((unsigned)__builtin_ctz((uint32_t)(_mask)))
#define FIELD_PREP(_mask,_value) ((((uint32_t)(_value))<<FIELD_SHIFT(_mask))&(uint32_t)(_mask))
#define FIELD_GET(_mask,_value) ((((uint32_t)(_value))&(uint32_t)(_mask))>>FIELD_SHIFT(_mask))

#include"snps-hdmirx-regs.h"

#define HDMIRX_CHAR_MAJOR 240U
#define HDMIRX_MAX_DEVICES 16U
#define HDMIRX_CLOCK_COUNT 7U
#define HDMIRX_RESET_COUNT 4U
#define HDMIRX_IRQ_COUNT 3U
#define HDMIRX_IRQ_CEC 0U
#define HDMIRX_IRQ_HDMI 1U
#define HDMIRX_IRQ_DMA 2U
#define HDMIRX_BUFFER_COUNT 2U
#define HDMIRX_FILTER_FRAMES 6U
#define HDMIRX_CEC_QUEUE_SIZE 16U
#define HDMIRX_POLL_INTERVAL_MS 50U
#define HDMIRX_STATE_LOCK_IRQSAFE 1U
#define HDMIRX_MAX_WIDTH 4096U
#define HDMIRX_MAX_HEIGHT 2160U
#define HDMIRX_MAX_FRAME_SIZE ((size_t)HDMIRX_MAX_WIDTH*HDMIRX_MAX_HEIGHT*3U)
#define HDMIRX_CAPTURE_SIZE (HDMIRX_BUFFER_COUNT*HDMIRX_MAX_FRAME_SIZE)
#define HDMIRX_DMA_IRQ_MASK \
	(LINE_FLAG_INT_EN|HDMIRX_DMA_IDLE_INT|HDMIRX_LOCK_DISABLE_INT|LAST_FRAME_AXI_UNFINISH_INT_EN|FIFO_OVERFLOW_INT_EN|FIFO_UNDERFLOW_INT_EN|\
	HDMIRX_AXI_ERROR_INT_EN)
#define HDMIRX_DMA_ERROR_MASK \
	(HDMIRX_LOCK_DISABLE_INT|LAST_FRAME_AXI_UNFINISH_INT_EN|FIFO_OVERFLOW_INT_EN|FIFO_UNDERFLOW_INT_EN|HDMIRX_AXI_ERROR_INT_EN)
#define HDMIRX_CEC_IRQ_MASK (CECTX_LINE_ERR|CECTX_NACK|CECTX_ARBLOST|CECRX_EOM|CECTX_DONE)

typedef enum hdmirx_store_format{
	HDMIRX_STORE_RGB888=0,
	HDMIRX_STORE_RGBA_ARGB=1,
	HDMIRX_STORE_YUV420_8BIT=2,
	HDMIRX_STORE_YUV420_10BIT=3,
	HDMIRX_STORE_YUV422_8BIT=4,
	HDMIRX_STORE_YUV422_10BIT=5,
	HDMIRX_STORE_YUV444_8BIT=6,
	HDMIRX_STORE_YUV420_16BIT=8,
	HDMIRX_STORE_YUV422_16BIT=9,
}hdmirx_store_format;

typedef struct snps_hdmirx snps_hdmirx;
typedef struct hdmirx_file hdmirx_file;

struct snps_hdmirx{
	device*dev;
	uint8_t*regs;
	size_t regs_size;
	regmap*grf;
	regmap*vo1_grf;
	clk*clocks[HDMIRX_CLOCK_COUNT];
	reset_control*resets[HDMIRX_RESET_COUNT];
	gpio_desc*hpd_gpio;
	unsigned irqs[HDMIRX_IRQ_COUNT];
	irq_type irq_types[HDMIRX_IRQ_COUNT];
	bool irq_registered[HDMIRX_IRQ_COUNT];
	bool clocks_enabled;
	mutex control_lock;
	spinlock reg_lock;
	spinlock dma_lock;
	spinlock state_lock;
	completion cr_read_done;
	completion cr_write_done;
	completion timer_base_lock;
	completion avi_packet;
	completion cec_tx_done;
	wait_queue event_wait;
	task*worker;
	bool worker_stop;
	void*capture;
	dma_addr_t capture_dma;
	size_t capture_size;
	struct hdmirx_timing timing;
	uint8_t edid[HDMIRX_EDID_MAX_BLOCKS*HDMIRX_EDID_BLOCK_SIZE];
	unsigned edid_blocks;
	unsigned pixel_format;
	unsigned color_depth;
	unsigned stride_y;
	unsigned stride_uv;
	unsigned y_size;
	unsigned uv_offset;
	unsigned frame_size;
	unsigned active_buffer;
	unsigned pending_buffer;
	unsigned completed_buffer;
	unsigned line_flag_count;
	uint64_t sequence;
	uint64_t frame_timestamp_ms;
	uint64_t dropped_frames;
	uint64_t dma_errors;
	uint32_t cec_addresses;
	struct hdmirx_cec_message cec_rx[HDMIRX_CEC_QUEUE_SIZE];
	unsigned cec_head;
	unsigned cec_tail;
	unsigned cec_used;
	unsigned cec_tx_status;
	unsigned users;
	unsigned index;
	char name[32];
	bool index_reserved;
	bool devfs_registered;
	bool ready;
	bool removing;
	bool hpd_trigger_level_high;
	bool power_present;
	bool plugged;
	bool signal_locked;
	bool signal_dirty;
	bool tmds_clk_ratio;
	bool hdmi_mode;
	bool interlaced;
	bool streaming;
	bool stream_ever_started;
	bool completed_valid;
	bool dma_error_latched;
	bool pending_valid;
	uint64_t stream_generation;
	hdmirx_file*stream_owner;
};

struct hdmirx_file{
	snps_hdmirx*rx;
	uint64_t last_sequence;
	uint64_t last_generation;
};

extern const uint8_t hdmirx_default_edid[256];
extern uint32_t hdmirx_read(snps_hdmirx*rx,unsigned reg);
extern void hdmirx_write(snps_hdmirx*rx,unsigned reg,uint32_t value);
extern void hdmirx_update(snps_hdmirx*rx,unsigned reg,uint32_t mask,uint32_t value);
extern void hdmirx_clear_interrupt(snps_hdmirx*rx,unsigned clear,uint32_t bits);
extern bool hdmirx_of_bool(device*dev,const char*property);
extern int hdmirx_irq_by_name(snps_hdmirx*rx,const char*name,unsigned slot);
extern int hdmirx_reserve_index(unsigned*index);
extern void hdmirx_release_index(unsigned index);
extern int hdmirx_get_resources(snps_hdmirx*rx);
extern int hdmirx_power_up(snps_hdmirx*rx);
extern void hdmirx_put_resources(snps_hdmirx*rx);
extern int hdmirx_phy_read(snps_hdmirx*rx,uint32_t phy_reg,uint32_t*value);
extern void hdmirx_tmds_ratio_config(snps_hdmirx*rx);
extern int hdmirx_phy_config(snps_hdmirx*rx);
extern int hdmirx_controller_init(snps_hdmirx*rx);
extern int hdmirx_submodule_init(snps_hdmirx*rx);
extern void hdmirx_hpd_control(snps_hdmirx*rx,bool enable);
extern int hdmirx_set_edid_locked(snps_hdmirx*rx,const struct hdmirx_edid*edid);
extern bool hdmirx_hw_signal_locked(snps_hdmirx*rx);
extern int hdmirx_read_timing(
	snps_hdmirx*rx,struct hdmirx_timing*timing,unsigned*format,unsigned*depth,bool*interlaced,bool*hdmi_mode
);
extern int hdmirx_frame_layout(
	unsigned format,const struct hdmirx_timing*timing,unsigned*stride_y,unsigned*stride_uv,unsigned*y_size,unsigned*uv_offset,unsigned*frame_size
);
extern void hdmirx_disable_all_interrupts(snps_hdmirx*rx);
extern void hdmirx_signal_interrupts(snps_hdmirx*rx,bool enable);
extern void hdmirx_stop_stream_locked(snps_hdmirx*rx,bool reset_dma);
extern void hdmirx_state_lock_test_set_hook(
	void(*hook)(snps_hdmirx*rx,void*data),void*data
);
extern int hdmirx_publish_capture(snps_hdmirx*rx,void*capture,dma_addr_t dma,size_t size);
extern int hdmirx_alloc_capture(snps_hdmirx*rx);
extern void hdmirx_capture_test_set_hook(
	void(*hook)(snps_hdmirx*rx,void*capture,dma_addr_t dma,void*data),void*data
);
extern void hdmirx_capture_test_set_size(size_t size);
extern void hdmirx_release_capture(snps_hdmirx*rx);
extern void hdmirx_dma_format_config(snps_hdmirx*rx);
extern int hdmirx_start_stream_locked(snps_hdmirx*rx,hdmirx_file*owner);
extern void hdmirx_program_buffer(snps_hdmirx*rx,unsigned index);
extern bool hdmirx_hdmi_irq(unsigned irq,void*argument);
extern bool hdmirx_dma_irq(unsigned irq,void*argument);
extern bool hdmirx_cec_irq(unsigned irq,void*argument);
extern int hdmirx_worker(void*argument);
extern int hdmirx_register_irqs(snps_hdmirx*rx);
extern int hdmirx_unregister_irqs(snps_hdmirx*rx);
extern int hdmirx_initial_hw_setup(snps_hdmirx*rx);
extern int hdmirx_open(file*fo,void*data);
extern int hdmirx_close(file*fo);
extern int hdmirx_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
);
extern int hdmirx_read_event(
	file*fo,void*buffer,size_t length,size_t*done,off_t*pos
);
extern int hdmirx_read_event_user(file*fo,mm_struct*mm,uintn_t buffer,size_t length,size_t*done);
extern uint32_t hdmirx_poll(file*fo,poll_table*table);
extern int hdmirx_map(file*fo,uintptr_t*address,off_t offset,size_t length,file_flag flag);
extern int hdmirx_get_size(file*fo,size_t*size);
extern int hdmirx_ioctl_get_status(snps_hdmirx*rx,uint64_t value,mm_struct*mm);
extern int hdmirx_ioctl_get_edid(snps_hdmirx*rx,uint64_t value,mm_struct*mm);

#endif
