/* Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>, SPDX-License-Identifier: LGPL-3.0-or-later */
#include"msm-geni-private.h"
#include<errno.h>
#include<kernel/connections/pinctrl.h>

static void geni_disable_resources(geni_port*port){
	if(port->se_clock_on){
		clk_disable_unprepare(port->se.clock);
		port->se_clock_on=false;
	}
	if(port->se.wrapper)for(unsigned i=port->se.wrapper->num_clocks;i>0;i--)
		if(port->wrapper_clock_on[i-1U]){
			clk_disable_unprepare(port->se.wrapper->clocks[i-1U]);
			port->wrapper_clock_on[i-1U]=false;
		}
	for(unsigned i=GENI_MAX_WRAPPER_CLOCKS;i>0;i--)if(port->extra_clock_on[i-1U]){
		clk_disable_unprepare(port->extra_clocks[i-1U]);
		port->extra_clock_on[i-1U]=false;
	}
	__atomic_store_n(&port->resources_on,false,__ATOMIC_RELEASE);
}

void msm_geni_uart_release_resources(geni_port*port){
	if(!port)return;
	__atomic_store_n(&port->runtime_ready,false,__ATOMIC_RELEASE);
	if(port->pinctrl_ready&&port->se.dev)(void)pinctrl_select_state(port->se.dev,"sleep");
	geni_disable_resources(port);
	for(unsigned i=0;i<GENI_MAX_WRAPPER_CLOCKS;i++)if(port->extra_clocks[i]){
		clk_put(port->extra_clocks[i]);
		port->extra_clocks[i]=NULL;
	}
	if(port->se.clock){
		clk_put(port->se.clock);
		port->se.clock=NULL;
	}
	port->se.wrapper=NULL;
	port->pinctrl_ready=false;
}

static int geni_enable_resources(geni_port*port){
	int r;
	for(unsigned i=0;i<GENI_MAX_WRAPPER_CLOCKS;i++)if(port->extra_clocks[i]&&!port->extra_clock_on[i]){
		if((r=clk_prepare_enable(port->extra_clocks[i]))!=0)goto fail;
		port->extra_clock_on[i]=true;
	}
	for(unsigned i=0;i<port->se.wrapper->num_clocks;i++)if(!port->wrapper_clock_on[i]){
		if((r=clk_prepare_enable(port->se.wrapper->clocks[i]))!=0)goto fail;
		port->wrapper_clock_on[i]=true;
	}
	if(!port->se_clock_on){
		if((r=clk_prepare_enable(port->se.clock))!=0)goto fail;
		port->se_clock_on=true;
	}
	__atomic_store_n(&port->resources_on,true,__ATOMIC_RELEASE);
	return 0;
	fail:
	if(!port->early_configured)geni_disable_resources(port);
	return r;
}

int msm_geni_uart_prepare_resources(geni_port*port){
	geni_wrapper*wrapper=NULL;
	int r;
	if(!port||!port->se.dev)return EINVAL;
	if((r=geni_se_find_wrapper(port->se.dev,&wrapper))!=0)return r;
	if(!port->se.clock&&(port->se.clock=geni_se_get_clock(port->se.dev))==NULL)
		return errno?:EPROBE_DEFER;
	if(!port->extra_clocks[0]){
		errno=0;
		port->extra_clocks[0]=clk_get_optional(port->se.dev,"m-ahb");
		if(!port->extra_clocks[0]&&errno){
			r=errno;
			goto fail;
		}
	}
	if(!port->extra_clocks[1]){
		errno=0;
		port->extra_clocks[1]=clk_get_optional(port->se.dev,"s-ahb");
		if(!port->extra_clocks[1]&&errno){
			r=errno;
			goto fail;
		}
	}
	port->se.wrapper=wrapper;
	if(!port->pinctrl_ready){
		if((r=pinctrl_apply_default(port->se.dev))!=0)goto fail;
		// a vendor tree's default leaves the pins as GPIOs until the port is opened
		if((r=pinctrl_select_state(port->se.dev,"active"))!=0&&r!=ENOENT)goto fail;
		port->pinctrl_ready=true;
	}
	if(!__atomic_load_n(&port->resources_on,__ATOMIC_ACQUIRE)&&(r=geni_enable_resources(port))!=0)goto fail;
	if (port->early_configured) {
		r = clk_boot_handoff_complete(port->se.dev);
		if (r)
			goto fail;
	}
	return 0;
	fail:
	if(!port->early_configured)msm_geni_uart_release_resources(port);
	return r;
}

#ifdef CONFIG_FULL_SELFTEST
int msm_geni_uart_test_enable(geni_port*port){
	return geni_enable_resources(port);
}

void msm_geni_uart_test_disable(geni_port*port){
	geni_disable_resources(port);
}
#endif
