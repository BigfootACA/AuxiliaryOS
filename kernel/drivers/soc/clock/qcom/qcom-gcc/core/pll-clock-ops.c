#define TAG "qcom-gcc-pll-clock-ops"
#include"qcom-gcc-private.h"
#include<kernel/task/sync.h>

static mutex pll_config_lock=mutex_initiator("qcom-pll-config");
static int qcom_pll_configure_once(qcom_gcc_clock*clock);

static int qcom_pll_is_enabled(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_pll_layout*layout;
	uint32_t mode,opmode;
	int r;
	if(unlikely(!clock||!clock->owner||!clock->desc||!(layout=qcom_pll_layout_for(clock->desc->shift))))return EINVAL;
	if((r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg,&mode))!=0)return r;
	if(mode&QCOM_PLL_VOTE_FSM_ENA)return !!(mode&QCOM_PLL_ACTIVE_FLAG);
	if(!qcom_pll_has_opmode(layout))return !!(mode&QCOM_PLL_LOCK_DET);
	if(!(mode&QCOM_PLL_OUTCTRL))return 0;
	if((r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg+layout->opmode,&opmode))!=0)return r;
	return !!(opmode&QCOM_PLL_RUN);
}

static int qcom_pll_enable(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_clock_desc*desc;
	const qcom_pll_layout*layout;
	uint32_t lock_mask,mode,opmode=0,user,vote_bit;
	int enabled,r;
	if(unlikely(!clock||!clock->owner||(desc=clock->desc)==NULL||!(layout=qcom_pll_layout_for(desc->shift))))return EINVAL;
	if((r=qcom_pll_configure_once(clock))!=0)return r;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg,&mode))!=0)return r;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+layout->user,&user))!=0)return r;
	vote_bit=qcom_pll_user_vote_bit(desc);
	if(vote_bit&&(user&vote_bit))return qcom_pll_user_vote(clock,true);
	if(mode&QCOM_PLL_VOTE_FSM_ENA)return qcom_pll_vote(clock,true);
	if(qcom_pll_has_opmode(layout)&&
	   (r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+layout->opmode,&opmode))!=0)return r;
	enabled=qcom_pll_has_opmode(layout)?
		!!((mode&QCOM_PLL_OUTCTRL)&&(opmode&QCOM_PLL_RUN)):
		(mode&(QCOM_PLL_OUTCTRL|QCOM_PLL_BYPASSNL|QCOM_PLL_RESET_N))==
			(QCOM_PLL_OUTCTRL|QCOM_PLL_BYPASSNL|QCOM_PLL_RESET_N);
	if(enabled)return 0;
	if(!qcom_pll_has_opmode(layout)){
		if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_BYPASSNL,QCOM_PLL_BYPASSNL))!=0)goto restore;
		usleep(5);
	}else if(desc->shift==3U){
		if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_BYPASSNL,QCOM_PLL_BYPASSNL))!=0)goto restore;
		usleep(1);
	}else if(desc->shift==1U){
		if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_OUTCTRL,0))!=0)goto restore;
		if((r=qcom_gcc_write(clock->owner,desc->bank,desc->reg+layout->opmode,QCOM_PLL_STANDBY))!=0)goto restore;
	}
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_RESET_N,QCOM_PLL_RESET_N))!=0)goto restore;
	if(qcom_pll_has_opmode(layout)&&
	   (r=qcom_gcc_write(clock->owner,desc->bank,desc->reg+layout->opmode,QCOM_PLL_RUN))!=0)goto restore;
	if((r=qcom_pll_lock_mask(clock,&lock_mask))!=0)goto restore;
	if((r=qcom_pll_wait(clock,lock_mask,true))!=0)goto restore;
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg+layout->user,qcom_pll_output_mask(desc),qcom_pll_output_mask(desc)))!=0)goto restore;
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_OUTCTRL,QCOM_PLL_OUTCTRL))==0)return 0;
restore:
	{
		int cleanup=qcom_pll_restore(clock,mode,opmode,user);
		if(cleanup)dev_warn(clock->owner->dev,"%s failed to restore PLL controls: %s",desc->name,strerror(cleanup));
	}
	return r;
}

