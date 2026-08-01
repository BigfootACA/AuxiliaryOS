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
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/log.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>

void clock_selftest(void){
	int failed=0;
	uint32_t gate_reg=0,divider_reg=0,mux_reg=0;
	clk_fixed_rate root,slow;
	clk_fixed_factor factor;
	clk_gate gate;
	clk_divider divider;
	clk_mux mux;
	clk_hw*parents[2];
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
	#define check(c) do{if(!(c)){failed++;log_error("failed: %s",#c);}}while(0)
	check(clk_get_rate(&clock)==12000000);
	check(clk_prepare_enable(&clock)==0);
	check((gate_reg&BIT(3))!=0);
	check(root.hw.prepare_count==1&&root.hw.enable_count==1);
	check(clk_set_rate(&(clk){.hw=divider_hw},6000000)==0);
	check(clk_get_rate(&clock)==6000000);
	check(clk_set_parent(&clock,slow_hw)==0);
	check(clk_get_parent(&clock)==slow_hw&&clk_get_rate(&clock)==12000000);
	clk_disable_unprepare(&clock);
	check((gate_reg&BIT(3))==0);
	check(root.hw.prepare_count==0&&root.hw.enable_count==0);
	if(failed)log_error("%d clock self-tests failed",failed);
	else log_info("all clock self-tests passed");
	#undef check
}
