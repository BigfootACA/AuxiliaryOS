/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_QCOM_DP_QCOM_DP_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_QCOM_DP_QCOM_DP_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<stdlib.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include <kernel/soc/dma-handoff.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/display-edid.h>
#include<kernel/interaction/display/display-dp-mst.h>
#include<kernel/interaction/display/display-dp-events.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include"../qcom-display.h"

#define DP_MAX_CLOCKS                         8U
#define DP_DEFAULT_MAX_RATE_KHZ               540000U
#define DP_MAX_LINK_CANDIDATES                24U
#define DP_STANDARD_RATE_COUNT                4U
#define DP_TPG_REGISTER_COUNT                 19U
#define DP_AHB_MIN_SIZE                       0x034U
#define DP_AUX_MIN_SIZE                       0x0c0U
#define DP_LINK_MIN_SIZE                      0x400U
#define DP_P0_MIN_SIZE                        0x08cU
#define DP_LEGACY_AHB_OFFSET                  0x000U
#define DP_LEGACY_AHB_SIZE                    0x200U
#define DP_LEGACY_AUX_OFFSET                  0x200U
#define DP_LEGACY_AUX_SIZE                    0x200U
#define DP_LEGACY_LINK_OFFSET                 0x400U
#define DP_LEGACY_LINK_SIZE                   0xc00U
#define DP_LEGACY_P0_OFFSET                   0x1000U
#define DP_LEGACY_P0_SIZE                     0x400U

#define REG_DP_HW_VERSION                     0x000U
#define REG_DP_SW_RESET                       0x010U
#define DP_SW_RESET                           BIT(0)
#define REG_DP_INTR_STATUS                    0x020U
#define REG_DP_INTR_STATUS2                   0x024U
#define REG_DP_INTR_STATUS5                   0x034U
#define DP_INTR_MST0_VCPF_SENT                 BIT(0)
#define DP_INTR_MST1_VCPF_SENT                 BIT(3)
#define DP_MST_VCPF_IRQS                       (BIT(0) | BIT(3))

#define DP_INTR_HPD                           BIT(0)
#define DP_INTR_AUX_XFER_DONE                 BIT(3)
#define DP_INTR_WRONG_ADDR                    BIT(6)
#define DP_INTR_TIMEOUT                       BIT(9)
#define DP_INTR_NACK_DEFER                    BIT(12)
#define DP_INTR_WRONG_DATA_CNT                BIT(15)
#define DP_INTR_I2C_NACK                      BIT(18)
#define DP_INTR_I2C_DEFER                     BIT(21)
#define DP_INTR_PLL_UNLOCKED                  BIT(24)
#define DP_INTR_AUX_ERROR                     BIT(27)
#define DP_INTR_READY_FOR_VIDEO               BIT(0)
#define DP_INTR_IDLE_PATTERN_SENT             BIT(3)
#define DP_INTR_FRAME_END                     BIT(6)
#define DP_INTR_CRC_UPDATED                   BIT(9)
#define DP_INTR_ACK_SHIFT                     1U
#define DP_INTR_MASK_SHIFT                    2U
#define DP_AUX_NATIVE_IRQS (DP_INTR_AUX_XFER_DONE|DP_INTR_WRONG_ADDR|DP_INTR_TIMEOUT|DP_INTR_NACK_DEFER|DP_INTR_WRONG_DATA_CNT)
#define DP_AUX_I2C_IRQS (DP_INTR_I2C_NACK|DP_INTR_I2C_DEFER)
#define DP_AUX_IRQS (DP_AUX_NATIVE_IRQS|DP_AUX_I2C_IRQS|DP_INTR_PLL_UNLOCKED|DP_INTR_AUX_ERROR)
#define DP_STREAM_IRQS (DP_INTR_READY_FOR_VIDEO|DP_INTR_IDLE_PATTERN_SENT|DP_INTR_FRAME_END|DP_INTR_CRC_UPDATED)

