#define TAG "qcom-gcc-rcg-pixel"
#include"qcom-gcc-private.h"

unsigned qcom_rcg_get_parent(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_parent_desc*parent;
	uint32_t cfg,selector;
	if (!clock || !clock->owner || !clock->desc)
		return UINT_MAX;
	if(qcom_rcg_unclaimed(clock))
		return UINT_MAX;
	if(qcom_rcg_shared(clock)&&clock->parked&&clock->parked_valid)
		cfg=clock->parked_cfg;
	else if (qcom_gcc_read(clock->owner, clock->desc->bank,
			       clock->desc->reg + QCOM_RCG_CFG_REG, &cfg) != 0)
		return UINT_MAX;
	selector=(cfg&QCOM_RCG_CFG_SRC_SEL_MASK)>>8;
	for(unsigned index=0;index<clock->desc->parent_count;index++){
		parent=qcom_parent_desc(clock,index);
		if(parent&&parent->config==selector){
			(void)qcom_parent_resolve(clock,index);
			return index;
		}
	}
	return UINT_MAX;
}

int qcom_rcg_set_parent(clk_hw*hw,unsigned index){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_clock_desc*desc;
	const qcom_gcc_parent_desc*parent;
	qcom_gcc_data*data;
	uint32_t cfg;
	bool shared;
	int r;
	if(unlikely(!clock||(data=clock->owner)==NULL||(desc=clock->desc)==NULL||!(parent=qcom_parent_desc(clock,index))))return EINVAL;
	if(clock->dfs_enabled)return ENOTSUP;
	shared=qcom_rcg_shared(clock);
	if(shared&&clock->parked&&clock->parked_valid)cfg=clock->parked_cfg;
	else if((r=qcom_gcc_read(data,desc->bank,desc->reg+QCOM_RCG_CFG_REG,&cfg)))return r;
	cfg&=~QCOM_RCG_CFG_SRC_SEL_MASK;
	cfg|=(uint32_t)parent->config<<8;
	if(shared&&clock->parked){
		clock->parked_cfg=cfg;
		r=0;
	}else r=qcom_rcg_commit_cfg(clock,cfg,shared);
	if(r)return r;
	if(shared){
		clock->parked_cfg=cfg;
		clock->parked_valid=true;
	}
	clock->software_cfg_ready=true;
	clock->cached_rate=0;
	(void)qcom_parent_resolve(clock,index);
	return 0;
}

static int qcom_rcg_rate_from_cfg(qcom_gcc_clock*clock,uint64_t parent_rate,uint32_t cfg,uint32_t m,uint32_t n,uint64_t*result){
	uint32_t hid;
	uint64_t rate;
	if(unlikely(!clock||!clock->desc||!result))return EINVAL;
	rate=parent_rate;
	hid=cfg&qcom_mask(clock->desc->width);
	if(hid){
		if(rate>UINT64_MAX/2U)return ERANGE;
		rate=rate*2U/(hid+1U);
	}
	if((cfg&QCOM_RCG_CFG_MODE_MASK)&&n){
		if(!m)return ERANGE;
		if(rate>UINT64_MAX/m)return ERANGE;
		rate=rate*m/n;
	}
	*result=rate;
	return 0;
}

static int qcom_rcg_dfs_read(qcom_gcc_clock*clock,unsigned level,uint64_t*result){
	const qcom_gcc_clock_desc*desc;
	const qcom_gcc_parent_desc*parent;
	clk_hw*parent_hw=NULL;
	clk handle;
	uint32_t cfg,m=0,n=0,mask,selector;
	uint64_t parent_rate;
	int r;
	if(unlikely(!clock||(desc=clock->desc)==NULL||!result||level>=QCOM_RCG_DFS_LEVELS))return EINVAL;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+QCOM_RCG_DFS_CFG_OFFSET(level),&cfg)))return r;
	selector=(cfg&QCOM_RCG_CFG_SRC_SEL_MASK)>>8;
	for(unsigned index=0;index<desc->parent_count;index++){
		parent=qcom_parent_desc(clock,index);
		if(parent&&parent->config==selector){
			parent_hw=qcom_parent_resolve(clock,index);
			break;
		}
	}
	if(!parent_hw)return ENODEV;
	handle=(clk){.hw=parent_hw};
	if(!(parent_rate=clk_get_rate(&handle)))return ERANGE;
	if((cfg&QCOM_RCG_CFG_MODE_MASK)&&desc->shift){
		mask=qcom_mask(desc->shift);
		if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+QCOM_RCG_DFS_M_OFFSET(level),&m)))return r;
		if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+QCOM_RCG_DFS_N_OFFSET(level),&n)))return r;
		m&=mask;
		n=(~n&mask)+m;
	}
	return qcom_rcg_rate_from_cfg(clock,parent_rate,cfg,m,n,result);
}

