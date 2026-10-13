#include "controller.h"

#define RK_PLL_MODE_SLOW 0U
#define RK_PLL_MODE_NORMAL 1U

#define RK_PLL_LOCK_RETRIES 1000U

#define RK3036_PLLCON0_FBDIV_MASK 0xfffU
#define RK3036_PLLCON0_POSTDIV1_MASK 0x7U
#define RK3036_PLLCON0_POSTDIV1_SHIFT 12U
#define RK3036_PLLCON1_REFDIV_MASK 0x3fU
#define RK3036_PLLCON1_POSTDIV2_MASK 0x7U
#define RK3036_PLLCON1_POSTDIV2_SHIFT 6U
#define RK3036_PLLCON1_LOCK_STATUS BIT(10)
#define RK3036_PLLCON1_DSMPD_MASK 0x1U
#define RK3036_PLLCON1_DSMPD_SHIFT 12U
#define RK3036_PLLCON1_PWRDOWN BIT(13)
#define RK3036_PLLCON2_FRAC_MASK 0xffffffU

#define RK3399_PLLCON0_FBDIV_MASK 0xfffU
#define RK3399_PLLCON1_REFDIV_MASK 0x3fU
#define RK3399_PLLCON1_POSTDIV1_MASK 0x7U
#define RK3399_PLLCON1_POSTDIV1_SHIFT 8U
#define RK3399_PLLCON1_POSTDIV2_MASK 0x7U
#define RK3399_PLLCON1_POSTDIV2_SHIFT 12U
#define RK3399_PLLCON2_FRAC_MASK 0xffffffU
#define RK3399_PLLCON2_LOCK_STATUS BIT(31)
#define RK3399_PLLCON3_PWRDOWN BIT(0)
#define RK3399_PLLCON3_DSMPD_MASK 0x1U
#define RK3399_PLLCON3_DSMPD_SHIFT 3U

#define RK3588_PLLCON0_M_MASK 0x3ffU
#define RK3588_PLLCON1_P_MASK 0x3fU
#define RK3588_PLLCON1_S_MASK 0x7U
#define RK3588_PLLCON1_S_SHIFT 6U
#define RK3588_PLLCON1_PWRDOWN BIT(13)
#define RK3588_PLLCON2_K_MASK 0xffffU
#define RK3588_PLLCON6_LOCK_STATUS BIT(15)

static const struct rockchip_pll_rate_table*rk_pll_find_rate(
	rk_clock*c,uint64_t rate,bool round
){
	const struct rockchip_pll_rate_table*table=c->pll->rate_table;
	unsigned i;
	if(!table||!c->pll_rate_count)return NULL;
	for(i=0;i<c->pll_rate_count;i++){
		if(table[i].rate==rate)return &table[i];
		if(round&&rate>=table[i].rate)return &table[i];
	}
	return round?&table[c->pll_rate_count-1]:NULL;
}

static bool rk_pll_is_rk3036(const rk_clock*c){
	return c&&(c->pll->type==pll_rk3328||c->pll->type==pll_rk3036);
}

static bool rk_pll_is_rk3399(const rk_clock*c){
	return c&&c->pll->type==pll_rk3399;
}

static bool rk_pll_is_rk3588(const rk_clock*c){
	return c&&(c->pll->type==pll_rk3588||
		c->pll->type==pll_rk3588_core||c->pll->type==pll_rk3588_ddr);
}

