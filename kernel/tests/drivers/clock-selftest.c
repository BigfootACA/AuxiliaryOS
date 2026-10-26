/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Clock framework self-test
 *
 */

#define TAG "clock-selftest"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>

typedef struct clock_test_rate{
	clk_hw hw;
	uint64_t rate;
}clock_test_rate;

static uint64_t clock_test_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	clock_test_rate*rate=hw?hw->private:NULL;
	(void)parent_rate;
	return rate?rate->rate:0;
}

static int clock_test_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	clock_test_rate*state=hw?hw->private:NULL;
	(void)parent_rate;
	if(unlikely(!state))return EINVAL;
	state->rate=rate;
	return 0;
}

static uint64_t clock_test_parent_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	return parent_rate;
}

static int64_t clock_test_round_rate(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	(void)hw;(void)parent_rate;
	return (int64_t)((rate+999999U)/1000000U*1000000U);
}

static const clk_ops clock_test_rate_ops={
	.recalc_rate=clock_test_recalc_rate,.set_rate=clock_test_set_rate,.round_rate=clock_test_round_rate,
};
static const clk_ops clock_test_parent_ops={.recalc_rate=clock_test_parent_rate};

typedef struct clock_test_shared{
	clk_hw hw;
	unsigned disables;
}clock_test_shared;

static int clock_test_shared_quiesced(clk_hw*hw,bool*quiesced){
	(void)hw;
	*quiesced=false;
	return 0;
}

static int clock_test_shared_disable_checked(clk_hw*hw){
	clock_test_shared*state=hw->private;
	state->disables++;
	return 0;
}

static const clk_ops clock_test_shared_ops={
	.is_quiesced=clock_test_shared_quiesced,
	.disable_checked=clock_test_shared_disable_checked,
};

struct clock_test_late_parent {
	clk_hw hw;
	clk_hw *parents[2];
	clk_hw *published;
	unsigned int selected;
	unsigned int lookups;
	bool fail_switch;
};

static unsigned int clock_test_late_get(clk_hw *hw)
{
	struct clock_test_late_parent *state = hw->private;

	return state->selected;
}

static int clock_test_late_set(clk_hw *hw, unsigned int index)
{
	struct clock_test_late_parent *state = hw->private;

	if (state->fail_switch)
		return EIO;
	state->selected = index;
	return 0;
}

static int clock_test_late_resolve(clk_hw *hw, unsigned int index, clk_hw **parent)
{
	struct clock_test_late_parent *state = hw->private;

	state->lookups++;
	*parent = index == 1 ? state->published : state->parents[0];
	return *parent ? 0 : EPROBE_DEFER;
}

static const clk_ops clock_test_late_ops = {
	.get_parent = clock_test_late_get,
	.set_parent = clock_test_late_set,
	.resolve_parent = clock_test_late_resolve,
};

static int clock_late_parent_selftest(void)
{
	clk_fixed_rate first, second;
	clk_hw *first_hw = clk_fixed_rate_init(&first, "test-late-first", 24000000);
	clk_hw *second_hw = clk_fixed_rate_init(&second, "test-late-second", 48000000);
	struct clock_test_late_parent state = {
		.hw = {.ops = &clock_test_late_ops, .num_parents = 2},
		.parents = {first_hw, NULL},
	};
	clk handle = {.hw = &state.hw};
	unsigned int lookups;
	int failed = 0;

	state.hw.parents = state.parents;
	state.hw.private = &state;
#define check_late(c) do { \
	if (!(c)) { \
		failed++; \
		log_error("failed: %s", #c); \
	} \
} while (0)
	check_late(clk_set_parent(&handle, second_hw) == EPROBE_DEFER);
	check_late(!state.selected && !state.parents[1]);
	check_late(clk_prepare_enable(&handle) == 0);
	check_late(first_hw->prepare_count == 1 && first_hw->enable_count == 1);
	state.published = second_hw;
	state.hw.boot_handoff_count = 1;
	lookups = state.lookups;
	check_late(clk_set_parent(&handle, second_hw) == EBUSY);
	check_late(state.lookups == lookups && !state.selected);
	state.hw.boot_handoff_count = 0;
	state.fail_switch = true;
	check_late(clk_set_parent(&handle, second_hw) == EIO);
	check_late(!state.selected && !second_hw->prepare_count && !second_hw->enable_count);
	check_late(first_hw->prepare_count == 1 && first_hw->enable_count == 1);
	state.fail_switch = false;
	check_late(clk_set_parent(&handle, second_hw) == 0);
	check_late(state.selected == 1 && clk_get_parent(&handle) == second_hw);
	check_late(!first_hw->prepare_count && !first_hw->enable_count);
	check_late(second_hw->prepare_count == 1 && second_hw->enable_count == 1);
	clk_disable_unprepare(&handle);
	check_late(!second_hw->prepare_count && !second_hw->enable_count);
#undef check_late
	return failed;
}