static int qcom_pll_disable_direct(qcom_gcc_clock*clock){
	const qcom_gcc_clock_desc*desc=clock->desc;
	const qcom_pll_layout*layout=qcom_pll_layout_for(desc->shift);
	uint32_t mode,opmode=0,user;
	int r;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg,&mode))!=0)return r;
	if(qcom_pll_has_opmode(layout)&&
	   (r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+layout->opmode,&opmode))!=0)return r;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+layout->user,&user))!=0)return r;
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_OUTCTRL,0))!=0)goto restore;
	if(qcom_pll_has_opmode(layout)&&
		desc->shift!=QCOM_PLL_TYPE_PONGO_ELU&&
		(r=qcom_gcc_update(clock->owner,desc->bank,desc->reg+layout->user,qcom_pll_output_mask(desc),0))!=0
	)goto restore;
	if(!qcom_pll_has_opmode(layout)){
		usleep(1);
		if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_RESET_N|QCOM_PLL_BYPASSNL,0))!=0)
			goto restore;
	}else if((r=qcom_gcc_write(clock->owner,desc->bank,desc->reg+layout->opmode,QCOM_PLL_STANDBY))!=0)goto restore;
	if(qcom_pll_has_opmode(layout)&&
		desc->shift==QCOM_PLL_TYPE_ZONDA&&
		(r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_RESET_N|QCOM_PLL_BYPASSNL,0))!=0
	)goto restore;
	if((desc->flags&QCOM_CLK_PLL_RESET)&&(r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_RESET_N,0))!=0)goto restore;
	return 0;
restore:
	{
		int cleanup=qcom_pll_restore(clock,mode,opmode,user);
		if(cleanup)dev_warn(clock->owner->dev,"%s failed to restore PLL after disable error: %s",desc->name,strerror(cleanup));
	}
	return r;
}

static void qcom_pll_disable(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_clock_desc*desc;
	const qcom_pll_layout*layout;
	uint32_t mode,user,vote_bit;
	int r;
	if(
		!clock||!clock->owner||(desc=clock->desc)==NULL||(desc->flags&QCOM_CLK_NO_DISABLE)||
		!(layout=qcom_pll_layout_for(desc->shift))
	)return;
	/* Keep a boot PLL running until a consumer owns it. */
	if(clock->handoff_hold)return;
	(void)layout;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg,&mode))!=0)goto done;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+layout->user,&user))!=0)goto done;
	vote_bit=qcom_pll_user_vote_bit(desc);
	if(vote_bit&&(user&vote_bit))r=qcom_pll_user_vote(clock,false);
	else r=(mode&QCOM_PLL_VOTE_FSM_ENA)?qcom_pll_vote(clock,false):qcom_pll_disable_direct(clock);
done:
	if(r)dev_warn(clock->owner->dev,"%s failed to disable PLL: %s",desc->name,strerror(r));
}

static int qcom_pll_configure_once(qcom_gcc_clock*clock){
	const qcom_gcc_profile*profile=clock->owner->profile;
	int r=0;
	if(__atomic_load_n(&clock->pll_configured,__ATOMIC_ACQUIRE))return 0;
	(void)mutex_lock_uninterruptible(&pll_config_lock);
	if(clock->pll_configured)goto out;
	for(unsigned i=0;profile&&i<profile->num_pll_configs;i++){
		const qcom_gcc_pll_config*config=&profile->pll_configs[i];
		if(config->bank!=clock->desc->bank||config->offset!=clock->desc->reg)continue;
		if((r=qcom_gcc_configure_pll(clock->owner,config))!=0)goto out;
	}
	__atomic_store_n(&clock->pll_configured,true,__ATOMIC_RELEASE);
out:
	mutex_unlock(&pll_config_lock);
	return r;
}

