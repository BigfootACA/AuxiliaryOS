/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_QCOM_QCOM_DSI_QCOM_DSI_HOST_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_QCOM_QCOM_DSI_QCOM_DSI_HOST_H

#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/backlight.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/dma-handoff.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include"../qcom-display.h"
#include<platform.h>

#define DSI_TX_BUFFER_SIZE             4096U
#define DSI_MAX_RX_SIZE                UINT16_MAX
#define DSI_MAX_SUPPLIES               9U
#define DSI_MAX_PANEL_SUPPLIES         8U
#define DSI_RESET_TOGGLE_DELAY_MS      20U
#define DSI_TRANSFER_TIMEOUT_MS        200U
#define DSI_TRANSFER_IDLE_TIMEOUT_US   100000U
#define DSI_TRANSFER_POLL_DELAY_US     5U
#define DSI_6G_REG_SHIFT               4U
#define DSI_6G_VERSION_1_1             0x10010000U
#define DSI_6G_VERSION_1_2             0x10020000U
#define DSI_6G_VERSION_1_3             0x10030000U
#define DSI_6G_VERSION_1_3_1           0x10030001U
#define DSI_6G_VERSION_1_4_1           0x10040001U
#define DSI_6G_VERSION_1_4_2           0x10040002U
#define DSI_6G_VERSION_2_0             0x20000000U
#define DSI_6G_VERSION_2_1             0x20010000U
#define DSI_6G_VERSION_2_2_1           0x20020001U
#define DSI_6G_VERSION_2_5             0x20050000U
#define DSI_6G_VERSION_2_5_1           0x20050001U
#define DSI_6G_VERSION_2_6             0x20060000U
#define DSI_6G_VERSION_2_7             0x20070000U
#define DSI_6G_VERSION_2_8             0x20080000U

#define DSI_CTRL                       0x000U
#define DSI_STATUS0                    0x004U
#define DSI_FIFO_STATUS                0x008U
#define DSI_VID_CFG0                   0x00cU
#define DSI_VID_CFG1                   0x01cU
#define DSI_ACTIVE_H                   0x020U
#define DSI_ACTIVE_V                   0x024U
#define DSI_TOTAL                      0x028U
#define DSI_ACTIVE_HSYNC               0x02cU
#define DSI_ACTIVE_VSYNC_HPOS          0x030U
#define DSI_ACTIVE_VSYNC_VPOS          0x034U
#define DSI_CMD_DMA_CTRL               0x038U
#define DSI_CMD_CFG0                   0x03cU
#define DSI_CMD_CFG1                   0x040U
#define DSI_DMA_BASE                   0x044U
#define DSI_DMA_LEN                    0x048U
#define DSI_DMA_FIFO_CTRL              0x04cU
#define DSI_CMD_MDP_STREAM0_CTRL       0x054U
#define DSI_CMD_MDP_STREAM0_TOTAL      0x058U
#define DSI_CMD_MDP_STREAM1_CTRL       0x05cU
#define DSI_CMD_MDP_STREAM1_TOTAL      0x060U
#define DSI_ACK_ERR_STATUS             0x064U
#define DSI_RDBK_DATA(n)               (0x068U+(n)*4U)
#define DSI_TRIG_CTRL                  0x080U
#define DSI_TRIG_DMA                   0x08cU
#define DSI_LANE_STATUS                0x0a4U
#define DSI_LANE_CTRL                  0x0a8U
#define DSI_LANE_SWAP_CTRL             0x0acU
#define DSI_DLN0_PHY_ERR               0x0b0U
#define DSI_LP_TIMER_CTRL              0x0b4U
#define DSI_HS_TIMER_CTRL              0x0b8U
#define DSI_TIMEOUT_STATUS             0x0bcU
#define DSI_CLKOUT_TIMING_CTRL         0x0c0U
#define DSI_EOT_PACKET_CTRL            0x0c8U
#define DSI_ERR_INT_MASK0              0x108U
/*
 * ERR_INT_MASK0 bits are masks: 1 keeps that error source out of
 * DSI_IRQ_ERROR (downstream dsi_ctrl_hw_cmn_enable_error_interrupts()
 * clears a bit to enable its source). Lanes 0-3 HS FIFO underflow.
 */