#define REG_DP_HPD_CTRL                       0x000U
#define DP_HPD_CTRL_ENABLE                    BIT(0)
#define REG_DP_HPD_INT_STATUS                 0x004U
#define REG_DP_HPD_INT_ACK                    0x008U
#define REG_DP_HPD_INT_MASK                   0x00cU
#define DP_HPD_PLUG                           BIT(0)
#define DP_HPD_IRQ                            BIT(1)
#define DP_HPD_REPLUG                         BIT(2)
#define DP_HPD_UNPLUG                         BIT(3)
#define DP_HPD_IRQS (DP_HPD_PLUG|DP_HPD_IRQ|DP_HPD_REPLUG|DP_HPD_UNPLUG)
#define DP_HPD_STATE_CONNECTED                0x40000000U
#define DP_HPD_STATE_MASK                     0xe0000000U
#define REG_DP_HPD_REFTIMER                   0x018U
#define DP_HPD_REFTIMER_ENABLE                BIT(16)
#define REG_DP_HPD_EVENT_TIME_0               0x01cU
#define REG_DP_HPD_EVENT_TIME_1               0x020U
#define DP_HPD_EVENT_TIME_0                   0x03e800faU
#define DP_HPD_EVENT_TIME_1                   0x01f407d0U

#define REG_DP_AUX_CTRL                       0x030U
#define DP_AUX_CTRL_ENABLE                    BIT(0)
#define DP_AUX_CTRL_RESET                     BIT(1)
#define REG_DP_AUX_DATA                       0x034U
#define DP_AUX_DATA_READ                      BIT(0)
#define DP_AUX_DATA_OFFSET                    8U
#define DP_AUX_DATA_INDEX_OFFSET              16U
#define DP_AUX_DATA_INDEX_WRITE               BIT(31)
#define REG_DP_AUX_TRANS_CTRL                 0x038U
#define DP_AUX_TRANS_I2C                      BIT(8)
#define DP_AUX_TRANS_GO                       BIT(9)
#define DP_AUX_TRANS_NO_SEND_ADDR             BIT(10)
#define DP_AUX_TRANS_NO_SEND_STOP             BIT(11)
#define REG_DP_TIMEOUT_COUNT                  0x03cU
#define REG_DP_AUX_LIMITS                     0x040U
#define REG_DP_PHY_AUX_INTERRUPT_CLEAR        0x04cU
#define REG_DP_PHY_AUX_INTERRUPT_STATUS       0x0bcU