static void clock_selftest(void){
	int failed = clock_late_parent_selftest();
	uint32_t gate_reg=0,divider_reg=0,mux_reg=0,child_mux_reg=0;
	clk_fixed_rate root,slow;
	clk_fixed_factor factor;
	clk_gate gate;
	clk_divider divider;
	clk_mux mux,child_mux;
	clock_test_rate adjustable={.rate=24000000};
	clk_hw passthrough={0};
	clk_hw*parents[2],*child_parents[1],*passthrough_parents[1];
	clk clock={0};
	clk_hw*root_hw=clk_fixed_rate_init(&root,"test-root",24000000);
	clk_hw*slow_hw=clk_fixed_rate_init(&slow,"test-slow",12000000);
	clk_hw*factor_hw=clk_fixed_factor_init(&factor,"test-factor",root_hw,1,2,0);
	clk_hw*gate_hw=clk_gate_init(&gate,"test-gate",factor_hw,&gate_reg,3,0);
	clk_hw*divider_hw=clk_divider_init(&divider,"test-divider",gate_hw,&divider_reg,0,4,0);
	parents[0]=divider_hw;
	parents[1]=slow_hw;
	clk_mux_init(&mux,"test-mux",parents,2,&mux_reg,0,1,0);
	clock.hw=&mux.hw;
	adjustable.hw.name="test-adjustable";
	adjustable.hw.ops=&clock_test_rate_ops;
	adjustable.hw.private=&adjustable;
	passthrough_parents[0]=&adjustable.hw;
	passthrough.name="test-rate-parent";
	passthrough.ops=&clock_test_parent_ops;
	passthrough.flags=CLK_SET_RATE_PARENT;
	passthrough.parents=passthrough_parents;
	passthrough.num_parents=1;
	#define check(c) do{ \
		if(!(c)){ \
			failed++; \
			log_error("failed: %s",#c); \
		} \
	}while(0)
	check(clk_get_rate(&clock)==12000000);
	check(clk_prepare_enable(&clock)==0);
	check((gate_reg&BIT(3))!=0);
	check(root.hw.prepare_count==1&&root.hw.enable_count==1);
	check(clk_set_rate(&(clk){.hw=divider_hw},6000000)==0);
	check(clk_get_rate(&clock)==6000000);
	check(clk_set_rate(&(clk){.hw=&passthrough},150000000)==0);
	check(adjustable.rate==150000000&&clk_get_rate(&(clk){.hw=&passthrough})==150000000);
	check(clk_set_rate(&(clk){.hw=&passthrough},150000001)==0);
	check(adjustable.rate==151000000&&clk_get_rate(&(clk){.hw=&passthrough})==151000000);
	parents[1]=&mux.hw;
	check(clk_set_parent(&clock,&mux.hw)==ELOOP&&mux_reg==0);
	child_parents[0]=&mux.hw;
	clk_mux_init(&child_mux,"test-child-mux",child_parents,1,&child_mux_reg,0,1,0);
	parents[1]=&child_mux.hw;
	check(clk_set_parent(&clock,&child_mux.hw)==ELOOP&&mux_reg==0);
	parents[1]=slow_hw;
	check(clk_set_parent(&clock,slow_hw)==0);
	check(clk_get_parent(&clock)==slow_hw&&clk_get_rate(&clock)==12000000);
	clk_disable_unprepare(&clock);
	check((gate_reg&BIT(3))==0);
	check(root.hw.prepare_count==0&&root.hw.enable_count==0);
	clock_test_shared shared={.hw={.name="test-shared",.ops=&clock_test_shared_ops}};
	clk shared_first={.hw=&shared.hw},shared_second={.hw=&shared.hw};
	shared.hw.private=&shared;
	check(clk_prepare_enable(&shared_first)==0);
	check(clk_prepare_enable(&shared_second)==0);
	check(shared.hw.prepare_count==2&&shared.hw.enable_count==2);
	check(shared_first.prepare_count==1&&shared_first.enable_count==1);
	check(shared_second.prepare_count==1&&shared_second.enable_count==1);
	check(clk_disable_unprepare_checked(&shared_second)==0);
	check(shared.hw.prepare_count==1&&shared.hw.enable_count==1);
	check(shared_first.prepare_count==1&&shared_first.enable_count==1);
	check(shared_second.prepare_count==0&&shared_second.enable_count==0);
	check(clk_disable_unprepare_checked(&shared_first)==0);
	check(!shared.hw.prepare_count&&!shared.hw.enable_count&&shared.disables==1);
	check(clk_prepare(&shared_first)==0);
	unsigned disables=shared.disables;
	check(clk_disable_unprepare_checked(&shared_second)==0);
	check(shared.hw.prepare_count==1&&!shared.hw.enable_count);
	check(shared_first.prepare_count==1&&shared.disables==disables);
	clk_unprepare(&shared_first);
	check(!shared.hw.prepare_count&&!shared.hw.enable_count);
	if(failed)log_error("%d clock self-tests failed",failed);
	else log_info("all clock self-tests passed");
	#undef check
}

static int clock_selftest_entry(void){
	clock_selftest();
	return 0;
}

REGISTER_DRIVER_SELFTEST(clock,"clock","clock self test",clock_selftest_entry,SELFTEST_DEFAULT);