#define DSI_ERR_MASK_HS_FIFO_UNDERFLOW (BIT(26)|BIT(27)|BIT(29)|BIT(30))
#define DSI_INTR_CTRL                  0x10cU
#define DSI_RESET                      0x114U
#define DSI_CLK_CTRL                   0x118U
#define DSI_CLK_STATUS                 0x11cU
#define DSI_PHY_RESET                  0x128U
#define DSI_TEST_PATTERN_GEN_CTRL      0x158U
#define DSI_T_CLK_PRE_EXTEND           0x17cU
#define DSI_CMD_MODE_MDP_CTRL2         0x1b4U
#define DSI_RDBK_DATA_CTRL             0x1d0U
#define DSI_TPG_DMA_FIFO_RESET         0x1e8U
#define DSI_VERSION                    0x1f0U
#define DSI_VIDEO_COMPRESSION_CTRL     0x29cU
#define DSI_COMMAND_COMPRESSION_CTRL   0x2a4U
#define DSI_COMMAND_COMPRESSION_CTRL2  0x2a8U
#define DSI_CPHY_MODE_CTRL             0x2d4U

#define DSI_CTRL_ENABLE                BIT(0)
#define DSI_CTRL_VIDEO_MODE            BIT(1)
#define DSI_CTRL_COMMAND_MODE          BIT(2)
#define DSI_CTRL_LANE0                 BIT(4)
#define DSI_CTRL_CLOCK_LANE            BIT(8)
#define DSI_CTRL_ECC_CHECK             BIT(20)
#define DSI_CTRL_CRC_CHECK             BIT(24)
#define DSI_STATUS_CMD_ENGINE_BUSY     BIT(0)
#define DSI_STATUS_CMD_DMA_BUSY        BIT(1)
#define DSI_STATUS_CMD_BUSY            (DSI_STATUS_CMD_ENGINE_BUSY|DSI_STATUS_CMD_DMA_BUSY)
#define DSI_FIFO_DLN0_LP_EMPTY         BIT(12)
#define DSI_FIFO_DLN_HS_EMPTY(lane)    BIT(16U+(lane)*4U)
#define DSI_LANE_STOP_STATE(lane)      BIT(lane)

#define DSI_VID_HSA_POWER_STOP         BIT(16)
#define DSI_VID_HBP_POWER_STOP         BIT(20)
#define DSI_VID_HFP_POWER_STOP         BIT(24)
#define DSI_VID_DATABUS_WIDEN          BIT(25)
#define DSI_VID_PULSE_MODE_HSA_HE      BIT(28)

#define DSI_CMD_MDP_BURST_MODE         BIT(16)
#define DSI_CMD_MDP_DATABUS_WIDEN      BIT(20)

#define DSI_IRQ_CMD_DMA_DONE           BIT(0)
#define DSI_IRQ_MASK_CMD_DMA_DONE      BIT(1)
#define DSI_IRQ_VIDEO_DONE             BIT(16)
#define DSI_IRQ_MASK_VIDEO_DONE        BIT(17)
#define DSI_IRQ_ERROR                  BIT(24)
#define DSI_IRQ_MASK_ERROR             BIT(25)
/*
 * Latched status bits, written back to acknowledge them; the bit above each
 * enables it. As downstream dsi_ctrl_hw_cmn_get_interrupt_status(): command
 * DMA, MDP and stream 0-2 frame done, video done, BTA, error, dynamic refresh
 * and deskew done.
 */
#define DSI_IRQ_STATUS_ALL             (BIT(0)|BIT(8)|BIT(10)|BIT(12)|BIT(14)|BIT(16)|BIT(20)|\
					BIT(24)|BIT(28)|BIT(30))