static int qcom_rcg_dfs_rate(qcom_gcc_clock*clock,unsigned level,uint64_t*result){
	int r;
	if(unlikely(!clock||!result||level>=QCOM_RCG_DFS_LEVELS))return EINVAL;
	if(clock->dfs_rates[level]){
		*result=clock->dfs_rates[level];
		return 0;
	}
	if(!(r=qcom_rcg_dfs_read(clock,level,result)))clock->dfs_rates[level]=*result;
	return r;
}

uint64_t qcom_rcg_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_clock_desc*desc;
	const qcom_gcc_profile*profile;
	uint32_t cfg,m=0,n=0,mnd_mask,hid_mask;
	uint64_t rate;
	unsigned end;
	if(!clock||!clock->owner||(desc=clock->desc)==NULL)return 0;
	if(clock->dfs_enabled){
		uint32_t command;
		unsigned level;
		if(clock->cached_rate)return clock->cached_rate;
		if(qcom_gcc_read(clock->owner,desc->bank,desc->reg+QCOM_RCG_DFS_CMD_OFFSET,&command)!=0)return 0;
		level=(command&QCOM_RCG_DFS_LEVEL_MASK)>>QCOM_RCG_DFS_LEVEL_SHIFT;
		return qcom_rcg_dfs_rate(clock,level,&rate)==0?rate:0;
	}
	profile=clock->owner->profile;
	end=(unsigned)desc->rate_start+desc->rate_count;
	if(end>profile->num_rates)return 0;
	if(qcom_rcg_unclaimed(clock))return 0;
	if(qcom_rcg_shared(clock)&&clock->parked&&clock->parked_valid)
		cfg=clock->parked_cfg;
	else if(qcom_gcc_read(clock->owner,desc->bank,desc->reg+QCOM_RCG_CFG_REG,&cfg)!=0)return 0;
	hid_mask=qcom_mask(desc->width);
	mnd_mask=qcom_mask(desc->shift);
	if(desc->shift){
		if(qcom_gcc_read(clock->owner,desc->bank,desc->reg+QCOM_RCG_M_REG,&m)!=0)return 0;
		if(qcom_gcc_read(clock->owner,desc->bank,desc->reg+QCOM_RCG_N_REG,&n)!=0)return 0;
		m&=mnd_mask;
		n=(~n&mnd_mask)+m;
	}
	if(parent_rate){
		return qcom_rcg_rate_from_cfg(clock,parent_rate,cfg,m,n,&rate)==0?
			rate:0;
	}
	for(unsigned index=desc->rate_start;index<end;index++){
		const qcom_gcc_rate*rate=&profile->rates[index];
		if(((cfg&QCOM_RCG_CFG_SRC_SEL_MASK)>>8)!=rate->source||(cfg&hid_mask)!=rate->hid)continue;
		if(rate->n&&(m!=rate->m||n!=rate->n))continue;
		clock->cached_rate=rate->rate;
		return rate->rate;
	}
	return clock->cached_rate;
}

int64_t qcom_rcg_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_rate*rate;
	uint64_t best=0,highest=0;
	if(unlikely(!clock||!clock->desc))return -EINVAL;
	if(clock->dfs_enabled){
		for(unsigned level=0;level<QCOM_RCG_DFS_LEVELS;level++){
			uint64_t candidate;
			if(qcom_rcg_dfs_rate(clock,level,&candidate)!=0||!candidate)continue;
			if(candidate>highest)highest=candidate;
			if(candidate>=wanted&&(!best||candidate<best))best=candidate;
		}
		best=best?:highest;
		return best&&best<=INT64_MAX?(int64_t)best:-ENOTSUP;
	}
	if(!(rate=qcom_rcg_find_rate(clock,wanted)))return -ENOTSUP;
	if(parent_rate&&(clock->desc->flags&QCOM_CLK_RATE_PARENT)){
		uint64_t target=rate->rate;
		if(rate->hid){
			target/=2U;
			if(target>UINT64_MAX/(rate->hid+1U))return -ERANGE;
			target*=rate->hid+1U;
		}
		if(rate->n){
			if(!rate->m||target>UINT64_MAX/rate->n)return -ERANGE;
			target=target*rate->n/rate->m;
		}
		*parent_rate=target;
	}
	return rate->rate;
}