static int qcom_pll_prepare(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_clock_desc*desc;
	const qcom_pll_layout*layout;
	uint32_t mode,opmode,user,vote_bit;
	int cleanup,r;
	if(unlikely(!clock||!clock->owner||(desc=clock->desc)==NULL||!(layout=qcom_pll_layout_for(desc->shift))))return EINVAL;
	if (clk_hw_boot_protected(hw)) {
		vote_bit = qcom_pll_user_vote_bit(desc);
		if (vote_bit) {
			r = qcom_gcc_read(clock->owner, desc->bank,
					  desc->reg + layout->user, &user);
			if (r)
				return r;
			/* Vote-run PLLs may stay locked with OPMODE in standby. */
			if (user & vote_bit) {
				r = qcom_gcc_read(clock->owner, desc->bank, desc->reg, &mode);
				return r ? r : (mode & QCOM_PLL_LOCK_DET ? 0 : EBUSY);
			}
		}
		r = qcom_pll_is_enabled(hw);
		return r == 1 ? 0 : (r ? r : EBUSY);
	}
	if((r=qcom_pll_configure_once(clock))!=0)return r;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg,&mode))!=0)return r;
	if(desc->shift==QCOM_PLL_TYPE_TAYCAN_ELU||desc->shift==QCOM_PLL_TYPE_LUCID_OLE||desc->shift==QCOM_PLL_TYPE_LUCID_5LPE){
		if(
			((desc->shift==QCOM_PLL_TYPE_TAYCAN_ELU||desc->shift==QCOM_PLL_TYPE_LUCID_OLE)&&!(mode&QCOM_PLL_TAYCAN_PCAL_NEEDED))||
			(desc->shift==QCOM_PLL_TYPE_LUCID_5LPE&&(mode&QCOM_PLL_5LPE_PCAL_DONE))
		)return 0;
		if((r=qcom_pll_enable(hw))!=0)return r;
		if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+layout->user,&user))!=0)return r;
		vote_bit=qcom_pll_user_vote_bit(desc);
		if(vote_bit&&(user&vote_bit))return qcom_pll_user_vote(clock,false);
		return qcom_pll_disable_direct(clock);
	}
	if(desc->shift!=QCOM_PLL_TYPE_PONGO_ELU||(mode&QCOM_PLL_PONGO_CLOCK_SELECT))return 0;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+layout->opmode,&opmode))!=0)return r;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+layout->user,&user))!=0)return r;
	if((r=qcom_gcc_write(clock->owner,desc->bank,desc->reg+layout->opmode,QCOM_PLL_RUN))!=0)goto restore;
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_RESET_N|QCOM_PLL_PONGO_XO_PRESENT,QCOM_PLL_RESET_N|QCOM_PLL_PONGO_XO_PRESENT))!=0)
		goto restore;
	if((r=qcom_pll_wait(clock,QCOM_PLL_LOCK_DET,true))!=0)goto restore;
	if((r=qcom_gcc_write(clock->owner,desc->bank,desc->reg+layout->opmode,QCOM_PLL_STANDBY))!=0)goto restore;
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_PONGO_CLOCK_SELECT,QCOM_PLL_PONGO_CLOCK_SELECT))!=0)goto restore;
	return 0;
restore:
	cleanup=qcom_pll_restore(clock,mode,opmode,user);
	if(cleanup)dev_warn(clock->owner->dev,"%s failed to restore PLL calibration state: %s",desc->name,strerror(cleanup));
	return r;
}

static uint64_t qcom_pll_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_pll_layout*layout;
	uint32_t l,alpha=0;
	if(!clock||!clock->owner||!clock->desc||!(layout=qcom_pll_layout_for(clock->desc->shift)))return 0;
	if(!parent_rate)parent_rate=QCOM_PLL_PARENT_RATE;
	if(qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg+layout->l,&l)!=0)return 0;
	if(clock->desc->shift==QCOM_PLL_TYPE_RIVIAN_ELU)return parent_rate*l;
	if(clock->desc->shift!=QCOM_PLL_TYPE_PONGO_ELU&&qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg+layout->alpha,&alpha)!=0)return 0;
	if(clock->desc->shift==QCOM_PLL_TYPE_TAYCAN_ELU||clock->desc->shift==QCOM_PLL_TYPE_LUCID_OLE)l&=0xffffU;
	else if(clock->desc->shift==QCOM_PLL_TYPE_PONGO_ELU)l&=0xfffU;
	alpha&=qcom_mask(QCOM_PLL_ALPHA_WIDTH);
	return parent_rate*l+((parent_rate*alpha)>>QCOM_PLL_ALPHA_WIDTH);
}