#define DSI_CMD_DMA_BROADCAST          BIT(31)
#define DSI_CMD_DMA_BROADCAST_MASTER   BIT(30)
#define DSI_CMD_DMA_FROM_FRAMEBUFFER   BIT(28)
#define DSI_CMD_DMA_LOW_POWER          BIT(26)
#define DSI_DMA_FIFO_READ_WATERMARK_15_16 0x30U
#define DSI_DMA_FIFO_NO_WATERMARKS     (BIT(20) | BIT(16))
#define DSI_VBIF_CTRL                  0x1c8U
#define DSI_VBIF_CTRL_PRIORITY         7U
#define DSI_6G_VERSION_2_8             0x20080000U
#define DSI_TRIG_DMA_SW                4U
#define DSI_TRIG_MDP_NONE              0U
#define DSI_TRIG_BLOCK_DMA_IN_FRAME    BIT(12)
#define DSI_TRIG_TE                    BIT(31)
#define DSI_CLK_ENABLE_ALL             (BIT(0)|BIT(1)|BIT(2)|BIT(3)|BIT(4)|BIT(5)|BIT(9))
#define DSI_CLK_DYNAMIC_FORCE_ON       (DSI_CLK_ENABLE_ALL|BIT(8)|BIT(11)|BIT(21))
#define DSI_HS_TIMER_DEFAULT           0x3fd08U
#define DSI_HS_TIMER_COMMAND           0x49c3cU
#define DSI_LANE_FORCE_HS              BIT(28)
#define DSI_LANE_HS_REQ_SEL_PHY        BIT(24)
#define DSI_RDBK_CLEAR                 BIT(0)
#define DSI_ACK_ERROR_MASK             0x0193bfffU
#define DSI_TIMEOUT_ERROR_MASK         0x11111111U
#define DSI_DLN0_PHY_ERROR_MASK        0x00011111U
#define DSI_FIFO_ERROR_MASK            0xcccc4489U
#define DSI_FIFO_FATAL_ERROR_MASK      0x44444489U
/* VIDEO_MDP over/underflow and the HS lane FIFOs fed by the video stream. */
#define DSI_FIFO_VIDEO_PATH_MASK       0xcccc0009U
#define DSI_CLK_ERROR_MASK             BIT(16)
#define DSI_STATUS_ERROR_MASK          BIT(31)

#define DSI_COMPRESSION_ENABLE         BIT(0)
#define DSI_COMPRESSION_EOL(v)         (((v)&3U)<<4)
#define DSI_COMPRESSION_PKTS(v)        (((v)&3U)<<6)
#define DSI_COMPRESSION_DATATYPE(v)    (((v)&0x3fU)<<8)
#define DSI_COMPRESSION_WORD_COUNT(v)  (((v)&0xffffU)<<16)

#define DSI_PACKET_LAST                BIT(7)
#define DSI_PACKET_PAYLOAD             BIT(6)
#define DSI_PACKET_READ                BIT(5)

#define MIPI_DSI_GENERIC_READ_0        0x04U
#define MIPI_DSI_GENERIC_READ_1        0x14U
#define MIPI_DSI_GENERIC_READ_2        0x24U
#define MIPI_DSI_DCS_READ              0x06U
#define MIPI_DSI_SET_MAX_RETURN        0x37U
#define MIPI_DSI_NULL_PACKET           0x09U
#define MIPI_DSI_BLANKING_PACKET       0x19U
#define MIPI_DSI_GENERIC_LONG_WRITE    0x29U
#define MIPI_DSI_DCS_LONG_WRITE        0x39U
#define MIPI_DSI_RX_ACK_ERROR          0x02U
#define MIPI_DSI_RX_SHORT_1            0x11U
#define MIPI_DSI_RX_SHORT_2            0x12U
#define MIPI_DSI_RX_LONG_GENERIC       0x1aU
#define MIPI_DSI_RX_LONG_DCS           0x1cU
#define MIPI_DSI_RX_DCS_SHORT_1        0x21U
#define MIPI_DSI_RX_DCS_SHORT_2        0x22U
#define MIPI_DSI_COMPRESSED_PIXEL_STREAM 0x0bU

typedef struct qcom_dsi_variant{
	const char*name;
	bool force_6g;
	bool downstream;
}qcom_dsi_variant;

typedef struct qcom_dsi_supply_config{
	uint32_t min_uv;
	uint32_t max_uv;
	uint32_t post_on_ms;
	int enable_load;
	int disable_load;
	bool have_voltage;
	bool present;
}qcom_dsi_supply_config;

