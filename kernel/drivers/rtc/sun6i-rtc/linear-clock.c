/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * H616 and R329 RTC clock controller, adapted from Linux ccu-sun6i-rtc.c.
 */

#include"sun6i-rtc-internal.h"

#define IOSC_RATE                   16000000U
#define LOSC_RATE                   32768U
#define IOSC_DIV_MASK               0x1fU
#define IOSC_PRE_DIV                32U
#define IOSC_CALIBRATION_DIV_SHIFT  7U
#define IOSC_CALIBRATION_ENABLE     BIT(1)
#define IOSC_CALIBRATION_SOURCE     BIT(0)
#define DCXO_IOSC_ENABLE            BIT(0)
#define EXTERNAL_OSC32K_ENABLE      BIT(4)
#define HOSC32K_ENABLE              BIT(16)
#define FANOUT_ENABLE               BIT(0)
#define FANOUT_MUX_MASK             (BIT(1)|BIT(2))
#define RTC32K_MUX                  BIT(1)

static void linear_update(sun6i_rtc*rtc,unsigned reg,uint32_t mask,uint32_t value,bool keyed){
	uintn_t flags=spinlock_lock_irqsave(&rtc->hw_lock);
	uint32_t current=sun6i_rtc_readl(rtc,reg);
	current=(current&~mask)|(value&mask);
	if(keyed)current|=SUN6I_LOSC_CTRL_KEY;
	sun6i_rtc_writel(rtc,reg,current);
	spinlock_unlock_irqrestore(&rtc->hw_lock,flags);
}

static int iosc_enable(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(unlikely(!rtc))RET(EINVAL);
	linear_update(rtc,SUN6I_DCXO_CTRL,DCXO_IOSC_ENABLE,DCXO_IOSC_ENABLE,false);
	return 0;
}

static void iosc_disable(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(rtc)linear_update(rtc,SUN6I_DCXO_CTRL,DCXO_IOSC_ENABLE,0,false);
}

static int iosc_is_enabled(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(unlikely(!rtc))RET(EINVAL);
	return !!(sun6i_rtc_readl(rtc,SUN6I_DCXO_CTRL)&DCXO_IOSC_ENABLE);
}

static uint64_t iosc_rate(clk_hw*hw,uint64_t parent_rate){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	uint32_t value;
	(void)parent_rate;
	if(!rtc)return 0;
	value=sun6i_rtc_readl(rtc,SUN6I_IOSC_CALIBRATION);
	if(rtc->variant->iosc_calibration&&(value&IOSC_CALIBRATION_ENABLE))return value>>IOSC_CALIBRATION_DIV_SHIFT;
	return IOSC_RATE;
}

static const clk_ops iosc_ops={.enable=iosc_enable,.disable=iosc_disable,.is_enabled=iosc_is_enabled,.recalc_rate=iosc_rate};

static int iosc32k_prepare(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(unlikely(!rtc))RET(EINVAL);
	if(rtc->variant->iosc_calibration)linear_update(
		rtc,
		SUN6I_IOSC_CALIBRATION,
		IOSC_CALIBRATION_ENABLE|IOSC_CALIBRATION_SOURCE,
		IOSC_CALIBRATION_ENABLE|IOSC_CALIBRATION_SOURCE,
		false
	);
	return 0;
}

static void iosc32k_unprepare(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(rtc&&rtc->variant->iosc_calibration)linear_update(
		rtc,
		SUN6I_IOSC_CALIBRATION,
		IOSC_CALIBRATION_ENABLE|IOSC_CALIBRATION_SOURCE,
		0,
		false
	);
}

static uint64_t iosc32k_rate(clk_hw*hw,uint64_t parent_rate){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	uint32_t calibration,divider;
	if(!rtc)return 0;
	calibration=sun6i_rtc_readl(rtc,SUN6I_IOSC_CALIBRATION);
	if(rtc->variant->iosc_calibration&&(calibration&IOSC_CALIBRATION_SOURCE))return LOSC_RATE;
	divider=sun6i_rtc_readl(rtc,SUN6I_LOSC_CLK_PRESCAL)&IOSC_DIV_MASK;
	return parent_rate/IOSC_PRE_DIV/(divider+1U);
}

static const clk_ops iosc32k_ops={.prepare=iosc32k_prepare,.unprepare=iosc32k_unprepare,.recalc_rate=iosc32k_rate};

static uint64_t passthrough_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	return parent_rate;
}

static int register_clock(sun6i_rtc*rtc,clk_hw*hw){
	int r;
	if((r=clk_hw_register(hw))!=0)return r;
	rtc->registered_clocks[rtc->registered_clock_count++]=hw;
	return 0;
}

static unsigned osc32k_get_parent(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(!rtc||hw->num_parents<2)return 0;
	return !!(sun6i_rtc_readl(rtc,SUN6I_LOSC_CTRL)&SUN6I_LOSC_CTRL_EXT_OSC);
}