#define REG_DP_MAINLINK_CTRL                  0x000U
#define DP_MAINLINK_ENABLE                    BIT(0)
#define DP_MAINLINK_RESET                     BIT(1)
#define DP_MAINLINK_FB_BOUNDARY               BIT(25)
#define DP_MAINLINK_MST                       (BIT(8)|BIT(26))
#define REG_DP_MST_SLOTS_LOW                   0x404U
#define REG_DP_MST_SLOTS_HIGH                  0x408U
#define REG_DP_MST_STREAM1_SLOTS_LOW            0x40cU
#define REG_DP_MST_STREAM1_SLOTS_HIGH           0x410U
#define REG_DP_MST_RATE_GOVERNOR               0x4f8U
#define REG_DP_MST_STREAM1_RATE_GOVERNOR       0x4fcU
#define REG_DP_MST_ACT                         0x500U
#define REG_DP_STATE_CTRL                     0x004U
#define DP_STATE_TPS1                         BIT(0)
#define DP_STATE_TPS2                         BIT(1)
#define DP_STATE_TPS3                         BIT(2)
#define DP_STATE_TPS4                         BIT(3)
#define DP_STATE_SEND_VIDEO                   BIT(7)
#define DP_STATE_PUSH_IDLE                    BIT(8)
#define DP_STATE_MST0_PUSH_VCPF                BIT(12)
#define DP_STATE_MST1_PUSH_VCPF                BIT(14)
#define REG_DP_CONFIGURATION_CTRL             0x008U
#define DP_CONFIG_SYNC_CLK                    BIT(0)
#define DP_CONFIG_STATIC_MN                   BIT(1)
#define DP_CONFIG_PROGRESSIVE                 BIT(2)
#define DP_CONFIG_ENHANCED                    BIT(6)
#define DP_CONFIG_LANES_SHIFT                 4U
#define DP_CONFIG_BPC_SHIFT                   8U
#define DP_CONFIG_LSCLK_SHIFT                 13U
#define REG_DP_SOFTWARE_MVID                  0x010U
#define REG_DP_SOFTWARE_NVID                  0x018U
#define REG_DP_TOTAL_HOR_VER                  0x01cU
#define REG_DP_START_HOR_VER_FROM_SYNC        0x020U
#define REG_DP_HSYNC_VSYNC_WIDTH_POLARITY     0x024U
#define REG_DP_ACTIVE_HOR_VER                 0x028U
#define REG_DP_MISC1_MISC0                    0x02cU
#define DP_MISC0_SYNCHRONOUS_CLK              BIT(0)
#define DP_MISC0_BPC_8                        (BIT(0)<<5)
#define REG_DP_VALID_BOUNDARY                 0x030U
#define REG_DP_VALID_BOUNDARY_2               0x034U
#define REG_DP_LOGICAL2PHYSICAL_LANE_MAPPING  0x038U
#define REG_DP_MAINLINK_READY                 0x040U
#define DP_MAINLINK_READY_VIDEO               BIT(0)
#define DP_MAINLINK_READY_TRAIN_SHIFT         3U
#define REG_DP_MAINLINK_LEVELS                0x044U
#define REG_DP_TU                             0x04cU
#define REG_DP_COMPRESSION_MODE_CTRL          0x180U
#define REG_DP1_CONFIGURATION_CTRL            0x400U
#define REG_DP1_SOFTWARE_MVID                 0x414U
#define REG_DP1_SOFTWARE_NVID                 0x418U
#define REG_DP1_TOTAL_HOR_VER                 0x41cU
#define REG_DP1_START_HOR_VER_FROM_SYNC       0x420U
#define REG_DP1_HSYNC_VSYNC_WIDTH_POLARITY    0x424U
#define REG_DP1_ACTIVE_HOR_VER                0x428U
#define REG_DP1_MISC1_MISC0                   0x42cU
#define REG_DP1_COMPRESSION_MODE_CTRL         0x560U

#define MMSS_DP_BIST_ENABLE                   0x000U
#define MMSS_DP_TIMING_ENGINE_EN              0x010U
#define DP_TIMING_ENGINE_ENABLE               BIT(0)
#define DP_TIMING_ENGINE_MST                   BIT(8)
#define MMSS_DP_INTF_CONFIG                   0x014U
#define DP_INTF_CONFIG_DATABUS_WIDEN          BIT(4)
#define MMSS_DP_INTF_HSYNC_CTL                0x018U
#define MMSS_DP_INTF_VSYNC_PERIOD_F0          0x01cU
#define MMSS_DP_INTF_VSYNC_PERIOD_F1          0x020U
#define MMSS_DP_INTF_VSYNC_PULSE_WIDTH_F0     0x024U
#define MMSS_DP_INTF_VSYNC_PULSE_WIDTH_F1     0x028U
#define MMSS_DP_INTF_DISPLAY_V_START_F0       0x02cU
#define MMSS_DP_INTF_DISPLAY_V_START_F1       0x030U
#define MMSS_DP_INTF_DISPLAY_V_END_F0         0x034U
#define MMSS_DP_INTF_DISPLAY_V_END_F1         0x038U
#define MMSS_DP_INTF_ACTIVE_V_START_F0        0x03cU
#define MMSS_DP_INTF_ACTIVE_V_START_F1        0x040U
#define MMSS_DP_INTF_ACTIVE_V_END_F0          0x044U
#define MMSS_DP_INTF_ACTIVE_V_END_F1          0x048U
#define MMSS_DP_INTF_DISPLAY_HCTL             0x04cU
#define MMSS_DP_INTF_ACTIVE_HCTL              0x050U
#define MMSS_DP_INTF_POLARITY_CTL             0x058U
#define MMSS_DP_TPG_MAIN_CONTROL              0x060U
#define MMSS_DP_TPG_VIDEO_CONFIG              0x064U
#define DP_TPG_CHECKERED_RECT_PATTERN         BIT(8)
#define DP_TPG_VIDEO_RGB8                     (BIT(2) | BIT(0))
#define MMSS_DP_DSC_DTO                       0x07cU
#define MMSS_DP_DSC_DTO_COUNT                 0x084U
#define MMSS_DP_ASYNC_FIFO_CONFIG              0x088U