typedef struct qcom_dsi_error_snapshot{
	uint32_t intr;
	uint32_t ack;
	uint32_t timeout;
	uint32_t phy;
	uint32_t fifo;
	uint32_t clock;
	uint32_t status;
}qcom_dsi_error_snapshot;

typedef struct qcom_dsi{
	/* display_output must remain first; display core recovers it from dev->data. */
	display_output output;
	device*dev;
	const qcom_dsi_variant*variant;
	qcom_mdss*mdss;
	qcom_dpu*dpu;
	display_pipeline*pipeline;
	display_plane*plane;
	display_crtc*crtc;
	display_encoder encoder;
	display_bridge bridge;
	display_connector connector;
	display_mipi_dsi_host host;
	display_panel*panel;
	backlight_device backlight;
	backlight_device*wled;
	uint32_t bl_min;
	uint32_t bl_max;
	bool bl_dcs;
	bool bl_big_endian;
	bool bl_wait_frame;
	bool bl_pending;
	uint32_t bl_delay_ms;
	work_struct bl_work;
	bool bl_work_initialized;
	struct qcom_dsi*bond_peer;
	phy*dsi_phy;
	clk*clocks[QCOM_DISPLAY_MAX_CLOCKS];
	char*clock_names[QCOM_DISPLAY_MAX_CLOCKS];
	clk *parent_sources[2];
	clk *saved_parents[2];
	unsigned int panel_loads_active;
	regulator*supplies[DSI_MAX_SUPPLIES];
	regulator*panel_supplies[DSI_MAX_PANEL_SUPPLIES];
	const char*supply_names[DSI_MAX_SUPPLIES];
	const char*panel_supply_names[DSI_MAX_PANEL_SUPPLIES];
	/* Rail names a display node gives beyond the known ones. */
	char panel_supply_ids[DSI_MAX_PANEL_SUPPLIES][24];
	qcom_dsi_supply_config panel_supply_configs[DSI_MAX_PANEL_SUPPLIES];
	int supply_loads[DSI_MAX_SUPPLIES];
	gpio_desc*panel_reset_gpio;
	gpio_desc*panel_dvdd_gpio;
	gpio_desc*panel_mode_gpio;
	uint8_t*raw_base;
	uint8_t*base;
	size_t raw_length;
	size_t length;
	void*tx_buffer;
	dma_addr_t tx_dma;
	spinlock irq_lock;
	completion transfer_done;
	display_timing timing;
	display_timing downstream_mode;
	display_dsc_config downstream_dsc;
	of_node downstream_display;
	of_node downstream_panel;
	of_node downstream_timing;
	qcom_dsi_phy_timing phy_timing;
	qcom_dsi_error_snapshot transfer_error;
	uint64_t bit_rate;
	uint64_t byte_rate;
	uint64_t pixel_rate;
	uint64_t src_rate;
	uint64_t esc_rate;
	uint32_t downstream_transfer_time_us;
	uint32_t downstream_refresh_rate;
	/* Lane bit rate the timing's PHY timings were generated for, 0 if absent. */
	uint32_t downstream_clockrate;
	unsigned clock_count;
	unsigned clocks_enabled;
	unsigned supply_count;
	unsigned supplies_enabled;
	unsigned panel_supply_count;
	unsigned panel_supplies_enabled;
	/* lp11-init panels: rails wait until the link idles in LP-11. */
	bool panel_supplies_deferred;
	unsigned irq;
	unsigned lanes;
	unsigned max_data_lanes;
	unsigned lane_swap;
	unsigned channel;
	unsigned downstream_controller_index;
	unsigned downstream_intf_id;
	/* qcom,mdss-dsi-clk-strength and -deemph-eq-strength; 0 when absent. */
	uint32_t downstream_clk_strength;
	uint32_t downstream_deemph_strength;
	unsigned downstream_mixers;
	unsigned downstream_dsc_count;
	unsigned downstream_interfaces;
	unsigned downstream_topology_index;
	unsigned downstream_slices_per_packet;
	unsigned downstream_on_command_count;
	unsigned downstream_off_command_count;
	unsigned transfer_sequence;
	uint32_t format;
	uint32_t mode_flags;
	uint32_t dma_trigger;
	uint32_t hw_version;
	uint8_t downstream_wr_mem_start;
	uint8_t downstream_wr_mem_continue;
	const display_dsc_config*dsc;
	int transfer_result;
	bool is_6g;
	bool cphy;
	bool bonded;
	bool bond_master;
	bool sync_dual;
	bool retiring;
	bool dma_dirty;
	bool panel_cleanup_pending;
	bool attached;
	bool transfer_active;
	bool powered;
	bool streaming;
	/* The link was taken over from the firmware still streaming, not powered up here. */
	bool adopted;
	bool firmware_state_logged;
	bool ready_state_logged;
	bool phy_initialized;
	bool phy_powered;
	bool irq_registered;
	bool irq_enabled;
	bool host_registered;
	bool encoder_registered;
	bool bridge_registered;
	bool connector_registered;
	bool dpu_bound;
	bool output_initialized;
	bool output_pending;
	bool output_worker;
	bool dma_handoff_registered;
	/* Owner of the command buffer: the command DMA issues MDSS stream IDs. */
	device*dma_dev;
	device_dma_handoff handoff;
	bool downstream;
	bool downstream_active;
	bool downstream_secondary;
	bool downstream_panel_valid;
	bool downstream_dsc_valid;
	/* Panel mount from qcom,mdss-dsi-panel-orientation: the display engine mirrors the scanout. */
	bool downstream_flip_h;
	bool downstream_flip_v;
	bool downstream_topology_selected;
	bool downstream_insert_dcs_command;
	bool downstream_te_external;
	bool downstream_panel_prepared;
	bool downstream_panel_enabled;
	bool transfer_poll_reported;
	bool video_fifo_reported;
	uint32_t video_fifo_status;
	/* Non-zero only for a bounded refresh transaction transfer. */
	uint64_t command_deadline_ns;
}qcom_dsi;