static int osc32k_set_parent(clk_hw*hw,unsigned index){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(unlikely(!rtc||index>=hw->num_parents))RET(EINVAL);
	linear_update(rtc,SUN6I_LOSC_CTRL,SUN6I_LOSC_CTRL_EXT_OSC,index?SUN6I_LOSC_CTRL_EXT_OSC:0,true);
	return 0;
}

static const clk_ops osc32k_ops={.recalc_rate=passthrough_rate,.get_parent=osc32k_get_parent,.set_parent=osc32k_set_parent};

static int external_enable(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(unlikely(!rtc))RET(EINVAL);
	linear_update(rtc,SUN6I_LOSC_CTRL,EXTERNAL_OSC32K_ENABLE,EXTERNAL_OSC32K_ENABLE,false);
	return 0;
}

static void external_disable(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(rtc)linear_update(rtc,SUN6I_LOSC_CTRL,EXTERNAL_OSC32K_ENABLE,0,false);
}

static int external_is_enabled(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(unlikely(!rtc))RET(EINVAL);
	return !!(sun6i_rtc_readl(rtc,SUN6I_LOSC_CTRL)&EXTERNAL_OSC32K_ENABLE);
}

static const clk_ops external_ops={.enable=external_enable,.disable=external_disable,.is_enabled=external_is_enabled,.recalc_rate=passthrough_rate};

static int hosc32k_enable(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(unlikely(!rtc))RET(EINVAL);
	linear_update(rtc,SUN6I_LOSC_OUT_GATING,HOSC32K_ENABLE,HOSC32K_ENABLE,false);
	return 0;
}

static void hosc32k_disable(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(rtc)linear_update(rtc,SUN6I_LOSC_OUT_GATING,HOSC32K_ENABLE,0,false);
}

static int hosc32k_is_enabled(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(unlikely(!rtc))RET(EINVAL);
	return !!(sun6i_rtc_readl(rtc,SUN6I_LOSC_OUT_GATING)&HOSC32K_ENABLE);
}

static uint64_t hosc32k_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	return parent_rate/750U;
}

static const clk_ops hosc32k_ops={.enable=hosc32k_enable,.disable=hosc32k_disable,.is_enabled=hosc32k_is_enabled,.recalc_rate=hosc32k_rate};

static unsigned rtc32k_get_parent(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(!rtc||hw->num_parents<2)return 0;
	return !!(sun6i_rtc_readl(rtc,SUN6I_LOSC_CTRL)&RTC32K_MUX);
}

static int rtc32k_set_parent(clk_hw*hw,unsigned index){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(unlikely(!rtc||index>=hw->num_parents))RET(EINVAL);
	linear_update(rtc,SUN6I_LOSC_CTRL,RTC32K_MUX,index?RTC32K_MUX:0,true);
	return 0;
}

static const clk_ops rtc32k_ops={.recalc_rate=passthrough_rate,.get_parent=rtc32k_get_parent,.set_parent=rtc32k_set_parent};

static unsigned fanout_get_parent(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	unsigned raw;
	if(!rtc)return 0;
	raw=(sun6i_rtc_readl(rtc,SUN6I_LOSC_OUT_GATING)&FANOUT_MUX_MASK)>>1;
	for(unsigned i=0;i<hw->num_parents;i++)if(rtc->modern_fanout_values[i]==raw)return i;
	return 0;
}

static int fanout_set_parent(clk_hw*hw,unsigned index){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(unlikely(!rtc||index>=hw->num_parents))RET(EINVAL);
	linear_update(rtc,SUN6I_LOSC_OUT_GATING,FANOUT_MUX_MASK,rtc->modern_fanout_values[index]<<1,false);
	return 0;
}

static int fanout_enable(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(unlikely(!rtc))RET(EINVAL);
	linear_update(rtc,SUN6I_LOSC_OUT_GATING,FANOUT_ENABLE,FANOUT_ENABLE,false);
	return 0;
}

static void fanout_disable(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(rtc)linear_update(rtc,SUN6I_LOSC_OUT_GATING,FANOUT_ENABLE,0,false);
}

static int fanout_is_enabled(clk_hw*hw){
	sun6i_rtc*rtc=hw?hw->private:NULL;
	if(unlikely(!rtc))RET(EINVAL);
	return !!(sun6i_rtc_readl(rtc,SUN6I_LOSC_OUT_GATING)&FANOUT_ENABLE);
}

static const clk_ops fanout_ops={
	.enable=fanout_enable,
	.disable=fanout_disable,
	.is_enabled=fanout_is_enabled,
	.recalc_rate=passthrough_rate,
	.get_parent=fanout_get_parent,
	.set_parent=fanout_set_parent,
};

static void init_hw(clk_hw*hw,const char*name,const clk_ops*ops,clk_hw**parents,unsigned count,sun6i_rtc*rtc){
	*hw=(clk_hw){
		.name=name,
		.ops=ops,
		.parents=parents,
		.num_parents=count,
		.private=rtc,
	};
}

static void init_single_hw(clk_hw*hw,const char*name,const clk_ops*ops,clk_hw*parent,sun6i_rtc*rtc){
	init_hw(hw,name,ops,NULL,1,rtc);
	hw->parent_storage=parent;
	hw->parents=&hw->parent_storage;
}

