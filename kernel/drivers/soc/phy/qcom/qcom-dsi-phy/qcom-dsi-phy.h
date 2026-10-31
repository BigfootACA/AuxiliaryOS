/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_DSI_PHY_QCOM_DSI_PHY_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_DSI_PHY_QCOM_DSI_PHY_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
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
#include<kernel/core/spinlock.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<platform.h>
#include"../../../../interaction/display/qcom/qcom-display.h"

#define DSI_PHY_CLOCK_COUNT       2U
#define DSI_PHY_BYTE_PLL_CLK      0U
#define DSI_PHY_PIXEL_PLL_CLK     1U
#define DSI_PHY_DOWNSTREAM_CLOCK_COUNT 20U
#define DSI_PHY_DOWNSTREAM_BYTE_CLOCK  6U
#define DSI_PHY_DOWNSTREAM_PIXEL_CLOCK 9U
#define DSI_PHY_MAX_SUPPLIES      2U
#define DSI_PHY_REF_RATE          19200000ULL
#define DSI_PHY_PLL_TIMEOUT_US    5000U
#define DSI_PHY_REFGEN_TIMEOUT_US 1000U
#define DSI_PHY_LANE_COUNT        5U

#define DSI_PHY_QUIRK_10NM_OLD BIT(0)
#define DSI_PHY_QUIRK_V4_0     BIT(1)
#define DSI_PHY_QUIRK_V4_1     BIT(2)
#define DSI_PHY_QUIRK_V4_2     BIT(3)
#define DSI_PHY_QUIRK_V4_3     BIT(4)
#define DSI_PHY_QUIRK_V5_2     BIT(5)
#define DSI_PHY_QUIRK_V7_2     BIT(6)
#define DSI_PHY_QUIRK_28NM_LP  BIT(7)
#define DSI_PHY_QUIRK_28NM_8226 BIT(8)

typedef enum qcom_dsi_phy_generation{
	QCOM_DSI_PHY_28NM_8960,
	QCOM_DSI_PHY_28NM,
	QCOM_DSI_PHY_20NM,
	QCOM_DSI_PHY_14NM,
	QCOM_DSI_PHY_10NM,
	QCOM_DSI_PHY_7NM,
}qcom_dsi_phy_generation;

typedef struct qcom_dsi_phy_variant{
	const char*name;
	qcom_dsi_phy_generation generation;
	uint64_t min_pll_rate;
	uint64_t max_pll_rate;
	const char*supplies[DSI_PHY_MAX_SUPPLIES];
	int supply_loads[DSI_PHY_MAX_SUPPLIES];
	unsigned supply_count;
	unsigned lane_offset;
	unsigned id_shift;
	uint32_t quirks;
	bool has_lane_resource;
	bool has_regulator_resource;
	bool supports_cphy;
	bool pll_inside_phy;
	bool iface_clk_optional;
	bool downstream_pll_provider;
	unsigned (*clock_id_base)(fdt tree,unsigned id);
}qcom_dsi_phy_variant;

typedef struct qcom_dsi_dphy_timing{
	uint16_t clk_zero;
	uint16_t clk_trail;
	uint16_t clk_prepare;
	uint16_t hs_exit;
	uint16_t hs_zero;
	uint16_t hs_prepare;
	uint16_t hs_trail;
	uint16_t hs_rqst;
	uint8_t ta_go;
	uint8_t ta_sure;
	uint8_t ta_get;
	uint8_t hs_rqst_ckln;
	uint8_t hs_prep_dly;
	uint8_t hs_prep_dly_ckln;
	uint8_t hs_halfbyte_en;
	uint8_t hs_halfbyte_en_ckln;
	uint8_t timing_ctrl_9;
	uint8_t timing_ctrl_10;
	uint8_t timing_ctrl_11;
	qcom_dsi_phy_timing shared;
}qcom_dsi_dphy_timing;

typedef struct qcom_dsi_phy qcom_dsi_phy;

typedef struct qcom_dsi_phy_clock{
	clk_hw hw;
	qcom_dsi_phy*phy;
	unsigned id;
}qcom_dsi_phy_clock;