#define DP_DPCD_LINK_BW_SET                   0x100U
#define DP_DPCD_LANE_COUNT_SET                0x101U
#define DP_DPCD_TRAINING_PATTERN_SET          0x102U
#define DP_DPCD_TRAINING_LANE0_SET            0x103U
#define DP_DPCD_DOWNSPREAD_CTRL               0x107U
#define DP_DPCD_CODING_SET                    0x108U
#define DP_DPCD_LINK_RATE_SET                 0x115U
#define DP_DPCD_EDP_CONFIGURATION_CAP         0x00dU
#define DP_DPCD_EDP_CONFIGURATION_SET         0x10aU
#define DP_DPCD_LANE_STATUS                   0x202U
#define DP_DPCD_SET_POWER                     0x600U
#define DP_SET_POWER_D0                       0x1U
#define DP_SET_POWER_D3                       0x2U
#define DP_LINK_SCRAMBLING_DISABLE            BIT(5)
#define DP_LANE_COUNT_ENHANCED                BIT(7)
#define DP_SPREAD_AMP_0_5                     BIT(4)
#define DP_SET_ANSI_8B10B                     BIT(0)
#define DP_ALTERNATE_SCRAMBLER_RESET_CAP      BIT(0)
#define DP_ALTERNATE_SCRAMBLER_RESET_ENABLE   BIT(0)
#define DP_TRAIN_PATTERN_DISABLE              0U
#define DP_TRAIN_PATTERN_1                    1U
#define DP_TRAIN_PATTERN_2                    2U
#define DP_TRAIN_PATTERN_3                    3U
#define DP_TRAIN_PATTERN_4                    7U
#define DP_LANE_CR_DONE                       BIT(0)
#define DP_LANE_CHANNEL_EQ_DONE               BIT(1)
#define DP_LANE_SYMBOL_LOCKED                 BIT(2)
#define DP_INTERLANE_ALIGN_DONE               BIT(0)
#define DP_TRAIN_MAX_SWING                    BIT(2)
#define DP_TRAIN_PRE_SHIFT                    3U
#define DP_TRAIN_MAX_PRE                      BIT(5)
#define DP_AUX_I2C_MOT                        BIT(2)

typedef struct qcom_dp_variant{
	const char*name;
	uint32_t max_rate_khz;
	bool edp;
	bool wide_bus;
	bool mst;
}qcom_dp_variant;

typedef struct qcom_dp_region{
	uint8_t*base;
	size_t length;
}qcom_dp_region;

struct qcom_dp_link_candidate {
	uint32_t rate;
	uint8_t lanes;
};

enum qcom_dp_clock_phase {
	QCOM_DP_CLOCK_CORE,
	QCOM_DP_CLOCK_LINK,
	QCOM_DP_CLOCK_STREAM0,
	QCOM_DP_CLOCK_STREAM1,
	QCOM_DP_CLOCK_STREAM2,
	QCOM_DP_CLOCK_STREAM3,
	QCOM_DP_CLOCK_PHASE_COUNT,
};

#define QCOM_DP_MAX_STREAMS 2U

/* Link-block registers and status bits owned by one MST stream. */
struct qcom_dp_stream_layout {
	uint16_t configuration;
	uint16_t mvid;
	uint16_t nvid;
	uint16_t total;
	uint16_t start;
	uint16_t width;
	uint16_t active;
	uint16_t misc;
	uint16_t compression;
	uint16_t slots_low;
	uint16_t slots_high;
	uint16_t rate_governor;
	uint32_t vcpf_push;
	uint32_t vcpf_sent;
	uint8_t clock_phase;
};

struct qcom_dp;

