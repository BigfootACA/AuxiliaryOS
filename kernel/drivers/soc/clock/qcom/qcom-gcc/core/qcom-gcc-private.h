/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_GCC_CORE_QCOM_GCC_PRIVATE_H
#define KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_GCC_CORE_QCOM_GCC_PRIVATE_H

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/kernel.h>
#include <kernel/core/log.h>
#include <kernel/mm/mmio.h>
#include <kernel/core/spinlock.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/soc/clock.h>
#include <kernel/power/regulator.h>
#include <kernel/soc/reset.h>
#include <kernel/power/power_domain.h>
#include <kernel/core/device-handoff.h>
#include <platform.h>
#include "../qcom-gcc-types.h"

typedef struct qcom_gcc_bank {
	uint8_t *base;
	size_t size;
	int(*read)(void*context,uint32_t reg,uint32_t*value);
	void*context;
} qcom_gcc_bank;

typedef struct qcom_gcc_data qcom_gcc_data;

typedef struct qcom_gcc_loaded_profile{
	qcom_gcc_profile profile;
	qcom_gcc_supply*supplies;
	unsigned num_supplies;
	void*tree;
}qcom_gcc_loaded_profile;

typedef struct qcom_gcc_clock {
	clk_hw hw;
	qcom_gcc_data *owner;
	const qcom_gcc_clock_desc *desc;
	clk **parent_handles;
	clk_hw **parent_hws;
	uint32_t cached_rate;
	uint32_t parked_cfg;
	/* The boot firmware's DFS table, read once as Linux does; zero is not read yet. */
	uint64_t dfs_rates[QCOM_RCG_DFS_LEVELS];
	/* Parents that failed to resolve, and the provider generation they failed at. */
	uint32_t parent_missed;
	uint32_t parent_deferred;
	unsigned int parent_missed_generation;
	bool parked_valid;
	bool parked;
	bool dfs_enabled;
	bool pll_configured;
	/* Left running by the bootloader; cleared when a consumer takes it over. */
	bool handoff_hold;
	/* Our vote on a voted PLL taken to park a root; held until unbind. */
	clk park_vote;
	/* A consumer has programmed a rate since registration. */
	bool rate_requested;
	/* A NO_INIT_PARK root has an AuxOS-owned rate or parent transition. */
	bool software_cfg_ready;
	/* Enabled once while still parked on the safe source with no rate. */
	bool parked_enable_noted;
} qcom_gcc_clock;

typedef struct qcom_gcc_domain {
	power_domain domain;
	qcom_gcc_data *owner;
	const qcom_gcc_gdsc_desc *desc;
	regulator *supply;
	bool supply_enabled;
	bool configured;
	bool handoff_hold;
	/* AuxOS asked to power this domain on or off; checked at handoff. */
	bool touched;
} qcom_gcc_domain;

typedef enum qcom_gcc_handoff_fault_kind{
	QCOM_GCC_HANDOFF_NONE,
	QCOM_GCC_HANDOFF_GDSC_UNREADABLE,
	QCOM_GCC_HANDOFF_GDSC_PWR_ON_CHANGED,
	QCOM_GCC_HANDOFF_GDSC_MIDWAY,
	QCOM_GCC_HANDOFF_RCG_UNREADABLE,
	QCOM_GCC_HANDOFF_RCG_UPDATE_PENDING,
	QCOM_GCC_HANDOFF_RCG_HW_CONTROL,
}qcom_gcc_handoff_fault_kind;

/* What a handoff check saw, kept as plain values so a stop can report it without formatting a string. */
typedef struct qcom_gcc_handoff_fault{
	qcom_gcc_handoff_fault_kind kind;
	/* The descriptor's name, which outlives the controller. */
	const char*name;
	int error;
	uint32_t first;
	uint32_t second;
	/* A domain's own GDSCR next to its hw_ctrl status, read only by a check that logs. */
	bool own_read;
	int own_error;
	uint32_t own;
}qcom_gcc_handoff_fault;

typedef struct qcom_gcc_regulator{
	regulator*reg;
	bool enabled;
}qcom_gcc_regulator;