static int acquire_inputs(sun6i_rtc*rtc){
	int r;
	if(!(rtc->hosc=clk_get(rtc->dev,"hosc")))return errno?:EPROBE_DEFER;
	if(rtc->variant->fanout_pll32k&&!(rtc->pll32k=clk_get(rtc->dev,"pll-32k")))return errno?:EPROBE_DEFER;
	if(rtc->variant->external_oscillator){
		errno=0;
		rtc->external=clk_get_optional(rtc->dev,"ext-osc32k");
		if(!rtc->external&&(r=errno)!=0)return r;
	}
	return 0;
}

int sun6i_rtc_linear_clock_init(sun6i_rtc*rtc){
	unsigned count=0;
	int r;
	if(unlikely(!rtc||!rtc->variant||!rtc->variant->modern_clock))RET(EINVAL);
	if((r=acquire_inputs(rtc))!=0)return r;
	init_hw(&rtc->modern_iosc,rtc->clock_names[2],&iosc_ops,NULL,0,rtc);
	init_single_hw(&rtc->modern_iosc32k,"iosc-32k",&iosc32k_ops,&rtc->modern_iosc,rtc);
	if(rtc->external){
		init_single_hw(&rtc->modern_external_gate,"ext-osc32k-gate",&external_ops,rtc->external->hw,rtc);
	}
	rtc->modern_osc32k_parents[count++]=&rtc->modern_iosc32k;
	if(rtc->external)rtc->modern_osc32k_parents[count++]=&rtc->modern_external_gate;
	init_hw(&rtc->modern_osc32k,rtc->clock_names[0],&osc32k_ops,rtc->modern_osc32k_parents,count,rtc);
	init_single_hw(&rtc->modern_hosc32k,"osc24M-32k",&hosc32k_ops,rtc->hosc->hw,rtc);
	count=0;
	rtc->modern_rtc32k_parents[count++]=&rtc->modern_osc32k;
	if(!rtc->variant->rtc_single_parent)rtc->modern_rtc32k_parents[count++]=&rtc->modern_hosc32k;
	init_hw(&rtc->modern_rtc32k,"rtc-32k",&rtc32k_ops,rtc->modern_rtc32k_parents,count,rtc);
	count=0;
	rtc->modern_fanout_parents[count]=&rtc->modern_osc32k,rtc->modern_fanout_values[count++]=0;
	if(rtc->pll32k)rtc->modern_fanout_parents[count]=rtc->pll32k->hw,rtc->modern_fanout_values[count++]=1;
	else if(rtc->external)rtc->modern_fanout_parents[count]=&rtc->modern_external_gate,rtc->modern_fanout_values[count++]=1;
	rtc->modern_fanout_parents[count]=&rtc->modern_hosc32k,rtc->modern_fanout_values[count++]=2;
	init_hw(&rtc->modern_fanout,rtc->clock_names[1],&fanout_ops,rtc->modern_fanout_parents,count,rtc);
	if((r=register_clock(rtc,&rtc->modern_iosc))!=0)return r;
	if((r=register_clock(rtc,&rtc->modern_iosc32k))!=0)return r;
	if(rtc->external&&(r=register_clock(rtc,&rtc->modern_external_gate))!=0)return r;
	if((r=register_clock(rtc,&rtc->modern_osc32k))!=0)return r;
	if((r=register_clock(rtc,&rtc->modern_hosc32k))!=0)return r;
	if((r=register_clock(rtc,&rtc->modern_rtc32k))!=0)return r;
	if((r=register_clock(rtc,&rtc->modern_fanout))!=0)return r;
	rtc->clocks[0]=&rtc->modern_osc32k;
	rtc->clocks[1]=&rtc->modern_fanout;
	rtc->clocks[2]=&rtc->modern_iosc;
	return 0;
}

int sun6i_rtc_linear_clock_enable(sun6i_rtc*rtc){
	clk clock;
	int r;
	if(unlikely(!rtc||!rtc->variant||!rtc->variant->modern_clock))RET(EINVAL);
	clock=(clk){.hw=&rtc->modern_rtc32k,.consumer=rtc->dev};
	if((r=clk_prepare_enable(&clock))!=0)return r;
	rtc->rtc_clock_on=true;
	return 0;
}

void sun6i_rtc_linear_clock_disable(sun6i_rtc*rtc){
	clk clock;
	if(!rtc||!rtc->rtc_clock_on)return;
	clock=(clk){.hw=&rtc->modern_rtc32k,.consumer=rtc->dev};
	clk_disable_unprepare(&clock);
	rtc->rtc_clock_on=false;
}

void sun6i_rtc_linear_clock_release(sun6i_rtc*rtc){
	if(!rtc)return;
	clk_put(rtc->external),rtc->external=NULL;
	clk_put(rtc->pll32k),rtc->pll32k=NULL;
	clk_put(rtc->hosc),rtc->hosc=NULL;
}