/* MST streams after stream 0, which still keeps its fields in qcom_dp. */
typedef struct qcom_dp_stream {
	struct qcom_dp *dp;
	device *dev;
	char name[8];
	display_encoder encoder;
	display_bridge bridge;
	display_connector connector;
	display_plane *plane;
	display_crtc *crtc;
	qcom_dp_region regs;
	clk *pixel_clock;
	struct display_dp_mst_payload payload;
	/* Only the CPU touches the output canvases. */
	device_dma_handoff handoff;
	unsigned int index;
	uint8_t mst_port;
	uint8_t requested_port;
	bool test_pattern;
	bool port_powered;
	bool source_programmed;
	bool streaming;
	bool encoder_registered;
	bool bridge_registered;
	bool connector_registered;
	bool dpu_bound;
	bool output_initialized;
	bool identity_dirty;
	bool dma_handoff_registered;
} qcom_dp_stream;

/* Driver data of the child display device that owns an MST stream output. */
typedef struct qcom_dp_stream_output {
	display_output output;
	qcom_dp_stream *stream;
} qcom_dp_stream_output;

typedef struct qcom_dp{
	display_output output;
	device*dev;
	qcom_mdss*mdss;
	qcom_dpu*dpu;
	const qcom_dp_variant*variant;
	qcom_dp_region ahb;
	qcom_dp_region aux_regs;
	qcom_dp_region link_regs;
	qcom_dp_region p0;
	clk*clocks[DP_MAX_CLOCKS];
	uint8_t clock_phase[DP_MAX_CLOCKS];
	uint32_t clock_enabled;
	uint32_t clock_phases;
	clk*link_clock;
	clk*link_iface_clock;
	clk*pixel_clock;
	phy*dp_phy;
	display_dp_aux aux;
	/* Only the CPU touches the output canvas. */
	device_dma_handoff handoff;
	display_dp_link sink;
	struct display_dp_mst mst;
	struct display_dp_mst_payload payload;
	display_encoder encoder;
	display_bridge bridge;
	display_connector connector;
	display_plane*plane;
	display_crtc*crtc;
	mutex aux_lock;
	volatile uint32_t aux_status;
	uint8_t dpcd[16];
	uint8_t lane_map[4];
	uint32_t selected_rate_khz;
	uint32_t source_max_rate_khz;
	unsigned selected_lanes;
	unsigned source_lanes;
	unsigned clock_count;
	unsigned irq;
	unsigned int irq_trace_count;
	bool phy_initialized;
	bool phy_powered;
	bool aux_enabled;
	bool irq_registered;
	bool irq_enabled;
	bool aux_registered;
	bool encoder_registered;
	bool bridge_registered;
	bool connector_registered;
	bool output_initialized;
	bool dpu_bound;
	bool dma_handoff_registered;
	bool link_probed;
	bool trained;
	bool streaming;
	bool aux_busy;
	bool connected;
	bool mst_only;
	bool mst_port_powered;
	uint16_t mst_powered_ports;
	bool mst_source_programmed;
	bool mst_stream_configured;
	bool test_pattern;
	bool diagnostics;
	bool tpg_active;
	uint8_t pixels_per_clock;
	uint32_t tpg_timing_previous;
	uint32_t tpg_previous[DP_TPG_REGISTER_COUNT];
	bool mst_drain_pending;
	int mst_retire_error;
	uint32_t mst_fifo_previous;
	uint32_t mst_timing_previous;
	uint8_t mst_port;
	uint8_t mst_preferred_port;
	display_dp_event_subscription *events;
	display_dp_event_snapshot event_state;
	spinlock event_lock;
	completion event_ready;
	task *event_worker;
	uint64_t event_generation;
	uint64_t event_irq_sequence;
	uint64_t event_lease_id;
	unsigned int event_physical;
	unsigned int event_retries;
	unsigned int physical_lanes;
	bool events_initialized;
	bool events_stopping;
	bool events_quiescing;
	bool virtual_hpd;
	qcom_dp_stream streams[QCOM_DP_MAX_STREAMS - 1];
}qcom_dp;

static inline bool qcom_dp_mst_retained(const qcom_dp *dp)
{
	for (unsigned int i = 0; i < QCOM_DP_MAX_STREAMS - 1; i++) {
		const qcom_dp_stream *stream = &dp->streams[i];

		if (stream->payload.local || stream->payload.remote ||
		    stream->payload.retiring || stream->source_programmed)
			return true;
	}
	return dp->mst_only && (dp->payload.local || dp->payload.remote || dp->payload.retiring ||
		dp->mst_source_programmed || dp->mst_drain_pending || dp->mst_retire_error);
}