static uint64_t qcom_pll_calc(uint64_t wanted,uint64_t parent_rate,uint32_t*l,uint32_t*alpha){
	uint64_t base,quotient,remainder,fraction,scaled;
	if(!parent_rate)parent_rate=QCOM_PLL_PARENT_RATE;
	quotient=wanted/parent_rate,remainder=wanted%parent_rate;
	if(remainder>(UINT64_MAX-(parent_rate-1U))>>QCOM_PLL_ALPHA_WIDTH)return 0;
	scaled=(remainder<<QCOM_PLL_ALPHA_WIDTH)+parent_rate-1U;
	fraction=scaled/parent_rate;
	if(fraction>qcom_mask(QCOM_PLL_ALPHA_WIDTH))quotient++,fraction=0;
	if(quotient>UINT32_MAX||quotient>UINT64_MAX/parent_rate)return 0;
	base=parent_rate*quotient;
	if(fraction&&parent_rate>UINT64_MAX/fraction)return 0;
	*l=(uint32_t)quotient,*alpha=(uint32_t)fraction;
	fraction=(parent_rate*fraction)>>QCOM_PLL_ALPHA_WIDTH;
	return base>UINT64_MAX-fraction?0:base+fraction;
}

static int64_t qcom_pll_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*parent_rate){
	uint32_t l,alpha;
	uint64_t rounded;
	(void)hw;
	if(!parent_rate||!wanted)return -EINVAL;
	if(!(rounded=qcom_pll_calc(wanted,*parent_rate,&l,&alpha))||rounded>INT64_MAX)return -ERANGE;
	return (int64_t)rounded;
}

static int qcom_pll_latch_rate(qcom_gcc_clock*clock){
	const qcom_gcc_clock_desc*desc=clock->desc;
	uint32_t lock_mask,mode;
	int r;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg,&mode))!=0)return r;
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_UPDATE,QCOM_PLL_UPDATE))!=0)return r;
	usleep(1);
	if(mode&QCOM_PLL_UPDATE_BYPASS){
		if((r=qcom_pll_wait(clock,QCOM_PLL_ACK_LATCH,true))!=0)return r;
		if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_UPDATE,0))!=0)return r;
	}else if((r=qcom_pll_wait(clock,QCOM_PLL_UPDATE,false))!=0)return r;
	if((r=qcom_pll_wait(clock,QCOM_PLL_ACK_LATCH,false))!=0)return r;
	usleep(desc->shift==2U?100U:10U);
	if((r=qcom_pll_lock_mask(clock,&lock_mask))!=0)return r;
	return qcom_pll_wait(clock,lock_mask,true);
}

static int qcom_pll_apply_rate(qcom_gcc_clock*clock,bool enabled){
	uint32_t lock_mask,mode;
	int r;
	if(
		clock->desc->shift==QCOM_PLL_TYPE_TAYCAN_ELU||
		clock->desc->shift==QCOM_PLL_TYPE_LUCID_OLE||
		clock->desc->shift==QCOM_PLL_TYPE_LUCID_5LPE
	){
		/*
		 * As in Linux, latch L and alpha even while the output is off. A PLL
		 * already out of reset runs from its last latched input once enabled,
		 * which after a bootloader shutdown is not the programmed rate.
		 */
		if((r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg,&mode))!=0)return r;
		if(!enabled&&!(mode&QCOM_PLL_RESET_N))return 0;
		if((r=qcom_gcc_update(clock->owner,clock->desc->bank,clock->desc->reg,QCOM_PLL_5LPE_LATCH_INPUT,QCOM_PLL_5LPE_LATCH_INPUT))!=0)return r;
		usleep(1);
		if((r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg,&mode))!=0||!(mode&QCOM_PLL_5LPE_LATCH_ACK)){
			(void)qcom_gcc_update(clock->owner,clock->desc->bank,clock->desc->reg,QCOM_PLL_5LPE_LATCH_INPUT,0);
			return r?r:EIO;
		}
		if((r=qcom_gcc_update(clock->owner,clock->desc->bank,clock->desc->reg,QCOM_PLL_5LPE_LATCH_INPUT,0))!=0)return r;
		if(enabled&&(r=qcom_pll_wait(clock,QCOM_PLL_LOCK_DET,true))!=0)return r;
		usleep(100);
		return 0;
	}
	if(!enabled)return 0;
	if(clock->desc->shift!=QCOM_PLL_TYPE_ZONDA)return qcom_pll_latch_rate(clock);
	usleep(5);
	if((r=qcom_pll_lock_mask(clock,&lock_mask))!=0)return r;
	if((r=qcom_pll_wait(clock,lock_mask,true))!=0)return r;
	usleep(100);
	return 0;
}

