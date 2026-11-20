/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_INTERACTION_INPUT_TOUCHSCREEN_NOVATEK_NT36532_H
#define KERNEL_DRIVERS_INTERACTION_INPUT_TOUCHSCREEN_NOVATEK_NT36532_H

#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/spi.h>
#include<kernel/core/driver.h>
#include<kernel/firmware/firmware.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/power/regulator.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>

#define NVT_DUMMY_BYTES              1U
#define NVT_PAGE_SET_CMD             0xffU
#define NVT_CHIP_VER_TRIM_ADDR       0x1fb104U
#define NVT_ENB_CASC_ADDR            0x1fb12cU
#define NVT_ENB_CASC_SINGLE          BIT(0)
#define NVT_SWRST_SIF_ADDR           0x1fb43eU
#define NVT_CMD_BOOTLOADER_RESET     0x69U
#define NVT_EVENT_BUF_ADDR_SINGLE    0x125800U
#define NVT_EVENT_BUF_ADDR_CASCADE   0x11c400U
#define NVT_EVENT_MAP_HOST_CMD       0x50U
#define NVT_EVENT_MAP_RESET_COMPLETE 0x60U
#define NVT_EVENT_MAP_FWINFO         0x78U
#define NVT_HOST_CMD_DEEP_SLEEP      0x11U
/* The host command byte selects active or low-rate idle scanning. */
#define NVT_CMD_PREFIX               0xbfU
#define NVT_CMD_OP_MODE              0x01U
#define NVT_OP_ACTIVE                1U
#define NVT_OP_IDLE                  2U
#define NVT_IDLE_FRAMES              256U
#define NVT_CMD_TRIES                10U
#define NVT_CMD_POLL_US              10000U
#define NVT_RESET_STATE_INIT         0xa0U
#define NVT_RESET_STATE_MAX          0xafU
#define NVT_MAX_FINGERS              10U
#define NVT_EVENT_BUF_LEN            256U
#define NVT_FRAME_HDR_LEN            64U
#define NVT_FRAME_CRC_LEN            8U
#define NVT_FRAME_CRC_LEN_BAR        16U
#define NVT_FRAME_NUM_COL            48U
#define NVT_FRAME_NUM_ROW            49U
#define NVT_FRAME_DATA_TYPE          56U
#define NVT_FRAME_TYPE_FINGER        3U
#define NVT_MAX_COLS                 64U
#define NVT_MAX_ROWS                 48U
#define NVT_MAX_CELLS                (NVT_MAX_COLS*NVT_MAX_ROWS)
#define NVT_FRAME_BUF_LEN            (NVT_FRAME_HDR_LEN+NVT_MAX_CELLS*2U+2U)
#define NVT_TOUCH_ON                 200
#define NVT_TOUCH_OFF                60
#define NVT_BASELINE_LIMIT           40
#define NVT_TRACK_DIST               400U
#define NVT_PRESSURE_MAX             4095
#define NVT_XFER_LEN                 128U
#define NVT_FW_XFER_LEN              4096U
#define NVT36_EVENT_BUF_ADDR         0x130900U
#define NVT36_POINT_DATA_LEN         108U
#define NVT36_TOUCH_RECORD_LEN       6U
#define NVT36_TOUCH_ENTER            1U
#define NVT36_TOUCH_MOVING           2U
#define NVT36_FW_XFER_LEN            15360U
#define NVT36_FW_MAX_PARTITIONS      32U
#define NVT36_DEFAULT_FW_NAME        "novatek_ts_csot_3k_fw.bin"

typedef enum nvt_variant{
	NVT_VARIANT_NT36532,
	NVT_VARIANT_NT36536,
}nvt_variant;

extern nvt_variant nvt_dt_variant(of_node*node);

typedef struct nvt36_partition{
	uint32_t bin_addr;
	uint32_t sram_addr;
	uint32_t size;
	uint32_t crc;
}nvt36_partition;