extern const display_mipi_dsi_host_ops qcom_dsi_host_ops;
extern const display_encoder_ops qcom_dsi_encoder_ops;
extern const display_bridge_ops qcom_dsi_bridge_ops;
extern const display_connector_ops qcom_dsi_connector_ops;
extern int dsi_downstream_backlight_init(qcom_dsi*d);
extern int dsi_downstream_backlight_release(qcom_dsi*d);
extern int dsi_downstream_backlight_enable(qcom_dsi*d);
extern int dsi_downstream_backlight_flush(display_bridge*bridge);
extern int dsi_read_optional_u32(of_node*node,const char*name,uint32_t*value);

extern int dsi_supply_load(qcom_dsi*d,const char*name);
extern uint32_t dsi_raw_read(qcom_dsi*d,unsigned reg);
extern uint32_t dsi_read(const qcom_dsi*d,unsigned reg);
extern void dsi_write(qcom_dsi*d,unsigned reg,uint32_t value);
extern bool dsi_property_present(of_node*node,const char*name);

extern display_panel*dsi_find_panel(qcom_dsi*d);
extern int dsi_bond_peer_node(qcom_dsi*d,of_node*controller);
extern int dsi_resolve_bond(qcom_dsi*d,qcom_dsi**peer);
extern qcom_dsi*dsi_bond_peer_get(qcom_dsi*d);
extern void dsi_bond_disconnect(qcom_dsi*d);
extern int dsi_bond_remove_check(qcom_dsi*d);

extern bool dsi_type_is_long(uint8_t type,size_t tx_len);
extern int dsi_build_command_packet(uint8_t*packet,size_t capacity,uint8_t channel,uint8_t type,const void*tx,size_t tx_len,bool read,size_t*size);
extern unsigned dsi_format_bpp(uint32_t format);
extern unsigned dsi_video_format(uint32_t format);
extern unsigned dsi_command_format(uint32_t format);
extern bool dsi_wide_bus_enabled(const qcom_dsi *d);
extern uint32_t dsi_timing_hdisplay(const qcom_dsi *d, const display_timing *mode);
/*
 * A downstream panel that gives no transfer time but a declared link rate.
 * Android programs such a command link from the panel itself (its bpp on
 * the wire, the PHY driving the clock lane HS request); a panel with a
 * transfer time keeps the vendor's 24bpp, byte-packed setup.
 */