static int qcom_pll_set_rate(clk_hw*hw,uint64_t wanted,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_pll_layout*layout;
	uint32_t l,alpha,old_l,old_alpha;
	uint64_t rounded;
	int cleanup,enabled,r;
	if(unlikely(!clock||!clock->owner||!clock->desc||!(layout=qcom_pll_layout_for(clock->desc->shift))))return EINVAL;
	if(clock->desc->flags&QCOM_CLK_PLL_FIXED)return ENOTSUP;
	if(!(rounded=qcom_pll_calc(wanted,parent_rate,&l,&alpha)))return ERANGE;
	if(rounded!=wanted)return ERANGE;
	if((r=qcom_pll_configure_once(clock))!=0)return r;
	if((enabled=qcom_pll_is_enabled(hw))!=0&&enabled!=1)return enabled;
	if((r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg+layout->l,&old_l))!=0)return r;
	if((r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg+layout->alpha,&old_alpha))!=0)return r;
	if(clock->desc->shift==QCOM_PLL_TYPE_TAYCAN_ELU||clock->desc->shift==QCOM_PLL_TYPE_LUCID_OLE)
		r=qcom_gcc_update(clock->owner,clock->desc->bank,clock->desc->reg+layout->l,0xffffU,l);
	else r=qcom_gcc_write(clock->owner,clock->desc->bank,clock->desc->reg+layout->l,l);
	if(r)goto restore;
	if((r=qcom_gcc_write(clock->owner,clock->desc->bank,clock->desc->reg+layout->alpha,alpha))!=0)goto restore;
	if((r=qcom_pll_apply_rate(clock,enabled!=0))!=0)goto restore;
	clock->cached_rate=(uint32_t)MIN(rounded,UINT32_MAX);
	return 0;
restore:
	cleanup=qcom_gcc_write(clock->owner,clock->desc->bank,clock->desc->reg+layout->l,old_l);
	if(!cleanup)cleanup=qcom_gcc_write(clock->owner,clock->desc->bank,clock->desc->reg+layout->alpha,old_alpha);
	if(!cleanup)cleanup=qcom_pll_apply_rate(clock,enabled!=0);
	if(cleanup)dev_warn(clock->owner->dev,"%s failed to restore PLL rate: %s",clock->desc->name,strerror(cleanup));
	return r;
}

static const qcom_gcc_divider*qcom_postdiv_current(qcom_gcc_clock*clock,uint32_t*raw){
	const qcom_gcc_clock_desc*desc=clock->desc;
	const qcom_gcc_profile*profile=clock->owner->profile;
	unsigned end=(unsigned)desc->rate_start+desc->rate_count;
	uint32_t value;
	if(end>profile->num_dividers||qcom_gcc_read(clock->owner,desc->bank,desc->reg,&value)!=0)return NULL;
	value=(value>>desc->shift)&qcom_mask(desc->width);
	if(raw)*raw=value;
	for(unsigned index=desc->rate_start;index<end;index++)
		if(profile->dividers[index].value==value)
			return &profile->dividers[index];
	return desc->rate_count?&profile->dividers[desc->rate_start]:NULL;
}

static uint64_t qcom_postdiv_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_divider*divider;
	if(!clock||!clock->owner||!clock->desc||!(divider=qcom_postdiv_current(clock,NULL))||!divider->divisor)return 0;
	return parent_rate/divider->divisor;
}

static int64_t qcom_postdiv_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_divider*divider;
	if(!clock||!parent_rate||!wanted||!(divider=qcom_postdiv_current(clock,NULL))||!divider->divisor)return -EINVAL;
	if(wanted>UINT64_MAX/divider->divisor||wanted>INT64_MAX)return -ERANGE;
	*parent_rate=wanted*divider->divisor;
	return (int64_t)wanted;
}

