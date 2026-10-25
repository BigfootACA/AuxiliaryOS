/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_RPMH_CLOCK_RPMH_CLOCK_H
#define KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_RPMH_CLOCK_RPMH_CLOCK_H

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/log.h>
#include <kernel/core/spinlock.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/soc/clock.h>
#include <kernel/soc/qcom/rpmh.h>

#define RPMH_CLOCK_COUNT 29U

enum rpmh_clock_id{
	RPMH_CXO_CLK=0,RPMH_CXO_CLK_A=1,
	RPMH_LN_BB_CLK2=2,RPMH_LN_BB_CLK2_A=3,
	RPMH_LN_BB_CLK3=4,RPMH_LN_BB_CLK3_A=5,
	RPMH_RF_CLK1=6,RPMH_RF_CLK1_A=7,
	RPMH_RF_CLK2=8,RPMH_RF_CLK2_A=9,
	RPMH_RF_CLK3=10,RPMH_RF_CLK3_A=11,
	RPMH_IPA_CLK=12,RPMH_LN_BB_CLK1=13,RPMH_LN_BB_CLK1_A=14,
	RPMH_CE_CLK=15,RPMH_QPIC_CLK=16,
	RPMH_DIV_CLK1=17,RPMH_DIV_CLK1_A=18,
	RPMH_RF_CLK4=19,RPMH_RF_CLK4_A=20,
	RPMH_RF_CLK5=21,RPMH_RF_CLK5_A=22,
	RPMH_PKA_CLK=23,RPMH_HWKM_CLK=24,
	RPMH_QLINK_CLK=25,RPMH_QLINK_CLK_A=26,
	RPMH_CXO_PAD_CLK=27,RPMH_CXO_PAD_CLK_A=28,
};

enum rpmh_clock_type{
	RPMH_CLOCK_NONE,RPMH_CLOCK_ARC,RPMH_CLOCK_VRM,RPMH_CLOCK_BCM,
	RPMH_CLOCK_FIXED,
};

typedef struct rpmh_clock_source{
	const char*resource;
	uint8_t div;
	uint8_t on_value;
	uint8_t type;
	uint8_t parent;
}rpmh_clock_source;

typedef struct rpmh_clock_profile{
	const rpmh_clock_source*sources;
	bool clka_optional;
	bool xo_board_required;
	uint64_t xo_rate;
}rpmh_clock_profile;

typedef struct rpmh_clock_data rpmh_clock_data;
typedef struct rpmh_clock{
	clk_hw hw;
	rpmh_clock_data*owner;
	struct rpmh_clock*peer;
	const rpmh_clock_source*source;
	uint32_t address;
	uint32_t state;
	uint32_t aggregate;
	uint32_t last_sent;
	uint32_t unit;
	uint8_t valid_state_mask;
	uint8_t id;
	char name[32];
}rpmh_clock;

/* Another binding's numbering: the clock each of its numbers means, or UINT8_MAX for none. */
typedef struct rpmh_clock_binding{
	const char*compatible;
	const uint8_t*ids;
	unsigned count;
}rpmh_clock_binding;

struct rpmh_clock_data{
	device*dev;
	const rpmh_clock_binding*binding;
	clk*parent;
	clk_hw*parent_hw;
	clk_fixed_rate fixed_parent;
	rpmh_clock clocks[RPMH_CLOCK_COUNT];
	clk_hw*hws[RPMH_CLOCK_COUNT];
	clk_hw*registered_hws[RPMH_CLOCK_COUNT];
	unsigned registered_count;
	clk_provider provider;
	spinlock lock;
};

extern const char*const rpmh_clock_names[RPMH_CLOCK_COUNT];
extern int rpmh_clock_peer_id(unsigned id);
extern bool rpmh_clock_is_always_on(unsigned id);
extern uint8_t rpmh_clock_state_mask(unsigned id);
extern uint64_t rpmh_clock_fallback_rate(const rpmh_clock_profile*profile);
extern clk_hw*rpmh_clock_fallback_parent(rpmh_clock_data*data,const rpmh_clock_profile*profile);
extern int rpmh_clock_setup_fixed(rpmh_clock_data*data,const rpmh_clock_profile*profile);
extern int rpmh_clock_register(rpmh_clock_data*data);
extern clk_hw*rpmh_clock_binding_xlate(clk_provider*provider,const uint32_t*args,unsigned count);
extern int rpmh_clock_remove(device*dev);
extern const clk_ops rpmh_clock_ops;
extern const clk_ops rpmh_fixed_ops;
extern const clk_ops rpmh_bcm_ops;
extern const of_match rpmh_clock_of_match[];
extern const rpmh_clock_binding rpmh_clock_bindings[];
extern const unsigned rpmh_clock_binding_count;

#endif