static int rk_pll_get_params(rk_clock*c,struct rockchip_pll_rate_table*out){
	const struct rockchip_pll_clock*p;
	uint32_t con0,con1,con2,con3;
	if(unlikely(!c||!out||c->kind!=RK_CLOCK_PLL||(p=c->pll)==NULL))
		return EINVAL;
	if(rk_read(c->cru,false,(uint32_t)p->con_offset,&con0))return ERANGE;
	if(rk_read(c->cru,false,(uint32_t)p->con_offset+4,&con1))return ERANGE;
	if(rk_read(c->cru,false,(uint32_t)p->con_offset+8,&con2))return ERANGE;
	*out=(struct rockchip_pll_rate_table){0};
	if(rk_pll_is_rk3036(c)){
		out->fbdiv=con0&RK3036_PLLCON0_FBDIV_MASK;
		out->postdiv1=(con0>>RK3036_PLLCON0_POSTDIV1_SHIFT)&
			RK3036_PLLCON0_POSTDIV1_MASK;
		out->refdiv=con1&RK3036_PLLCON1_REFDIV_MASK;
		out->postdiv2=(con1>>RK3036_PLLCON1_POSTDIV2_SHIFT)&
			RK3036_PLLCON1_POSTDIV2_MASK;
		out->dsmpd=(con1>>RK3036_PLLCON1_DSMPD_SHIFT)&
			RK3036_PLLCON1_DSMPD_MASK;
		out->frac=con2&RK3036_PLLCON2_FRAC_MASK;
		return 0;
	}
	if(rk_pll_is_rk3399(c)){
		if(rk_read(c->cru,false,(uint32_t)p->con_offset+12,&con3))return ERANGE;
		out->fbdiv=con0&RK3399_PLLCON0_FBDIV_MASK;
		out->refdiv=con1&RK3399_PLLCON1_REFDIV_MASK;
		out->postdiv1=(con1>>RK3399_PLLCON1_POSTDIV1_SHIFT)&
			RK3399_PLLCON1_POSTDIV1_MASK;
		out->postdiv2=(con1>>RK3399_PLLCON1_POSTDIV2_SHIFT)&
			RK3399_PLLCON1_POSTDIV2_MASK;
		out->frac=con2&RK3399_PLLCON2_FRAC_MASK;
		out->dsmpd=(con3>>RK3399_PLLCON3_DSMPD_SHIFT)&
			RK3399_PLLCON3_DSMPD_MASK;
		return 0;
	}
	if(!rk_pll_is_rk3588(c))return ENOTSUP;
	out->m=con0&RK3588_PLLCON0_M_MASK;
	out->p=con1&RK3588_PLLCON1_P_MASK;
	out->s=(con1>>RK3588_PLLCON1_S_SHIFT)&RK3588_PLLCON1_S_MASK;
	out->k=con2&RK3588_PLLCON2_K_MASK;
	return 0;
}

static uint64_t rk_pll_rate(clk_hw*hw,uint64_t parent_rate){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_pll_clock*p;
	struct rockchip_pll_rate_table cur;
	uint64_t rate,frac;
	unsigned mode;
	if(unlikely(!c||c->kind!=RK_CLOCK_PLL||(p=c->pll)==NULL))return 0;
	mode=rk_pll_mode(c);
	if(mode!=RK_PLL_MODE_NORMAL)return parent_rate;
	if(rk_pll_get_params(c,&cur))return 0;
	if(rk_pll_is_rk3036(c)||rk_pll_is_rk3399(c)){
		if(!cur.refdiv||!cur.postdiv1||!cur.postdiv2)return parent_rate;
		rate=parent_rate*cur.fbdiv/cur.refdiv;
		if(!cur.dsmpd){
			frac=parent_rate*cur.frac/cur.refdiv;
			rate+=frac>>24;
		}
		return rate/cur.postdiv1/cur.postdiv2;
	}else{
		if(!cur.p)return parent_rate;
		rate=parent_rate*cur.m/cur.p;
		if(cur.k)rate+=parent_rate*cur.k/((uint64_t)cur.p*65535U);
		rate>>=cur.s;
		return p->type==pll_rk3588_ddr?rate*2:rate;
	}
}

static int64_t rk_pll_round(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_pll_rate_table*entry;
	(void)parent_rate;
	if(unlikely(!c||c->kind!=RK_CLOCK_PLL||!rate))return -EINVAL;
	entry=rk_pll_find_rate(c,rate,true);
	return entry?(int64_t)entry->rate:(int64_t)rk_pll_rate(hw,*parent_rate);
}

static int rk_pll_set_mode(rk_clock*c,unsigned mode){
	unsigned width=c->pll->type==pll_rk3328?1:2;
	return rk_field_write(c->cru,false,(uint32_t)c->pll->mode_offset,
		(unsigned)c->pll->mode_shift,width,mode,true);
}

static int rk_pll_wait_lock(rk_clock*c){
	uint32_t offset,mask,value;
	unsigned i;
	int r;
	if(rk_pll_is_rk3036(c))
		offset=(uint32_t)c->pll->con_offset+4,mask=RK3036_PLLCON1_LOCK_STATUS;
	else if(rk_pll_is_rk3399(c))
		offset=(uint32_t)c->pll->con_offset+8,mask=RK3399_PLLCON2_LOCK_STATUS;
	else if(rk_pll_is_rk3588(c))
		offset=(uint32_t)c->pll->con_offset+24,mask=RK3588_PLLCON6_LOCK_STATUS;
	else return ENOTSUP;
	for(i=0;i<RK_PLL_LOCK_RETRIES;i++){
		if((r=rk_read(c->cru,false,offset,&value))!=0)return r;
		if(value&mask)return 0;
		usleep(1);
	}
	return ETIMEDOUT;
}