static int qcom_postdiv_set_rate(clk_hw*hw,uint64_t wanted,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_clock_desc*desc;
	const qcom_gcc_profile*profile;
	const qcom_gcc_divider*best=NULL;
	uint64_t best_error=UINT64_MAX;
	unsigned end;
	if(unlikely(!clock||!clock->owner||(desc=clock->desc)==NULL||!wanted))return EINVAL;
	profile=clock->owner->profile;
	end=(unsigned)desc->rate_start+desc->rate_count;
	if(end>profile->num_dividers)return ERANGE;
	for(unsigned index=desc->rate_start;index<end;index++){
		const qcom_gcc_divider*divider=&profile->dividers[index];
		uint64_t output,error;
		if(!divider->divisor)continue;
		output=parent_rate/divider->divisor;
		error=output>wanted?output-wanted:wanted-output;
		if(error<best_error)best=divider,best_error=error;
	}
	if(!best)return ENOTSUP;
	return qcom_gcc_update(clock->owner,desc->bank,desc->reg,qcom_mask(desc->width)<<desc->shift,(uint32_t)best->value<<desc->shift);
}

static unsigned int qcom_single_parent_get(clk_hw *hw)
{
	(void)qcom_parent_resolve(qcom_clock(hw), 0);
	return 0;
}

/*
 * The classic clk_pll used by older SoCs keeps no alpha value: the output is
 * parent * (L + M / N), with the lock bit described by the descriptor's
 * shift. Rates are programmed by the bootloader and are not changed here.
 */
#define QCOM_PLL_LN_L_MASK  0x3ffU
#define QCOM_PLL_LN_MN_MASK 0x7ffffU

static int qcom_pll_ln_is_enabled(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint32_t mode;
	int r;
	if(unlikely(!clock||!clock->owner||!clock->desc))return EINVAL;
	if((r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg,&mode))!=0)return r;
	return !!(mode&QCOM_PLL_OUTCTRL);
}

static int qcom_pll_ln_enable(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_clock_desc*desc;
	uint32_t mask,mode;
	int r;
	if(unlikely(!clock||!clock->owner||(desc=clock->desc)==NULL))return EINVAL;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg,&mode))!=0)return r;
	mask=QCOM_PLL_OUTCTRL|QCOM_PLL_RESET_N|QCOM_PLL_BYPASSNL;
	if((mode&mask)==mask||(mode&QCOM_PLL_VOTE_FSM_ENA))return 0;
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_BYPASSNL,QCOM_PLL_BYPASSNL))!=0)return r;
	usleep(10);
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_RESET_N,QCOM_PLL_RESET_N))!=0)return r;
	usleep(50);
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,QCOM_PLL_OUTCTRL,QCOM_PLL_OUTCTRL))!=0)return r;
	clock->handoff_hold=false;
	return 0;
}

static void qcom_pll_ln_disable(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_clock_desc*desc;
	uint32_t mask,mode;
	if(!clock||!clock->owner||(desc=clock->desc)==NULL)return;
	if((desc->flags&QCOM_CLK_NO_DISABLE))return;
	/* Keep a boot PLL running until a consumer owns it. */
	if(clock->handoff_hold)return;
	if(qcom_gcc_read(clock->owner,desc->bank,desc->reg,&mode)!=0)return;
	if(mode&QCOM_PLL_VOTE_FSM_ENA)return;
	mask=QCOM_PLL_OUTCTRL|QCOM_PLL_RESET_N|QCOM_PLL_BYPASSNL;
	if(qcom_gcc_update(clock->owner,desc->bank,desc->reg,mask,0)!=0)
		dev_warn(clock->owner->dev,"%s failed to disable PLL",desc->name);
}

static uint64_t qcom_pll_ln_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_clock_desc*desc;
	uint32_t l,m,n;
	uint64_t rate;
	if(!clock||!clock->owner||(desc=clock->desc)==NULL)return 0;
	if(!parent_rate)parent_rate=QCOM_PLL_PARENT_RATE;
	if(qcom_gcc_read(clock->owner,desc->bank,desc->reg+0x04U,&l)!=0)return 0;
	if(qcom_gcc_read(clock->owner,desc->bank,desc->reg+0x08U,&m)!=0)return 0;
	if(qcom_gcc_read(clock->owner,desc->bank,desc->reg+0x0cU,&n)!=0)return 0;
	l&=QCOM_PLL_LN_L_MASK;
	m&=QCOM_PLL_LN_MN_MASK;
	n&=QCOM_PLL_LN_MN_MASK;
	rate=parent_rate*l;
	if(n)rate+=parent_rate*m/n;
	return rate;
}