int qcom_rcg_configure(qcom_gcc_clock*clock,bool change_parent,uint8_t source,uint32_t hid,uint32_t m,uint32_t n,uint64_t cached_rate){
	const qcom_gcc_clock_desc*desc;
	qcom_gcc_data*data;
	uint32_t cfg,mask,mnd_mask,d,n_minus_m;
	clk parent={0};
	bool forced=false,parked,shared;
	int clear,r;
	if(unlikely(!clock||!(data=clock->owner)||(desc=clock->desc)==NULL))
		return EINVAL;
	if(clock->dfs_enabled)return ENOTSUP;
	if(n&&(!m||m>n))return ERANGE;
	if(qcom_gcc_check_reg(data,desc->bank,desc->reg+QCOM_RCG_D_REG)!=0)return ERANGE;
	shared=qcom_rcg_shared(clock);
	parked=shared&&clock->parked;
	if(!parked){
		if((r=qcom_gcc_read(data,desc->bank,desc->reg+QCOM_RCG_CFG_REG,&cfg)))return r;
		if(!change_parent)source=(cfg&QCOM_RCG_CFG_SRC_SEL_MASK)>>8;
		if((r=qcom_rcg_hold_parent(clock,source,&parent)))return r;
	}
	if(shared&&!parked){
		if((r=qcom_rcg_force_enable(clock))!=0)goto out;
		forced=true;
	}
	spinlock_lock(&data->lock);
	cfg=parked&&clock->parked_valid?clock->parked_cfg:
		mmio_read32(data->banks[desc->bank].base+desc->reg+QCOM_RCG_CFG_REG);
	if(desc->shift&&n){
		mnd_mask=qcom_mask(desc->shift);
		mmio_write32(
			data->banks[desc->bank].base+desc->reg+QCOM_RCG_M_REG,
			(
				mmio_read32(data->banks[desc->bank].base+desc->reg+QCOM_RCG_M_REG)&~mnd_mask
			)|(m&mnd_mask)
		);
		mmio_write32(
			data->banks[desc->bank].base+desc->reg+QCOM_RCG_N_REG,
			(
				mmio_read32(data->banks[desc->bank].base+desc->reg+QCOM_RCG_N_REG)&~mnd_mask
			)|(~(n-m)&mnd_mask)
		);
		n_minus_m=(n-m)*2U;
		d=MAX(n,m);
		d=MIN(d,n_minus_m);
		mmio_write32(
			data->banks[desc->bank].base+desc->reg+QCOM_RCG_D_REG,
			(
				mmio_read32(data->banks[desc->bank].base+desc->reg+QCOM_RCG_D_REG)&~mnd_mask
			)|(~d&mnd_mask)
		);
	}
	mask=qcom_mask(desc->width)|QCOM_RCG_CFG_MODE_MASK|QCOM_RCG_CFG_HW_CLK_CTRL;
	if(change_parent)mask|=QCOM_RCG_CFG_SRC_SEL_MASK;
	cfg&=~mask;
	cfg|=hid&qcom_mask(desc->width);
	if(change_parent)cfg|=(uint32_t)source<<8;
	if(desc->shift&&n&&m!=n)
		cfg|=QCOM_RCG_CFG_MODE_DUAL_EDGE;
	if(parked){
		clock->parked_cfg=cfg;
		clock->parked_valid=true;
	}else{
		mmio_write32(data->banks[desc->bank].base+desc->reg+QCOM_RCG_CFG_REG,cfg);
		mmio_write32(
			data->banks[desc->bank].base+desc->reg,
			mmio_read32(data->banks[desc->bank].base+desc->reg)|QCOM_RCG_CMD_UPDATE
		);
	}
	spinlock_unlock(&data->lock);
	r=parked?0:qcom_rcg_wait_update(clock);
	if(forced){
		clear=qcom_rcg_clear_force_enable(clock);
		if(!r)r=clear;
	}
	if(!r){
		clock->software_cfg_ready=true;
		clock->rate_requested=true;
		clock->cached_rate=(uint32_t)MIN(cached_rate,UINT32_MAX);
		if(shared){
			clock->parked_cfg=cfg;
			clock->parked_valid=true;
		}
	}
out:
	if(!parked)clk_disable_unprepare(&parent);
	return r;
}