static int rk_pll_program_rk3036(
	rk_clock*c,const struct rockchip_pll_rate_table*r
){
	uint32_t base=(uint32_t)c->pll->con_offset,con2;
	int ret;
	ret=rk_update(
		c->cru,false,base,
		RK3036_PLLCON0_FBDIV_MASK|(RK3036_PLLCON0_POSTDIV1_MASK<<RK3036_PLLCON0_POSTDIV1_SHIFT),
		r->fbdiv|(r->postdiv1<<RK3036_PLLCON0_POSTDIV1_SHIFT),true
	);
	if(ret)return ret;
	ret=rk_update(
		c->cru,false,base+4,
		RK3036_PLLCON1_REFDIV_MASK|(RK3036_PLLCON1_POSTDIV2_MASK<<RK3036_PLLCON1_POSTDIV2_SHIFT)|
		(RK3036_PLLCON1_DSMPD_MASK<<RK3036_PLLCON1_DSMPD_SHIFT),
		r->refdiv|(r->postdiv2<<RK3036_PLLCON1_POSTDIV2_SHIFT)|(r->dsmpd<<RK3036_PLLCON1_DSMPD_SHIFT),true
	);
	if(ret)return ret;
	spinlock_lock(&c->cru->lock);
	ret=rk_read(c->cru,false,base+8,&con2);
	if(!ret)ret=rk_write(c->cru,base+8,(con2&~RK3036_PLLCON2_FRAC_MASK)|(r->frac&RK3036_PLLCON2_FRAC_MASK));
	spinlock_unlock(&c->cru->lock);
	if(ret)return ret;
	return rk_pll_wait_lock(c);
}

static int rk_pll_program_rk3399(
	rk_clock*c,const struct rockchip_pll_rate_table*r
){
	uint32_t base=(uint32_t)c->pll->con_offset,con2;
	int ret;
	ret=rk_update(c->cru,false,base,RK3399_PLLCON0_FBDIV_MASK,r->fbdiv,true);
	if(ret)return ret;
	ret=rk_update(
		c->cru,false,base+4,
		RK3399_PLLCON1_REFDIV_MASK|(RK3399_PLLCON1_POSTDIV1_MASK<<RK3399_PLLCON1_POSTDIV1_SHIFT)|
		(RK3399_PLLCON1_POSTDIV2_MASK<<RK3399_PLLCON1_POSTDIV2_SHIFT),
		r->refdiv|(r->postdiv1<<RK3399_PLLCON1_POSTDIV1_SHIFT)|(r->postdiv2<<RK3399_PLLCON1_POSTDIV2_SHIFT),true
	);
	if(ret)return ret;
	spinlock_lock(&c->cru->lock);
	ret=rk_read(c->cru,false,base+8,&con2);
	if(!ret)ret=rk_write(c->cru,base+8,(con2&~RK3399_PLLCON2_FRAC_MASK)|(r->frac&RK3399_PLLCON2_FRAC_MASK));
	spinlock_unlock(&c->cru->lock);
	if(ret)return ret;
	ret=rk_update(c->cru,false,base+12,RK3399_PLLCON3_DSMPD_MASK<<RK3399_PLLCON3_DSMPD_SHIFT,r->dsmpd<<RK3399_PLLCON3_DSMPD_SHIFT,true);
	if(ret)return ret;
	return rk_pll_wait_lock(c);
}

static int rk_pll_program_rk3588(
	rk_clock*c,const struct rockchip_pll_rate_table*r
){
	uint32_t base=(uint32_t)c->pll->con_offset;
	int ret;
	ret=rk_update(c->cru,false,base+4,RK3588_PLLCON1_PWRDOWN,RK3588_PLLCON1_PWRDOWN,true);
	if(ret)return ret;
	ret=rk_update(c->cru,false,base,RK3588_PLLCON0_M_MASK,r->m,true);
	if(ret)return ret;
	ret=rk_update(
		c->cru,false,base+4,RK3588_PLLCON1_P_MASK|(RK3588_PLLCON1_S_MASK<<RK3588_PLLCON1_S_SHIFT),
		r->p|(r->s<<RK3588_PLLCON1_S_SHIFT),true
	);
	if(ret)return ret;
	ret=rk_update(c->cru,false,base+8,RK3588_PLLCON2_K_MASK,r->k,true);
	if(ret)return ret;
	ret=rk_update(c->cru,false,base+4,RK3588_PLLCON1_PWRDOWN,0,true);
	if(ret)return ret;
	return rk_pll_wait_lock(c);
}

static int rk_pll_program(
	rk_clock*c,const struct rockchip_pll_rate_table*rate
){
	if(rk_pll_is_rk3036(c))return rk_pll_program_rk3036(c,rate);
	if(rk_pll_is_rk3399(c))return rk_pll_program_rk3399(c,rate);
	if(rk_pll_is_rk3588(c))return rk_pll_program_rk3588(c,rate);
	return ENOTSUP;
}

