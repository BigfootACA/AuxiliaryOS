/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_QCOM_QCOM_DISPLAY_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_QCOM_QCOM_DISPLAY_H

#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/interaction/display/display.h>

#define QCOM_DISPLAY_MAX_CLOCKS 16U
#define QCOM_DISPLAY_MAX_PATHS  4U
#define QCOM_DPU_MAX_PIPES      8U
#define QCOM_DSI_DPHY_TIMING_COUNT 12U

typedef struct qcom_mdss qcom_mdss;
typedef struct qcom_dpu qcom_dpu;
struct qcom_mdss_bus;
struct clk;
struct device_dma_handoff;

extern unsigned int qcom_display_irq_trace_begin(unsigned int *count);
extern uint32_t qcom_dsi_firmware_scanout(device*dev);
extern uint32_t qcom_dsi_firmware_scanout_selected(device*dev,const char*cmdline);
extern int dsi_downstream_boot_panel_for(fdt tree,int display,const char*selection);

typedef struct qcom_dsi_phy_timing{
	uint8_t clk_pre;
	uint8_t clk_post;
	uint8_t dphy_timing[QCOM_DSI_DPHY_TIMING_COUNT];
	bool clk_pre_inc_by_2;
	bool byte_intf_clk_div_2;
	bool clk_pre_valid;
	bool clk_post_valid;
	bool dphy_timing_valid;
}qcom_dsi_phy_timing;

enum qcom_dsi_phy_usecase {
	QCOM_DSI_PHY_STANDALONE,
	QCOM_DSI_PHY_MASTER,
	QCOM_DSI_PHY_SLAVE,
};

/* Private configure payload shared by the Qualcomm DSI host and PHY. */
typedef struct qcom_dsi_phy_config{
	bool video_mode;
	uint64_t bit_rate;
	uint64_t pixel_rate;
	uint64_t esc_rate;
	unsigned lanes;
	bool cphy;
	bool continuous_clock;
	qcom_dsi_phy_timing*timing;
	enum qcom_dsi_phy_usecase usecase;
	struct phy *pll_peer;
	/* Power on by taking over the lanes and PLL the firmware left running. */
	bool adopt;
	/* Panel HS strength tuning; 0 keeps the PHY defaults. */
	uint32_t clk_strength;
	bool deemph;
}qcom_dsi_phy_config;

typedef enum qcom_dpu_intf_type{
	QCOM_DPU_INTF_NONE,
	QCOM_DPU_INTF_DSI,
	QCOM_DPU_INTF_DP,
}qcom_dpu_intf_type;

extern qcom_mdss*qcom_mdss_from_child(device*dev);
extern device *qcom_mdss_device(qcom_mdss *mdss);
extern display_pipeline*qcom_mdss_pipeline(qcom_mdss*mdss);
extern int qcom_mdss_set_bus_vote(qcom_mdss*mdss,bool active);
extern struct qcom_mdss_bus *qcom_mdss_get_bus(qcom_mdss *mdss);
extern bool qcom_mdss_uses_dynamic_perf(qcom_mdss *mdss);
extern int qcom_mdss_handoff_core_clock(qcom_mdss *mdss, struct clk *claim, bool *attempted);
extern uint32_t qcom_mdss_firmware_scanout(qcom_mdss *mdss);
extern bool qcom_mdss_firmware_owned(qcom_mdss *mdss);
extern int qcom_mdss_reset_firmware(qcom_mdss *mdss);
extern int qcom_mdss_retire_firmware(qcom_mdss *mdss, struct clk *const *owned, unsigned int count);
extern int qcom_mdss_queue_firmware_retire(qcom_mdss *mdss, struct clk *const *owned, unsigned int count);
extern int qcom_mdss_firmware_retire_selftest(void);
extern int qcom_mdss_firmware_retire_teardown_selftest(void);
struct regulator;
struct power_domain_handle;
extern int qcom_mdss_failed_probe_selftest(struct regulator *supply, struct power_domain_handle *gdsc,
	bool kept_scanout, int (*check)(void *arg, bool held), void *arg);
#ifdef CONFIG_FULL_SELFTEST
extern int qcom_mdss_fetch_takeover_selftest(void);
extern int qcom_mdss_firmware_fallback_enable_selftest(void);
extern int qcom_mdss_firmware_fallback_flush_selftest(void);
extern int qcom_mdss_firmware_fallback_unbind_selftest(void);
extern int qcom_mdss_firmware_fallback_mdss_unbind_selftest(void);
extern int qcom_mdss_firmware_clock_handoff_selftest(void);
extern qcom_mdss *qcom_mdss_firmware_test_alloc(uint32_t firmware_scanout);
#endif
extern int qcom_mdss_register_dpu(qcom_mdss*mdss,qcom_dpu*dpu);
extern void qcom_mdss_unregister_dpu(qcom_mdss*mdss,qcom_dpu*dpu);