static int qcom_rcg_source_parent(qcom_gcc_clock *clock, uint8_t source,
				  unsigned int *index, clk_hw **parent)
{
	const qcom_gcc_parent_desc *desc;
	unsigned int candidate;
	int r;

	if (!clock || !clock->desc || !index || !parent)
		return EINVAL;
	for (candidate = 0; candidate < clock->desc->parent_count; candidate++) {
		desc = qcom_parent_desc(clock, candidate);
		if (!desc || desc->config != source)
			continue;
		r = qcom_parent_get(clock, candidate, parent);
		if (r)
			return r;
		*index = candidate;
		return 0;
	}
	return ENOENT;
}

static int qcom_rcg_parent_target(const qcom_gcc_rate*rate,uint64_t*target){
	uint64_t result;
	if(unlikely(!rate||!target))return EINVAL;
	result=rate->rate;
	if(rate->hid){
		result/=2U;
		if(result>UINT64_MAX/(rate->hid+1U))return ERANGE;
		result*=rate->hid+1U;
	}
	if(rate->n){
		if(!rate->m||result>UINT64_MAX/rate->n)return ERANGE;
		result=result*rate->n/rate->m;
	}
	*target=result;
	return 0;
}

int qcom_rcg_set_rate(clk_hw*hw,uint64_t wanted,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_rate*rate;
	clk target_handle,handle={.hw=hw};
	clk_hw*target_parent;
	uint64_t desired=0,old_rate=0;
	unsigned target_index,old_index;
	bool parent_changed=false,rate_changed=false;
	int rollback,r;
	(void)parent_rate;
	if(unlikely(!clock||!clock->desc))return EINVAL;
	if(clock->dfs_enabled){
		for(unsigned level=0;level<QCOM_RCG_DFS_LEVELS;level++){
			uint64_t candidate;
			if(qcom_rcg_dfs_rate(clock,level,&candidate)!=0)continue;
			if(candidate!=wanted)continue;
			clock->cached_rate=(uint32_t)wanted;
			return 0;
		}
		return ENOTSUP;
	}
	if(!(rate=qcom_rcg_find_rate(clock,wanted)))return ENOTSUP;
	if((r=qcom_rcg_source_parent(clock,rate->source,&target_index,&target_parent)))return r;
	old_index=qcom_rcg_get_parent(hw);
	if(clock->desc->flags&QCOM_CLK_RATE_PARENT){
		if((r=qcom_rcg_parent_target(rate,&desired))!=0)return r;
		target_handle=(clk){.hw=target_parent};
		old_rate=clk_get_rate(&target_handle);
		/*
		 * A fixed PLL cannot follow the table rate exactly (its alpha value
		 * rounds), so as in Linux the divider is programmed from the rate
		 * the parent already runs at.
		 */
		if(old_rate!=desired){
			r=clk_set_rate(&target_handle,desired);
			if(r&&r!=ENOTSUP)return r;
			rate_changed=!r;
		}
	}
	if(target_index!=old_index){
		if((r=clk_set_parent(&handle,target_parent))!=0)goto restore_rate;
		parent_changed=true;
	}
	r=qcom_rcg_configure(clock,true,rate->source,rate->hid,rate->m,rate->n,rate->rate);
	if(!r)return 0;
	/* A root with no known source has none to go back to. */
	if(parent_changed&&old_index<clock->desc->parent_count){
		clk_hw*old_parent;
		rollback=qcom_parent_get(clock,old_index,&old_parent);
		if(!rollback)rollback=clk_set_parent(&handle,old_parent);
		if(rollback)r=rollback;
	}
restore_rate:
	if(rate_changed){
		rollback=clk_set_rate(&target_handle,old_rate);
		if(rollback)r=rollback;
	}
	return r;
}

clk_hw*qcom_rcg_current_parent(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	unsigned index;
	if(!clock||!clock->desc->parent_count)return NULL;
	index=qcom_rcg_get_parent(hw);
	return qcom_parent_resolve(clock,index);
}

uint64_t qcom_hw_get_rate(clk_hw*hw){
	clk handle={.hw=hw};
	if(hw)return clk_get_rate(&handle);
	return 0;
}

int qcom_hw_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*rounded){
	clk handle={.hw=hw};
	int64_t result;
	if(!hw||!rounded)return EINVAL;
	result=clk_round_rate(&handle,wanted);
	if(result<0)return (int)-result;
	*rounded=(uint64_t)result;
	return 0;
}

int qcom_rcg_current_hid(qcom_gcc_clock*clock,uint32_t*hid){
	uint32_t cfg;
	int r;
	if(!clock||!clock->desc||!hid)return EINVAL;
	if(qcom_rcg_shared(clock)&&clock->parked&&clock->parked_valid)
		cfg=clock->parked_cfg;
	else if((r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg+QCOM_RCG_CFG_REG,&cfg)))return r;
	*hid=cfg&qcom_mask(clock->desc->width);
	return 0;
}