extern bool dsi_panel_rate_link(const qcom_dsi *d);
extern uint32_t dsi_video_link_format(const qcom_dsi *d);
extern int dsi_calculate_rates(qcom_dsi*d,const display_timing*mode);

extern void dsi_output_kick(qcom_dsi*d);
extern int dsi_acquire_resources(qcom_dsi*d);
extern int dsi_alloc_command_buffer(qcom_dsi *d);
extern int dsi_release_resources(qcom_dsi *d);
extern int dsi_downstream_resolve(qcom_dsi*d);
extern int dsi_downstream_bias_ready(qcom_dsi*d);
extern bool dsi_downstream_panel_owner(qcom_dsi*d);
extern int dsi_splash_clock_specs(of_node*panel,const char*cmdline,of_phandle_args**specs,unsigned*count);
extern int dsi_splash_clock_init(of_node*panel,const char*cmdline,fdt*framebuffer);
extern phy*dsi_downstream_get_phy(qcom_dsi*d);
extern int dsi_downstream_peer_node(qcom_dsi*d,of_node*out);
extern void dsi_downstream_physical_size(qcom_dsi*d,uint32_t*width_mm,uint32_t*height_mm);
extern int dsi_downstream_panel_adopt(qcom_dsi*d);
extern int dsi_downstream_get_modes(qcom_dsi*d,display_timing*modes,size_t capacity);
extern int dsi_downstream_panel_quiesce(qcom_dsi*d);
extern int dsi_downstream_panel_prepare(qcom_dsi*d);
extern int dsi_enable_deferred_panel_supplies(qcom_dsi*d);
extern int dsi_downstream_panel_enable(qcom_dsi*d);
extern int dsi_downstream_panel_disable(qcom_dsi*d);
extern int dsi_downstream_panel_unprepare(qcom_dsi*d);
extern int dsi_downstream_parse_commands(qcom_dsi*d);
extern const char*dsi_downstream_panel_supplies_property(qcom_dsi*d);
extern int dsi_downstream_panel_supply_config(qcom_dsi*d,const char*name,qcom_dsi_supply_config*config);
extern int dsi_power_on(qcom_dsi*d,const display_timing*mode);
extern int dsi_power_on_pair(qcom_dsi *d, qcom_dsi *peer, const display_timing *mode);
extern int dsi_power_off(qcom_dsi *d);
extern int dsi_power_off_pair(qcom_dsi *d, qcom_dsi *peer);
/* Panel callbacks and output deinit run outside the link mutex. */
extern int dsi_power_off_pair_locked(qcom_dsi *d, qcom_dsi *peer);
extern int dsi_quiesce_commands(qcom_dsi *d);
extern int dsi_link_lock(void);
extern void dsi_link_unlock(void);
extern int dsi_set_link_parents(qcom_dsi *d, bool adopt);
extern int dsi_restore_link_parents(qcom_dsi *d);
extern int dsi_set_clock_rates(qcom_dsi *d);
extern bool dsi_panel_owns_link(const qcom_dsi *d);
extern bool dsi_firmware_streaming(const qcom_dsi *d);
extern bool dsi_firmware_mode_valid(const qcom_dsi *d, const display_timing *mode);
extern void dsi_log_ready_state(qcom_dsi *d);
extern int dsi_preflight_adoption(qcom_dsi *d, qcom_dsi *peer, const display_timing *mode);
extern bool dsi_preserve_video(const qcom_dsi *d);
extern int dsi_bridge_stop(qcom_dsi *d);
extern int dsi_bridge_cleanup(qcom_dsi *d);
extern int qcom_dsi_refresh_init(qcom_dsi *d);
extern void dsi_soft_reset(qcom_dsi*d);
extern void dsi_reprogram_controller(qcom_dsi*d);
extern bool dsi_irq_handler(unsigned irq,void*arg);
extern void dsi_handoff_quiesce_irqs(qcom_dsi*d);

#endif