extern qcom_dpu*qcom_dpu_from_mdss(qcom_mdss*mdss);
extern device *qcom_dpu_dma_device(qcom_dpu *dpu);
extern struct device_dma_handoff *qcom_dpu_dma_handoff(qcom_dpu *dpu);
extern bool qcom_dpu_firmware_pending(display_crtc *crtc);
extern int qcom_dpu_prepare_firmware(display_crtc *crtc, const display_timing *mode, bool adopt);
extern int qcom_dpu_preserve_firmware_video(display_crtc *crtc);
extern int qcom_dpu_reset_firmware(qcom_dpu *dpu);
extern uint32_t qcom_dpu_firmware_scanout(device *mdss_dev);
extern int qcom_dpu_create_embedded(
	qcom_mdss*mdss,device*dev,uintptr_t base,size_t length,unsigned irq,uint32_t hw_version,qcom_dpu**result
);
extern uint32_t qcom_dpu_embedded_firmware_scanout(device *dev, uintptr_t base, size_t length, uint32_t hw_version);
/*
 * Takes every source pipe of a scanout this kernel keeps off its mixers and
 * confirms the fetch stopped, so the IOMMU tables it reads through may be
 * replaced; the interfaces and panel links keep running. ETIMEDOUT or
 * ENOTSUP: not confirmed, the caller must reset the display instead.
 */
extern int qcom_dpu_stop_firmware_fetch(device *mdss_dev, uint32_t running);
/*
 * Whether a display DMA context may attach (0), must wait for its MDSS to
 * decide on a firmware scanout reading through the tables the attach
 * replaces (EPROBE_DEFER), or must never attach (ENODEV).
 */
extern int qcom_mdss_display_context_state(device *context);
extern int qcom_dpu_embedded_stop_firmware_fetch(device *dev, uintptr_t base, size_t length,
						 uint32_t hw_version, uint32_t running);
extern int qcom_dpu_destroy_embedded(qcom_dpu*dpu);
extern int qcom_dpu_queue_firmware_fallback_retire(qcom_dpu *dpu);
extern int qcom_dsi_retire_firmware_fallback(qcom_dpu *dpu);
#ifdef CONFIG_FULL_SELFTEST
extern int qcom_dsi_firmware_fallback_failure_selftest(void);
#endif
extern int qcom_dpu_bind_output(
	qcom_dpu*dpu,device*dev,qcom_dpu_intf_type type,unsigned intf_id,display_encoder*encoder,display_plane**plane,display_crtc**crtc
);
extern int qcom_dpu_bind_output_topology(
	qcom_dpu*dpu,device*dev,qcom_dpu_intf_type type,unsigned intf_id,unsigned mixers,display_encoder*encoder,display_plane**plane,
	display_crtc**crtc
);
extern int qcom_dpu_bind_output_graph(
	qcom_dpu*dpu,device*dev,unsigned input_port,qcom_dpu_intf_type type,display_encoder*encoder,display_plane**plane,display_crtc**crtc
);
extern int qcom_dpu_bind_output_graph_stream(qcom_dpu *dpu, device *dev, of_node *controller,
					     unsigned int input_port, qcom_dpu_intf_type type,
					     unsigned int stream, display_encoder *encoder,
					     display_plane **plane, display_crtc **crtc);
extern int qcom_dpu_bind_bonded_output(
	qcom_dpu*dpu,device*dev,qcom_dpu_intf_type type,unsigned primary_intf,unsigned secondary_intf,display_encoder*encoder,
	display_plane**plane,display_crtc**crtc
);
extern int qcom_dpu_bind_bonded_output_graph(
	qcom_dpu*dpu,device*dev,of_node*secondary,unsigned input_port,qcom_dpu_intf_type type,display_encoder*encoder,display_plane**plane,display_crtc**crtc
);
extern int qcom_dpu_configure_output_dsc(
	qcom_dpu*dpu,device*dev,display_encoder*encoder,const display_dsc_config*config,bool video
);
extern int qcom_dpu_configure_output_mode(qcom_dpu*dpu,device*dev,display_encoder*encoder,bool video);
extern int qcom_dpu_configure_output_flip(qcom_dpu*dpu,device*dev,display_encoder*encoder,bool horizontal,bool vertical);
extern int qcom_dpu_configure_output_bus(qcom_dpu *dpu, device *dev,
					display_encoder *encoder, unsigned int pixels_per_clock);
extern int qcom_dpu_unbind_output(qcom_dpu*dpu,device*dev,display_encoder*encoder);

#endif
