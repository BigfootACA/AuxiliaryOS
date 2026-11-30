/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_INTERACTION_DISPLAY_LINKS_H
#define _KERNEL_INTERACTION_DISPLAY_LINKS_H

#include<kernel/interaction/display/display-pipeline.h>

typedef struct display_mipi_dsi_host display_mipi_dsi_host;
typedef struct display_mipi_dsi_host_ops display_mipi_dsi_host_ops;
typedef struct display_mipi_dsi_device display_mipi_dsi_device;
typedef struct display_panel display_panel;
typedef struct display_panel_ops display_panel_ops;
typedef struct display_panel_follower display_panel_follower;
typedef struct display_panel_follower_ops display_panel_follower_ops;
typedef struct display_dsc_config display_dsc_config;
typedef struct display_dsc_rc_range display_dsc_rc_range;
typedef struct display_dp_aux display_dp_aux;
typedef struct display_dp_aux_ops display_dp_aux_ops;
typedef struct display_dp_link display_dp_link;

#define MIPI_DSI_MODE_VIDEO BIT(0)
#define MIPI_DSI_MODE_VIDEO_BURST BIT(1)
#define MIPI_DSI_MODE_VIDEO_SYNC_PULSE BIT(2)
#define MIPI_DSI_MODE_VIDEO_AUTO_VERT BIT(3)
#define MIPI_DSI_MODE_VIDEO_HSE BIT(4)
#define MIPI_DSI_MODE_VIDEO_NO_HFP BIT(5)
#define MIPI_DSI_MODE_VIDEO_NO_HBP BIT(6)
#define MIPI_DSI_MODE_VIDEO_NO_HSA BIT(7)
#define MIPI_DSI_MODE_NO_EOT_PACKET BIT(9)
#define MIPI_DSI_CLOCK_NON_CONTINUOUS BIT(10)
#define MIPI_DSI_MODE_LPM BIT(11)
#define MIPI_DSI_HS_PKT_END_ALIGNED BIT(12)
#define MIPI_DSI_MSG_USE_LPM BIT(0)
#define MIPI_DSI_FMT_RGB888 0U
#define MIPI_DSI_FMT_RGB666 1U
#define MIPI_DSI_FMT_RGB666_PACKED 2U
#define MIPI_DSI_FMT_RGB565 3U
#define MIPI_DSI_FMT_RGB101010 4U
#define MIPI_DSI_GENERIC_SHORT_WRITE_0_PARAM 0x03U
#define MIPI_DSI_GENERIC_SHORT_WRITE_1_PARAM 0x13U
#define MIPI_DSI_GENERIC_SHORT_WRITE_2_PARAM 0x23U
#define MIPI_DSI_DCS_SHORT_WRITE             0x05U
#define MIPI_DSI_DCS_SHORT_WRITE_PARAM       0x15U
#define MIPI_DSI_DCS_READ                    0x06U
#define MIPI_DSI_GENERIC_LONG_WRITE          0x29U
#define MIPI_DSI_DCS_LONG_WRITE              0x39U
#define MIPI_DSI_PICTURE_PARAMETER_SET       0x0aU
#define MIPI_DCS_ENTER_SLEEP_MODE            0x10U
#define MIPI_DCS_EXIT_SLEEP_MODE             0x11U
#define MIPI_DCS_SET_DISPLAY_OFF             0x28U
#define MIPI_DCS_SET_DISPLAY_ON              0x29U
#define DISPLAY_DSC_NUM_BUF_RANGES 15U

struct display_dsc_rc_range{
	uint8_t range_min_qp;
	uint8_t range_max_qp;
	uint8_t range_bpg_offset;
};

struct display_dsc_config{
	uint8_t dsc_version_major;
	uint8_t dsc_version_minor;
	uint8_t line_buf_depth;
	uint8_t bits_per_component;
	uint8_t slice_count;
	uint16_t slice_width;
	uint16_t slice_height;
	uint16_t pic_width;
	uint16_t pic_height;
	uint16_t bits_per_pixel;
	bool convert_rgb;
	bool simple_422;
	bool block_pred_enable;
	bool vbr_enable;
	bool native_422;
	bool native_420;
	uint8_t rc_tgt_offset_high;
	uint8_t rc_tgt_offset_low;
	uint8_t rc_edge_factor;
	uint8_t rc_quant_incr_limit0;
	uint8_t rc_quant_incr_limit1;
	uint16_t initial_xmit_delay;
	uint16_t initial_dec_delay;
	uint8_t first_line_bpg_offset;
	uint8_t flatness_min_qp;
	uint8_t flatness_max_qp;
	uint16_t initial_offset;
	uint16_t rc_model_size;
	uint8_t initial_scale_value;
	uint8_t mux_word_size;
	uint16_t scale_decrement_interval;
	uint16_t scale_increment_interval;
	uint16_t nfl_bpg_offset;
	uint16_t slice_bpg_offset;
	uint16_t final_offset;
	uint16_t slice_chunk_size;
	uint16_t rc_bits;
	uint16_t rc_buf_thresh[DISPLAY_DSC_NUM_BUF_RANGES-1U];
	display_dsc_rc_range rc_range_params[DISPLAY_DSC_NUM_BUF_RANGES];
	uint8_t second_line_bpg_offset;
	uint16_t nsl_bpg_offset;
	uint16_t second_line_offset_adj;
};