extern const uint32_t qcom_dp_standard_rates[DP_STANDARD_RATE_COUNT];
extern const display_dp_aux_ops qcom_dp_aux_ops;
extern const display_encoder_ops qcom_dp_encoder_ops;
extern const display_bridge_ops qcom_dp_bridge_ops;
extern const display_connector_ops qcom_dp_connector_ops;

extern void qcom_dp_aux_reset(qcom_dp*dp);
extern void qcom_dp_aux_set_enabled(qcom_dp*dp,bool enable);
extern int qcom_dp_probe_sink(qcom_dp*dp);
extern int qcom_dp_get_modes(display_connector*connector,display_timing*modes,size_t capacity);
extern int qcom_dp_dpcd_write_byte(qcom_dp*dp,uint32_t address,uint8_t value);
extern bool qcom_dp_sink_rate_supported(const qcom_dp*dp,uint32_t rate);
extern bool qcom_dp_mode_fits(uint32_t clock_khz,uint32_t rate_khz,unsigned lanes);
extern int qcom_dp_mode_valid(qcom_dp*dp,const display_timing*mode);
extern size_t qcom_dp_build_link_candidates(qcom_dp *dp, const display_timing *mode,
		struct qcom_dp_link_candidate candidates[DP_MAX_LINK_CANDIDATES]);
extern int qcom_dp_try_link(qcom_dp*dp,uint32_t rate_khz,unsigned lanes);
extern int qcom_dp_mainlink_disable(qcom_dp *dp);
extern void qcom_dp_mainlink_enable(qcom_dp *dp);
extern void qcom_dp_source_link_config(qcom_dp*dp);
extern int qcom_dp_program_stream(qcom_dp*dp,const display_timing*mode);
extern void qcom_dp_bridge_disable(display_bridge*bridge);
extern void qcom_dp_bridge_post_disable(display_bridge*bridge);
extern bool qcom_dp_irq(unsigned irq,void*arg);
extern int qcom_dp_map_resources(qcom_dp*dp);
extern int qcom_dp_parse_lanes(qcom_dp*dp);
extern int qcom_dp_get_clocks(qcom_dp*dp);
/* Returns a clock phase or a negative error for an unsupported name. */
extern int qcom_dp_clock_phase_for_name(const char *name);
extern int qcom_dp_enable_clocks(qcom_dp *dp, enum qcom_dp_clock_phase phase);
extern int qcom_dp_disable_clocks(qcom_dp *dp, enum qcom_dp_clock_phase phase);
extern int qcom_dp_put_clocks(qcom_dp *dp);
extern int qcom_dp_diagnostic_configure(qcom_dp *dp, unsigned int width,
				      unsigned int pattern);
extern int qcom_dp_diagnostic_probe(qcom_dp *dp);
extern unsigned int qcom_dp_pixels_per_clock(const qcom_dp *dp);
extern int qcom_dp_tpg_check(qcom_dp *dp, const display_timing *mode);
extern int qcom_dp_tpg_start(qcom_dp *dp, const display_timing *mode);
extern int qcom_dp_tpg_stop(qcom_dp *dp);
extern void qcom_dp_hardware_init(qcom_dp*dp);
extern int qcom_dp_mst_probe(qcom_dp *dp);
extern int qcom_dp_mst_port_power(qcom_dp *dp, uint8_t port, bool enabled);
extern int qcom_dp_mst_prepare(qcom_dp *dp, const display_timing *mode);
extern int qcom_dp_mst_source(qcom_dp *dp, const display_timing *mode);
extern void qcom_dp_mst_stream_config(qcom_dp *dp, bool enabled);
extern int qcom_dp_mst_activate(qcom_dp *dp);
extern int qcom_dp_mst_release_payload(qcom_dp *dp);
extern int qcom_dp_mst_shutdown(qcom_dp *dp);
extern const struct qcom_dp_stream_layout *qcom_dp_stream_layout(unsigned int index);
extern uint32_t qcom_dp_link_configuration(const qcom_dp *dp);
extern void qcom_dp_stream_timing(qcom_dp *dp, unsigned int index,
				  const display_timing *mode);