static int rk_pll_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_pll_rate_table*entry;
	struct rockchip_pll_rate_table old;
	unsigned old_mode;
	bool remux=false;
	int r,rollback,mode_r;
	(void)parent_rate;
	if(unlikely(!c||c->kind!=RK_CLOCK_PLL))return EINVAL;
	if(!(entry=rk_pll_find_rate(c,rate,false)))return EINVAL;
	if((r=mutex_lock(&c->rate_lock))!=0)return r;
	if((r=rk_pll_get_params(c,&old))!=0)goto out;
	old_mode=rk_pll_mode(c);
	if(
		!(c->pll->pll_flags&ROCKCHIP_PLL_FIXED_MODE)&&(rk_pll_is_rk3036(c)||rk_pll_is_rk3399(c)||c->pll->type==pll_rk3588)&&
		old_mode==RK_PLL_MODE_NORMAL
	){
		if((r=rk_pll_set_mode(c,RK_PLL_MODE_SLOW))!=0)goto out;
		remux=true;
	}
	r=rk_pll_program(c,entry);
	if(r){
		rollback=rk_pll_program(c,&old);
		if(rollback)dev_err(
			c->cru->dev,
			"failed to restore PLL %s after error %d: %d",
			c->hw.name,r,rollback
		);
		if(remux&&!rollback){
			mode_r=rk_pll_set_mode(c,old_mode);
			if(mode_r)dev_err(c->cru->dev,"failed to restore PLL %s mode: %d",c->hw.name,mode_r);
		}
		goto out;
	}
	if(remux&&(mode_r=rk_pll_set_mode(c,old_mode))!=0){
		r=mode_r;
		rollback=rk_pll_program(c,&old);
		if(!rollback)rollback=rk_pll_set_mode(c,old_mode);
		if(rollback)dev_err(
			c->cru->dev,
			"failed to restore PLL %s after mode error %d: %d",
			c->hw.name,mode_r,rollback
		);
	}
out:
	mutex_unlock(&c->rate_lock);
	return r;
}

static int rk_pll_power_field(rk_clock*c,uint32_t*offset,uint32_t*mask){
	if(unlikely(!c||!c->pll||!offset||!mask))return EINVAL;
	if(rk_pll_is_rk3036(c))
		*offset=(uint32_t)c->pll->con_offset+4,*mask=RK3036_PLLCON1_PWRDOWN;
	else if(rk_pll_is_rk3399(c))
		*offset=(uint32_t)c->pll->con_offset+12,*mask=RK3399_PLLCON3_PWRDOWN;
	else if(rk_pll_is_rk3588(c))
		*offset=(uint32_t)c->pll->con_offset+4,*mask=RK3588_PLLCON1_PWRDOWN;
	else return ENOTSUP;
	return 0;
}

static int rk_pll_enable(clk_hw*hw){
	rk_clock*c=hw?hw->private:NULL;
	uint32_t offset,mask;
	int r;
	if(unlikely(!c||c->kind!=RK_CLOCK_PLL))return EINVAL;
	if((r=rk_pll_power_field(c,&offset,&mask))!=0)return r;
	if((r=mutex_lock(&c->rate_lock))!=0)return r;
	r=rk_update(c->cru,false,offset,mask,0,true);
	if(!r&&(r=rk_pll_wait_lock(c))!=0)
		(void)rk_update(c->cru,false,offset,mask,mask,true);
	mutex_unlock(&c->rate_lock);
	return r;
}

static void rk_pll_disable(clk_hw*hw){
	rk_clock*c=hw?hw->private:NULL;
	uint32_t offset,mask;
	if(!c||c->kind!=RK_CLOCK_PLL)return;
	if(rk_pll_power_field(c,&offset,&mask)!=0)return;
	(void)mutex_lock_uninterruptible(&c->rate_lock);
	(void)rk_update(c->cru,false,offset,mask,mask,true);
	mutex_unlock(&c->rate_lock);
}

static int rk_pll_is_enabled(clk_hw*hw){
	rk_clock*c=hw?hw->private:NULL;
	uint32_t offset,value,mask;
	int r;
	if(unlikely(!c||c->kind!=RK_CLOCK_PLL))return EINVAL;
	if((r=rk_pll_power_field(c,&offset,&mask))!=0)return r;
	if(rk_read(c->cru,false,offset,&value))return 0;
	return !(value&mask);
}

const clk_ops rk_pll_ops={
	.enable=rk_pll_enable,
	.disable=rk_pll_disable,
	.is_enabled=rk_pll_is_enabled,
	.recalc_rate=rk_pll_rate,
	.round_rate=rk_pll_round,
	.set_rate=rk_pll_set_rate,
	.get_parent=rk_get_parent,
};