struct qcom_dsi_phy{
	device*dev;
	const qcom_dsi_phy_variant*variant;
	uint8_t*base;
	uint8_t*lane_base;
	uint8_t*pll_base;
	uint8_t*reg_base;
	size_t base_length;
	size_t lane_length;
	size_t pll_length;
	size_t reg_length;
	clk*iface_clk;
	clk*ref_clk;
	regulator*supplies[DSI_PHY_MAX_SUPPLIES];
	unsigned supply_count;
	unsigned int supplies_enabled;
	unsigned id;
	phy lane;
	phy*lanes[1];
	phy_provider phy_provider;
	qcom_dsi_phy_clock clocks[DSI_PHY_CLOCK_COUNT];
	clk_hw*clock_hws[DSI_PHY_CLOCK_COUNT];
	clk_hw*provider_hws[DSI_PHY_DOWNSTREAM_CLOCK_COUNT];
	clk_provider clock_provider;
	char clock_names[DSI_PHY_CLOCK_COUNT][64];
	spinlock lock;
	qcom_dsi_phy_config config;
	qcom_dsi_dphy_timing timing;
	/* The panel's C-PHY TIMING_CTRL bytes, written as given. */
	uint8_t cphy_timing[QCOM_DSI_DPHY_TIMING_COUNT];
	uint64_t bit_rate;
	uint64_t vco_rate;
	uint64_t byte_rate;
	uint64_t pixel_rate;
	uint8_t rescode_top[DSI_PHY_LANE_COUNT];
	uint8_t rescode_bot[DSI_PHY_LANE_COUNT];
	uint8_t vreg_ctrl;
	bool ldo_mode;
	bool cphy;
	bool cphy_timing_valid;
	bool configured;
	bool initialized;
	bool powered;
	bool hardware_on;
	bool changing;
	bool pll_on;
	bool phy_registered;
	bool clock_provider_registered;
	unsigned clock_hw_count;
};

static inline uint64_t div_round_up_u64(uint64_t value,uint64_t divisor){
	return divisor?(value+divisor-1U)/divisor:UINT64_MAX;
}

static inline uint32_t clamp_u32(uint64_t value,uint32_t maximum){
	return (uint32_t)MIN(value,(uint64_t)maximum);
}

static inline uint32_t phy_read(qcom_dsi_phy*d,unsigned offset){
	return mmio_read32(d->base+offset);
}

static inline void phy_write(qcom_dsi_phy*d,unsigned offset,uint32_t value){
	mmio_write32(d->base+offset,value);
}

static inline uint32_t pll_read(qcom_dsi_phy*d,unsigned offset){
	return mmio_read32(d->pll_base+offset);
}

static inline void pll_write(qcom_dsi_phy*d,unsigned offset,uint32_t value){
	mmio_write32(d->pll_base+offset,value);
}

static inline void lane_write(qcom_dsi_phy*d,unsigned offset,uint32_t value){
	mmio_write32(d->lane_base+offset,value);
}

static inline void reg_write(qcom_dsi_phy*d,unsigned offset,uint32_t value){
	mmio_write32(d->reg_base+offset,value);
}

extern int dsi_phy_wait(uint8_t*base,unsigned offset,uint32_t mask,bool asserted,unsigned timeout_us);
extern int dsi_phy_calc_dphy_timing(qcom_dsi_phy*d);
extern int dsi_phy_calc_cphy_timing(qcom_dsi_phy*d);
extern int dsi_phy_apply_dphy_timing(qcom_dsi_phy*d,const qcom_dsi_phy_timing*timing);
extern void dsi_phy_write_old_timing(qcom_dsi_phy*d);
extern void dsi_phy_write_modern_timing(qcom_dsi_phy*d,unsigned start);
extern int dsi_phy_program_pll(qcom_dsi_phy*d);
extern int dsi_phy_adopt_pll(qcom_dsi_phy *d);
extern int dsi_phy_check_adoption(qcom_dsi_phy *d, const qcom_dsi_phy_config *config);
extern int dsi_phy_validate_usecase(qcom_dsi_phy *d, const qcom_dsi_phy_config *config);
extern int dsi_phy_change_begin(qcom_dsi_phy *d, qcom_dsi_phy *peer);
extern void dsi_phy_change_end(qcom_dsi_phy *d, qcom_dsi_phy *peer);
extern int dsi_phy_program_usecase(qcom_dsi_phy *d);
extern qcom_dsi_phy *dsi_phy_pll_peer(qcom_dsi_phy *d);
extern int dsi_phy_pixel_dividers(qcom_dsi_phy *d, uint64_t wanted,
				 unsigned int *divider, unsigned int *mux, uint64_t *rate);
extern void dsi_phy_stop_pll(qcom_dsi_phy*d);
extern int dsi_phy_program_hardware(qcom_dsi_phy*d);
extern void dsi_phy_disable_hardware(qcom_dsi_phy*d);
extern const phy_ops qcom_dsi_phy_ops;
extern int dsi_phy_downstream_pll_node(qcom_dsi_phy*d,of_node*out);
extern int dsi_phy_register_clocks(qcom_dsi_phy*d);
extern int dsi_phy_unregister_clocks(qcom_dsi_phy*d);
extern int dsi_phy_parse_tuning(qcom_dsi_phy*d);
extern int dsi_phy_map_resources(qcom_dsi_phy*d);
extern void dsi_phy_put_resources(qcom_dsi_phy*d);
extern const of_match qcom_dsi_phy_of_match[];

#endif