struct display_mipi_dsi_host_ops{
	int(*attach)(
		display_mipi_dsi_host*host,unsigned lanes,uint32_t format,
		uint32_t mode_flags
	);
	void(*detach)(display_mipi_dsi_host*host);
	/* Transfers return a byte count or negative errno; lifecycle ops return status. */
	int(*transfer)(
		display_mipi_dsi_host*host,uint8_t channel,uint8_t type,
		const void*tx,size_t tx_len,void*rx,size_t rx_len
	);
	int(*transfer_flags)(
		display_mipi_dsi_host*host,uint8_t channel,uint8_t type,
		const void*tx,size_t tx_len,void*rx,size_t rx_len,uint32_t flags
	);
	int(*configure_dsc)(
		display_mipi_dsi_host*host,const display_dsc_config*config
	);
};

struct display_mipi_dsi_host{
	device*dev;
	const display_mipi_dsi_host_ops*ops;
	display_bridge*bridge;
	display_mipi_dsi_host*next;
	unsigned attachment_count;
	bool registered;
	void*private;
};

struct display_mipi_dsi_device{
	device*dev;
	display_mipi_dsi_host*host;
	unsigned lanes;
	uint32_t format;
	uint32_t mode_flags;
	const display_dsc_config*dsc;
	uint8_t channel;
	mutex lock;
	bool attached;
};

struct display_panel_ops{
	int(*prepare)(display_panel*panel);
	int(*enable)(display_panel*panel);
	int(*disable)(display_panel*panel);
	int(*unprepare)(display_panel*panel);
	int(*get_modes)(display_panel*panel,display_timing*timings,size_t capacity);
	/* Take over a panel the firmware left on and streaming: hold what enable would, send nothing. */
	int(*adopt)(display_panel*panel);
};

struct display_panel_follower_ops{
	int(*panel_prepared)(display_panel_follower*follower);
	int(*panel_unpreparing)(display_panel_follower*follower);
};

struct display_panel_follower{
	device*dev;
	const display_panel_follower_ops*ops;
	display_panel*panel;
	display_panel_follower*next;
	display_panel_follower*registry_next;
	of_node panel_node;
	/* Serializes this follower's panel callbacks. */
	mutex callback_lock;
	completion idle;
	int prepare_error;
	int cleanup_error;
	/* Protected by panel_registry_lock; notification errors do not veto a panel. */
	unsigned int callbacks;
	uint64_t notify_epoch;
	bool removing;
	bool registered;
	/* The prepare callback owns a matching unprepare callback. */
	bool prepared;
	void*private;
};

#define DISPLAY_PANEL_CLEANUP_PREPARE BIT(0)
#define DISPLAY_PANEL_CLEANUP_ENABLE BIT(1)

struct display_panel{
	device*dev;
	const display_panel_ops*ops;
	backlight_device*backlight;
	display_panel*next;
	display_panel_follower*followers;
	display_timing timing;
	/* Active area in millimetres, 0 when unknown; DT width-mm/height-mm fill it otherwise. */
	uint32_t width_mm;
	uint32_t height_mm;
	display_safe_area safe_area;
	/* Clockwise output rotation from the DT rotation property, 0 when absent. */
	uint32_t rotation;
	mutex lock;
	/* Unfinished teardown stages, including partially failed activation. */
	unsigned int cleanup_pending;
	bool registered;
	bool prepared;
	bool enabled;
	bool timing_valid;
	void*private;
};

extern int display_mipi_dsi_host_register(display_mipi_dsi_host*host);
extern int display_mipi_dsi_host_unregister(display_mipi_dsi_host*host);
extern display_mipi_dsi_host*display_mipi_dsi_host_find(of_node*node);
extern int display_mipi_dsi_device_init(
	display_mipi_dsi_device*dsi,device*dev,display_mipi_dsi_host*host,
	uint8_t channel,unsigned lanes,uint32_t format,uint32_t mode_flags
);
extern int display_mipi_dsi_attach(display_mipi_dsi_device*dsi);
extern void display_mipi_dsi_detach(display_mipi_dsi_device*dsi);
extern int display_mipi_dsi_transfer(
	display_mipi_dsi_device*dsi,uint8_t type,const void*tx,size_t tx_len,
	void*rx,size_t rx_len
);
extern int display_mipi_dsi_generic_write(
	display_mipi_dsi_device*dsi,const void*data,size_t length
);
extern int display_mipi_dsi_dcs_write_buffer(
	display_mipi_dsi_device*dsi,const void*data,size_t length
);
extern int display_mipi_dsi_dcs_write(
	display_mipi_dsi_device*dsi,uint8_t command,const void*data,size_t length
);
extern int display_mipi_dsi_picture_parameter_set(
	display_mipi_dsi_device*dsi,const uint8_t pps[128]
);
extern int display_dsc_compute_rc_parameters(display_dsc_config*config);
extern int display_dsc_pack_pps(
	const display_dsc_config*config,uint8_t pps[128]
);
extern int display_panel_register(display_panel*panel);
/*
 * Read a panel node's rotation property, which as in Linux panel-common counts
 * counter-clockwise, and give the clockwise turn an output applies for it.
 * ENOENT without the property, EINVAL for a value other than 0/90/180/270.
 */