struct qcom_gcc_data {
	device *dev;
	const qcom_gcc_profile *profile;
	qcom_gcc_loaded_profile*owned_profile;
	const qcom_gcc_profile_group *match_data;
	const qcom_gcc_binding *binding;
	qcom_gcc_bank *banks;
	unsigned num_banks;
	spinlock lock;
	qcom_gcc_clock *clocks;
	clk_hw **hws;
	clk_hw **registered_hws;
	unsigned registered_count;
	clk_provider clock_provider;
	reset_controller reset;
	qcom_gcc_domain *domains;
	power_domain **domain_slots;
	/* The domains in the binding's own numbering, when it has one. */
	power_domain **binding_domain_slots;
	power_domain_provider domain_provider;
	power_domain_handle *parent_domain;
	qcom_gcc_regulator*supplies;
	unsigned num_supplies;
	qcom_gcc_regulator*registration_supplies;
	unsigned num_registration_supplies;
	bool probe_cleanup_pending;
	/* Checks the domains AuxOS touched after every other handoff participant. */
	device_handoff_participant handoff;
	/* The first fault of the latest handoff check, for a stop that must not allocate to say why it failed. */
	qcom_gcc_handoff_fault handoff_fault;
};

typedef struct qcom_pll_layout {
	uint8_t l;
	uint8_t alpha;
	uint8_t user;
	uint8_t user_hi;
	uint8_t user_hi1;
	uint8_t config;
	uint8_t config_hi;
	uint8_t config_hi1;
	uint8_t config_hi2;
	uint8_t test;
	uint8_t test_hi;
	uint8_t test_hi1;
	uint8_t test_hi2;
	uint8_t test_hi3;
	uint8_t status;
	uint8_t opmode;
} qcom_pll_layout;

extern const qcom_gcc_profile*qcom_gcc_find_profile(const qcom_gcc_profile_group*group,const char*compatible);
extern int qcom_gcc_profile_load(const void*tree,size_t size,const char*compatible,qcom_gcc_loaded_profile**result);
extern void qcom_gcc_profile_free(qcom_gcc_loaded_profile*loaded);
extern const qcom_gcc_profile*qcom_gcc_find_compatible_profile(const qcom_gcc_profile_group*group,const char*compatible);
extern bool qcom_pll_has_opmode(const qcom_pll_layout*layout);
extern clk_hw*qcom_gcc_xlate(clk_provider*provider,const uint32_t*args,unsigned count);
extern power_domain**qcom_gcc_domain_slots(qcom_gcc_data*data,unsigned*count);
extern uint32_t qcom_mask(unsigned width);
extern int qcom_gcc_check_reg(qcom_gcc_data *data, uint8_t bank, uint32_t reg);
extern int qcom_gcc_handoff_hold(qcom_gcc_data *data);
extern int qcom_gcc_read(qcom_gcc_data *data, uint8_t bank, uint32_t reg,uint32_t *value);
extern int qcom_gcc_write(qcom_gcc_data *data, uint8_t bank, uint32_t reg,uint32_t value);
extern int qcom_gcc_update(qcom_gcc_data *data, uint8_t bank, uint32_t reg,uint32_t mask, uint32_t value);
extern qcom_gcc_clock *qcom_clock(clk_hw *hw);
extern const qcom_gcc_parent_desc *qcom_parent_desc(qcom_gcc_clock *clock,unsigned index);
extern clk_hw *qcom_parent_resolve(qcom_gcc_clock *clock, unsigned index);
extern int qcom_parent_get(qcom_gcc_clock *clock, unsigned int index,
			   clk_hw **result);
extern bool qcom_is_rcg(uint8_t type);
extern int qcom_branch_enable(clk_hw *hw);
extern void qcom_branch_disable(clk_hw *hw);
extern int qcom_branch_is_enabled(clk_hw *hw);
extern int qcom_branch_is_quiesced(clk_hw *hw, bool *quiesced);
extern uint64_t qcom_parent_rate(clk_hw *hw, uint64_t parent_rate);
extern const qcom_gcc_rate *qcom_rcg_find_rate(qcom_gcc_clock *clock,uint64_t wanted);
extern bool qcom_rcg_shared(qcom_gcc_clock *clock);
extern bool qcom_rcg_unclaimed(qcom_gcc_clock *clock);
extern int qcom_rcg_is_enabled(clk_hw *hw);
extern int qcom_rcg_wait_update(qcom_gcc_clock *clock);
extern int qcom_rcg_force_enable(qcom_gcc_clock *clock);
extern int qcom_rcg_clear_force_enable(qcom_gcc_clock *clock);
extern int qcom_rcg_hold_parent(qcom_gcc_clock*clock,uint8_t source,clk*parent);
extern int qcom_rcg_commit_cfg(qcom_gcc_clock *clock, uint32_t cfg, bool force);
extern int qcom_rcg_initialize(qcom_gcc_clock *clock);
extern int qcom_rcg_enable(clk_hw *hw);
extern void qcom_rcg_disable(clk_hw *hw);