static int qcom_byte_parameters(qcom_gcc_clock*clock,uint64_t parent_rate,uint64_t wanted,uint32_t*hid,uint64_t*actual){
	uint64_t twice,divisor;
	uint32_t mask;
	if(!clock||!wanted||!parent_rate||!hid||!actual||parent_rate>UINT64_MAX/2U)return EINVAL;
	twice=parent_rate*2U;
	divisor=twice/wanted+(twice%wanted!=0);
	if(!divisor)divisor=1;
	mask=qcom_mask(clock->desc->width);
	*hid=(uint32_t)MIN(divisor-1U,mask);
	*actual=*hid?twice/(*hid+1U):parent_rate;
	return 0;
}

int64_t qcom_byte_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	clk_hw*parent=qcom_rcg_current_parent(hw);
	uint64_t source=0,actual;
	uint32_t hid;
	if(unlikely(!clock||!parent_rate||!wanted))return -EINVAL;
	if(parent&&(qcom_hw_round_rate(parent,wanted,&source)!=0||!source))
		source=qcom_hw_get_rate(parent);
	if(!source)source=*parent_rate;
	if(qcom_byte_parameters(clock,source,wanted,&hid,&actual)!=0||actual>INT64_MAX)return -ERANGE;
	*parent_rate=source;
	return (int64_t)actual;
}

int qcom_byte_set_rate(clk_hw*hw,uint64_t wanted,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint64_t actual;
	uint32_t hid;
	int r;
	if(unlikely(!clock))return EINVAL;
	if(!parent_rate)parent_rate=qcom_hw_get_rate(qcom_rcg_current_parent(hw));
	if((r=qcom_byte_parameters(clock,parent_rate,wanted,&hid,&actual))!=0)
		return r;
	return qcom_rcg_configure(clock,false,0,hid,0,0,actual);
}

typedef struct qcom_pixel_fraction {
	uint8_t numerator;
	uint8_t denominator;
} qcom_pixel_fraction;

static const qcom_pixel_fraction qcom_pixel_fractions[]={
	{3,8},
	{2,9},
	{4,9},
	{1,1},
	{2,3},
	{16,35},
	{4,15},
};

uint64_t qcom_rate_error(uint64_t first,uint64_t second){
	return first>second?first-second:second-first;
}

int64_t qcom_pixel_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*parent_rate){
	clk_hw*parent=qcom_rcg_current_parent(hw);
	uint64_t target,rounded,actual;
	if(unlikely(!parent_rate||!wanted))return -EINVAL;
	for(unsigned index=0;index<ARRAY_SIZE(qcom_pixel_fractions);index++){
		const qcom_pixel_fraction*fraction=&qcom_pixel_fractions[index];
		if(wanted>UINT64_MAX/fraction->denominator)continue;
		target=wanted*fraction->denominator/fraction->numerator;
		rounded=target;
		if(parent&&qcom_hw_round_rate(parent,target,&rounded)!=0)continue;
		if(qcom_rate_error(rounded,target)>100000U)continue;
		actual=rounded*fraction->numerator/fraction->denominator;
		if(actual>INT64_MAX)return -ERANGE;
		*parent_rate=rounded;
		return (int64_t)actual;
	}
	return -EINVAL;
}

int qcom_pixel_set_rate(clk_hw*hw,uint64_t wanted,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint64_t target,actual;
	uint32_t hid;
	int r;
	if(unlikely(!clock||!wanted))return EINVAL;
	if(!parent_rate)parent_rate=qcom_hw_get_rate(qcom_rcg_current_parent(hw));
	if(!parent_rate)return EINVAL;
	if((r=qcom_rcg_current_hid(clock,&hid))!=0)return r;
	for(unsigned index=0;index<ARRAY_SIZE(qcom_pixel_fractions);index++){
		const qcom_pixel_fraction*fraction=&qcom_pixel_fractions[index];
		if(wanted>UINT64_MAX/fraction->denominator)continue;
		target=wanted*fraction->denominator/fraction->numerator;
		if(qcom_rate_error(parent_rate,target)>100000U)continue;
		actual=parent_rate*fraction->numerator/fraction->denominator;
		return qcom_rcg_configure(clock,false,0,hid,fraction->numerator,fraction->denominator,actual);
	}
	return EINVAL;
}