extern int display_of_read_rotation(of_node*node,uint32_t*clockwise);
/* The largest panel side in millimetres a size property may state. */
#define DISPLAY_PANEL_MAX_MM 4000U
/*
 * A panel's active area in millimetres, panel-common terms: its live
 * width-mm/height-mm, else a machine description's pair. ENODATA when the live
 * node states any of live_names (the caller's own binding, NULL-terminated, may
 * be NULL) or half a panel-common size, or nothing gives one; EINVAL, logged,
 * when the size found is malformed or outside 1 to DISPLAY_PANEL_MAX_MM.
 * Both outputs are zeroed first.
 */
extern int display_panel_common_size(of_node*panel,const char*const*live_names,
	uint32_t*width_mm,uint32_t*height_mm);
extern int display_panel_unregister(display_panel*panel);
extern display_panel*display_panel_find(of_node*node);
extern int display_panel_prepare(display_panel*panel);
extern int display_panel_enable(display_panel*panel);
extern int display_panel_adopt(display_panel *panel);
extern int display_panel_disable(display_panel*panel);
extern int display_panel_unprepare(display_panel*panel);
extern int display_panel_get_modes(
	display_panel*panel,display_timing*timings,size_t capacity
);
extern int display_panel_set_timing(
	display_panel*panel,const display_timing*timing
);
extern int display_panel_get_timing(
	display_panel*panel,display_timing*timing
);
extern int display_panel_follower_register(display_panel_follower*follower);
extern int display_panel_follower_unregister(display_panel_follower*follower);
/* Notify followers of a panel node managed outside the display_panel registry. */
extern int display_panel_follower_notify_prepared(of_node*panel_node);
extern int display_panel_follower_notify_unpreparing(of_node*panel_node);

#define DISPLAY_DP_AUX_NATIVE_WRITE 0x8
#define DISPLAY_DP_AUX_NATIVE_READ 0x9
#define DISPLAY_DP_AUX_I2C_WRITE 0x0
#define DISPLAY_DP_AUX_I2C_READ 0x1

struct display_dp_aux_ops{
	int(*transfer)(
		display_dp_aux*aux,uint8_t request,uint32_t address,
		void*buffer,size_t size
	);
	int(*configure_link)(
		display_dp_aux*aux,uint32_t rate_khz,unsigned lanes,
		bool enhanced_framing
	);
	int(*enable_stream)(display_dp_aux*aux,const display_timing*timing);
	void(*disable_stream)(display_dp_aux*aux);
};

struct display_dp_aux{
	device*dev;
	const char*name;
	const display_dp_aux_ops*ops;
	display_bridge*bridge;
	display_dp_aux*next;
	bool registered;
	void*private;
};

struct display_dp_link{
	uint8_t revision;
	uint8_t training_interval;
	uint32_t max_rate_khz;
	uint32_t current_rate_khz;
	uint32_t supported_rates_khz[8];
	unsigned max_lanes;
	unsigned current_lanes;
	unsigned supported_rate_count;
	unsigned current_rate_index;
	bool enhanced_framing;
	bool tps3_supported;
	bool tps4_supported;
	bool downspread_supported;
	bool use_rate_table;
	bool configured;
	bool stream_enabled;
};

extern int display_dp_aux_register(display_dp_aux*aux);
extern int display_dp_aux_unregister(display_dp_aux*aux);
extern int display_dp_aux_transfer(
	display_dp_aux*aux,uint8_t request,uint32_t address,void*buffer,size_t size
);
extern int display_dp_dpcd_read(
	display_dp_aux*aux,uint32_t address,void*buffer,size_t size
);
extern int display_dp_dpcd_write(
	display_dp_aux*aux,uint32_t address,const void*buffer,size_t size
);
extern int display_dp_link_probe(display_dp_aux*aux,display_dp_link*link);
extern int display_dp_link_configure(
	display_dp_aux*aux,display_dp_link*link,uint32_t rate_khz,unsigned lanes
);
extern int display_dp_stream_enable(
	display_dp_aux*aux,display_dp_link*link,const display_timing*timing
);
extern void display_dp_stream_disable(
	display_dp_aux*aux,display_dp_link*link
);

extern int console_populate(void);
/* Attach one console backend to an output; a missing backend leaves it unchanged. */
extern int console_populate_one(device*dev,const driver*drv);

#endif
