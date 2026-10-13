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

static const clk_ops clock_test_rate_ops={.recalc_rate=clock_test_recalc_rate,.set_rate=clock_test_set_rate};
static const clk_ops clock_test_parent_ops={.recalc_rate=clock_test_parent_rate};

static void clock_selftest(void){
	int failed=0;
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
	if(failed)log_error("%d clock self-tests failed",failed);
	else log_info("all clock self-tests passed");
	#undef check
}

static int clock_selftest_entry(void){
	clock_selftest();
	return 0;
}

REGISTER_DRIVER_SELFTEST(clock,"clock","clock self test",clock_selftest_entry,SELFTEST_DEFAULT);