static int64_t qcom_pll_ln_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*parent_rate){
	uint64_t current;
	(void)wanted;
	if(!parent_rate)return -EINVAL;
	if(!(current=qcom_pll_ln_recalc_rate(hw,*parent_rate)))return -ERANGE;
	return current>INT64_MAX?-ERANGE:(int64_t)current;
}

static int qcom_pll_ln_set_rate(clk_hw*hw,uint64_t wanted,uint64_t parent_rate){
	(void)hw;(void)wanted;(void)parent_rate;
	return ENOTSUP;
}

static const clk_ops qcom_firmware_ops = {
	.recalc_rate = qcom_parent_rate,
	.get_parent = qcom_single_parent_get,
};
static const clk_ops qcom_branch_ops={
	.get_parent = qcom_single_parent_get,
	.enable=qcom_branch_enable,
	.disable=qcom_branch_disable,
	.is_enabled=qcom_branch_is_enabled,
	.is_quiesced = qcom_branch_is_quiesced,
	.recalc_rate=qcom_parent_rate,
};
static int qcom_resolve_parent_hw(clk_hw *hw, unsigned int index, clk_hw **parent)
{
	return qcom_parent_get(qcom_clock(hw), index, parent);
}

static const clk_ops qcom_rcg_ops={
	.enable=qcom_rcg_enable,
	.disable=qcom_rcg_disable,
	.is_enabled=qcom_rcg_is_enabled,
	.recalc_rate=qcom_rcg_recalc_rate,
	.round_rate=qcom_rcg_round_rate,
	.set_rate=qcom_rcg_set_rate,
	.get_parent=qcom_rcg_get_parent,
	.set_parent=qcom_rcg_set_parent,
	.resolve_parent = qcom_resolve_parent_hw,
};
static const clk_ops qcom_rcg_gp_ops={
	.enable=qcom_rcg_enable,
	.disable=qcom_rcg_disable,
	.is_enabled=qcom_rcg_is_enabled,
	.recalc_rate=qcom_rcg_recalc_rate,
	.round_rate=qcom_gp_round_rate,
	.set_rate=qcom_gp_set_rate,
	.get_parent=qcom_rcg_get_parent,
	.set_parent=qcom_rcg_set_parent,
	.resolve_parent = qcom_resolve_parent_hw,
};
static const clk_ops qcom_rcg_byte_ops={
	.enable=qcom_rcg_enable,
	.disable=qcom_rcg_disable,
	.is_enabled=qcom_rcg_is_enabled,
	.recalc_rate=qcom_rcg_recalc_rate,
	.round_rate=qcom_byte_round_rate,
	.set_rate=qcom_byte_set_rate,
	.get_parent=qcom_rcg_get_parent,
	.set_parent=qcom_rcg_set_parent,
	.resolve_parent = qcom_resolve_parent_hw,
};
static const clk_ops qcom_rcg_pixel_ops={
	.enable=qcom_rcg_enable,
	.disable=qcom_rcg_disable,
	.is_enabled=qcom_rcg_is_enabled,
	.recalc_rate=qcom_rcg_recalc_rate,
	.round_rate=qcom_pixel_round_rate,
	.set_rate=qcom_pixel_set_rate,
	.get_parent=qcom_rcg_get_parent,
	.set_parent=qcom_rcg_set_parent,
	.resolve_parent = qcom_resolve_parent_hw,
};
static const clk_ops qcom_rcg_dp_ops={
	.enable=qcom_rcg_enable,
	.disable=qcom_rcg_disable,
	.is_enabled=qcom_rcg_is_enabled,
	.recalc_rate=qcom_rcg_recalc_rate,
	.round_rate=qcom_dp_round_rate,
	.set_rate=qcom_dp_set_rate,
	.get_parent=qcom_rcg_get_parent,
	.set_parent=qcom_rcg_set_parent,
	.resolve_parent = qcom_resolve_parent_hw,
};
static const clk_ops qcom_div_ops={
	.get_parent = qcom_single_parent_get,
	.recalc_rate=qcom_div_recalc_rate,
	.round_rate=qcom_div_round_rate,
};
static const clk_ops qcom_div_programmable_ops={
	.get_parent = qcom_single_parent_get,
	.recalc_rate=qcom_div_recalc_rate,
	.round_rate=qcom_div_programmable_round_rate,
	.set_rate=qcom_div_set_rate,
};
static const clk_ops qcom_phy_mux_ops={
	.get_parent = qcom_single_parent_get,
	.enable=qcom_branch_enable,
	.disable=qcom_branch_disable,
	.is_enabled=qcom_branch_is_enabled,
	.recalc_rate=qcom_parent_rate,
};
static const clk_ops qcom_mux_ro_ops={
	.recalc_rate=qcom_parent_rate,
	.get_parent=qcom_mux_get_parent,
};
static const clk_ops qcom_mux_ops={
	.recalc_rate=qcom_parent_rate,
	.round_rate=qcom_mux_round_rate,
	.set_rate=qcom_mux_set_rate,
	.get_parent=qcom_mux_get_parent,
	.set_parent=qcom_mux_set_parent,
	.resolve_parent = qcom_resolve_parent_hw,
};
static const clk_ops qcom_fixed_div_ops={
	.get_parent = qcom_single_parent_get,
	.recalc_rate=qcom_fixed_div_recalc_rate,
	.round_rate=qcom_fixed_div_round_rate,
};
static const clk_ops qcom_pll_ops={
	.get_parent = qcom_single_parent_get,
	.prepare=qcom_pll_prepare,
	.enable=qcom_pll_enable,
	.disable=qcom_pll_disable,
	.is_enabled=qcom_pll_is_enabled,
	.recalc_rate=qcom_pll_recalc_rate,
	.round_rate=qcom_pll_round_rate,
	.set_rate=qcom_pll_set_rate,
};
static const clk_ops qcom_postdiv_ops={
	.get_parent = qcom_single_parent_get,
	.recalc_rate=qcom_postdiv_recalc_rate,
	.round_rate=qcom_postdiv_round_rate,
	.set_rate=qcom_postdiv_set_rate,
};
static const clk_ops qcom_pll_ln_ops={
	.get_parent = qcom_single_parent_get,
	.enable=qcom_pll_ln_enable,
	.disable=qcom_pll_ln_disable,
	.is_enabled=qcom_pll_ln_is_enabled,
	.recalc_rate=qcom_pll_ln_recalc_rate,
	.round_rate=qcom_pll_ln_round_rate,
	.set_rate=qcom_pll_ln_set_rate,
};