typedef struct nvt_contact{
	bool active;
	uint32_t x;
	uint32_t y;
}nvt_contact;

typedef struct nvt_ts{
	spi_device*spi;
	device dev;
	input_dev input;
	touchscreen_properties prop;
	display_panel_follower follower;
	regulator*supplies[2];
	const char*fw_names[2];
	unsigned fw_count;
	/* Requested at probe and downloaded to SRAM on every power-up. */
	const firmware*fw;
	const char*fw_name;
	unsigned supplies_enabled;
	nvt_variant variant;
	uint32_t event_buf;
	unsigned cols;
	unsigned rows;
	bool cascade;
	bool baseline_valid;
	bool chip_identified;
	bool firmware_loaded;
	unsigned irq_events;
	unsigned reports;
	unsigned events;
	unsigned event_errors;
	bool input_registered;
	bool follower_registered;
	/* Bound through the vendor's novatek,NVT-ts-spi node. */
	bool downstream;
	gpio_desc*irq_gpio;
	mutex lock;
	uint8_t*tx_buf;
	uint8_t*rx_buf;
	uint8_t*frame_tx;
	uint8_t*frame_rx;
	int16_t*baseline;
	int16_t*diff;
	uint16_t*stack;
	uint64_t*covered;
	nvt_contact contacts[NVT_MAX_FINGERS];
	/* The scan mode in force, the one to switch to after this frame, and frames since the last contact. */
	bool op_idle;
	uint8_t op_request;
	uint16_t quiet_frames;
	completion irq_event;
	task*irq_worker;
	unsigned irq;
	bool irq_registered;
	bool worker_started;
	bool running;
	bool irq_pending;
	bool stopping;
}nvt_ts;

extern uint32_t nvt_get_le32(const uint8_t*data);
extern uint16_t nvt_get_le16(const uint8_t*data);
extern int nvt_spi_write_raw(nvt_ts*ts,uint8_t*buffer,size_t length);
extern int nvt_spi_write(nvt_ts*ts,uint8_t offset,const uint8_t*data,size_t count);
extern int nvt_spi_read(nvt_ts*ts,uint8_t offset,uint8_t*data,size_t count);
extern int nvt_set_page(nvt_ts*ts,uint32_t address);
extern int nvt_write_addr(nvt_ts*ts,uint32_t address,uint8_t value);
extern int nvt_read_addr(nvt_ts*ts,uint32_t address,uint8_t*data,size_t count);
/* The caller must hold ts->lock while using the shared SPI buffers. */
extern int nvt_deep_sleep(nvt_ts*ts);
extern int nvt_stop(nvt_ts*ts);
extern int nvt_command(nvt_ts*ts,uint8_t command,uint16_t parameter);
extern int nvt_bootloader_reset(nvt_ts*ts);
extern int nvt_detect_cascade(nvt_ts*ts);
extern int nvt_check_chip_id(nvt_ts*ts);
extern int nvt_follow_panel(nvt_ts*ts);
extern int nvt_get_fw_info(nvt_ts*ts);
extern int nvt_read_raw_frame(nvt_ts*ts,size_t count);
extern int nvt_fw_downstream_names(nvt_ts*ts);
extern int nvt_fw_request(nvt_ts*ts);
extern int nvt_fw_load(nvt_ts*ts);
extern int nvt_process_frame(nvt_ts*ts);
extern bool nvt36_trim_matches(const uint8_t id[6]);
extern int nvt36_parse_firmware(
	const firmware*fw,nvt36_partition*parts,unsigned*count,bool*cascade
);
extern bool nvt36_valid_checksum(const uint8_t*data);
extern bool nvt36_process_packet(nvt_ts*ts,const uint8_t*data);
extern int nvt36_validate_firmware_info(const uint8_t info[38],uint16_t*pid);
extern int nvt36_identify(nvt_ts*ts);
extern int nvt36_fw_load(nvt_ts*ts);
extern int nvt36_process_event(nvt_ts*ts);

#endif