extern unsigned qcom_rcg_get_parent(clk_hw *hw);
extern int qcom_rcg_set_parent(clk_hw *hw, unsigned index);
extern uint64_t qcom_rcg_recalc_rate(clk_hw *hw, uint64_t parent_rate);
extern int64_t qcom_rcg_round_rate(clk_hw *hw, uint64_t wanted,uint64_t *parent_rate);
extern int qcom_rcg_configure(qcom_gcc_clock *clock, bool change_parent,uint8_t source, uint32_t hid, uint32_t m, uint32_t n,uint64_t actual_rate);
extern int qcom_rcg_set_rate(clk_hw *hw, uint64_t wanted, uint64_t parent_rate);
extern clk_hw *qcom_rcg_current_parent(clk_hw *hw);
extern uint64_t qcom_hw_get_rate(clk_hw *hw);
extern int qcom_hw_round_rate(clk_hw *hw, uint64_t wanted, uint64_t *rounded);
extern int qcom_rcg_current_hid(qcom_gcc_clock *clock, uint32_t *hid);
extern int64_t qcom_byte_round_rate(clk_hw *hw, uint64_t wanted,uint64_t *parent_rate);
extern int qcom_byte_set_rate(clk_hw *hw, uint64_t wanted, uint64_t parent_rate);
extern uint64_t qcom_rate_error(uint64_t first, uint64_t second);
extern int64_t qcom_pixel_round_rate(clk_hw *hw, uint64_t wanted,uint64_t *parent_rate);
extern int qcom_pixel_set_rate(clk_hw *hw, uint64_t wanted, uint64_t parent_rate);

extern int64_t qcom_dp_round_rate(clk_hw *hw, uint64_t wanted,uint64_t *parent_rate);
extern int qcom_dp_set_rate(clk_hw *hw, uint64_t wanted, uint64_t parent_rate);
extern int64_t qcom_gp_round_rate(clk_hw *hw, uint64_t wanted,uint64_t *parent_rate);
extern int qcom_gp_set_rate(clk_hw *hw, uint64_t wanted, uint64_t parent_rate);
extern uint64_t qcom_div_recalc_rate(clk_hw *hw, uint64_t parent_rate);
extern int64_t qcom_div_round_rate(clk_hw *hw, uint64_t wanted,uint64_t *parent_rate);
extern int64_t qcom_div_programmable_round_rate(clk_hw *hw, uint64_t wanted,uint64_t *parent_rate);
extern int qcom_div_set_rate(clk_hw *hw, uint64_t wanted, uint64_t parent_rate);
extern unsigned qcom_mux_get_parent(clk_hw *hw);
extern int qcom_mux_set_parent(clk_hw *hw, unsigned index);
extern int64_t qcom_mux_round_rate(clk_hw *hw, uint64_t wanted,uint64_t *parent_rate);
extern int qcom_mux_set_rate(clk_hw *hw, uint64_t wanted, uint64_t parent_rate);
extern uint64_t qcom_fixed_div_recalc_rate(clk_hw *hw, uint64_t parent_rate);
extern int64_t qcom_fixed_div_round_rate(clk_hw *hw, uint64_t wanted,uint64_t *parent_rate);
extern const qcom_pll_layout *qcom_pll_layout_for(uint8_t type);
extern int qcom_pll_wait(qcom_gcc_clock *clock, uint32_t mask, bool set);
extern uint32_t qcom_pll_output_mask(const qcom_gcc_clock_desc *desc);
extern int qcom_pll_lock_mask(qcom_gcc_clock *clock, uint32_t *mask);
extern int qcom_pll_vote(qcom_gcc_clock *clock, bool enable);
extern uint32_t qcom_pll_user_vote_bit(const qcom_gcc_clock_desc *desc);
extern int qcom_pll_user_vote(qcom_gcc_clock *clock, bool enable);
extern int qcom_pll_restore(qcom_gcc_clock *clock, uint32_t mode,uint32_t opmode, uint32_t user);

extern const clk_ops *qcom_clock_ops(uint8_t type);
extern const reset_controller_ops qcom_reset_ops;
extern const power_domain_ops qcom_gdsc_ops;
extern int qcom_gdsc_supply_enable(qcom_gcc_domain *gdsc);
extern int qcom_gdsc_supply_disable(qcom_gcc_domain *gdsc);
extern int qcom_gdsc_initialize(qcom_gcc_domain *gdsc);
extern int qcom_gcc_configure_pll(qcom_gcc_data *data,const qcom_gcc_pll_config *config);
extern int qcom_gcc_validate(qcom_gcc_data *data);
extern int qcom_gcc_initialize(qcom_gcc_data *data);
extern int qcom_gcc_release(qcom_gcc_data *data, bool provider_registered,bool reset_registered, bool domains_registered);
extern int qcom_gcc_registration_unvote(qcom_gcc_data *data);
extern int qcom_gcc_handoff_register(qcom_gcc_data *data);

#endif