const clk_ops*qcom_clock_ops(uint8_t type){
	switch(type){
		case QCOM_CLK_BRANCH:return &qcom_branch_ops;
		case QCOM_CLK_RCG2:return &qcom_rcg_ops;
		case QCOM_CLK_RCG2_GP:return &qcom_rcg_gp_ops;
		case QCOM_CLK_RCG2_BYTE:return &qcom_rcg_byte_ops;
		case QCOM_CLK_RCG2_PIXEL:return &qcom_rcg_pixel_ops;
		case QCOM_CLK_RCG2_DP:return &qcom_rcg_dp_ops;
		case QCOM_CLK_DIV_RO:return &qcom_div_ops;
		case QCOM_CLK_DIV:return &qcom_div_programmable_ops;
		case QCOM_CLK_PHY_MUX:return &qcom_phy_mux_ops;
		case QCOM_CLK_MUX_RO:return &qcom_mux_ro_ops;
		case QCOM_CLK_MUX:return &qcom_mux_ops;
		case QCOM_CLK_FIXED_DIV:return &qcom_fixed_div_ops;
		case QCOM_CLK_PLL:return &qcom_pll_ops;
		case QCOM_CLK_PLL_POSTDIV:return &qcom_postdiv_ops;
		case QCOM_CLK_PLL_LN:return &qcom_pll_ln_ops;
		default:return &qcom_firmware_ops;
	}
}