extern int qcom_dp_tpg_timing(const display_timing *mode, unsigned int width,
			      uint32_t *values);
extern void qcom_dp_tpg_program(qcom_dp_region *regs, const uint32_t *values);
extern void qcom_dp_tpg_disable(qcom_dp_region *regs);
extern int qcom_dp_mst_stream_prepare(qcom_dp *dp, unsigned int index,
				      const display_timing *mode);
extern int qcom_dp_mst_stream_enable(qcom_dp *dp, unsigned int index,
				     const display_timing *mode);
extern int qcom_dp_mst_stream_retire(qcom_dp *dp, unsigned int index);
extern int qcom_dp_mst_stream_stop(qcom_dp *dp, unsigned int index);
extern void qcom_dp_mst_streams_lost(qcom_dp *dp);
extern void qcom_dp_mst_link_lost(qcom_dp *dp);
extern bool qcom_dp_mst_port_plugged(qcom_dp *dp, uint8_t port);
extern int qcom_dp_read_modes(qcom_dp *dp, uint8_t port, display_connector *connector,
			      display_timing *modes, size_t capacity);
extern int qcom_dp_streams_register(qcom_dp *dp);
extern int qcom_dp_mst_connector_key(qcom_dp *dp, uint8_t port,
	char *key, size_t capacity);
extern int qcom_dp_streams_unregister(qcom_dp *dp);
extern void qcom_dp_streams_quiesce(qcom_dp *dp);
extern void qcom_dp_streams_refresh(qcom_dp *dp);
extern int qcom_dp_mst_values(uint32_t clock_khz, uint32_t link_khz,
			      unsigned int lanes, uint16_t pbn,
			      unsigned int start, unsigned int slots,
			      uint32_t *low, uint32_t *high, uint32_t *governor);
extern int qcom_dp_events_init(qcom_dp *dp);
extern int qcom_dp_events_start(qcom_dp *dp);
extern int qcom_dp_events_stop(qcom_dp *dp);
extern bool qcom_dp_events_connected(qcom_dp *dp);
extern void qcom_dp_events_irq(qcom_dp *dp, unsigned int events);
extern bool qcom_dp_events_physical_change(const qcom_dp *dp, unsigned int physical);

static inline uint32_t qcom_dp_region_read(const qcom_dp_region*region,unsigned reg){
	return mmio_read32(region->base+reg);
}

static inline void qcom_dp_region_write(const qcom_dp_region*region,unsigned reg,uint32_t value){
	mmio_write32(region->base+reg,value);
}

static inline uint32_t qcom_dp_ahb_read(qcom_dp*dp,unsigned reg){
	return qcom_dp_region_read(&dp->ahb,reg);
}

static inline void qcom_dp_ahb_write(qcom_dp*dp,unsigned reg,uint32_t value){
	qcom_dp_region_write(&dp->ahb,reg,value);
}

static inline uint32_t qcom_dp_aux_read(qcom_dp*dp,unsigned reg){
	return qcom_dp_region_read(&dp->aux_regs,reg);
}

static inline void qcom_dp_aux_write(qcom_dp*dp,unsigned reg,uint32_t value){
	qcom_dp_region_write(&dp->aux_regs,reg,value);
}

static inline uint32_t qcom_dp_link_read(qcom_dp*dp,unsigned reg){
	return qcom_dp_region_read(&dp->link_regs,reg);
}

static inline void qcom_dp_link_write(qcom_dp*dp,unsigned reg,uint32_t value){
	qcom_dp_region_write(&dp->link_regs,reg,value);
}

static inline void qcom_dp_ack_ahb(qcom_dp*dp,unsigned reg,uint32_t events,uint32_t active){
	uint32_t masks=qcom_dp_ahb_read(dp,reg)&(events<<DP_INTR_MASK_SHIFT);

	qcom_dp_ahb_write(dp,reg,(active<<DP_INTR_ACK_SHIFT)|masks);
}

#endif
