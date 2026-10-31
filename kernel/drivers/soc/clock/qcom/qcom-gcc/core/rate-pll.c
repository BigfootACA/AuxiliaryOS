#define TAG "qcom-gcc-rate-pll"
#include"qcom-gcc-private.h"

static bool qcom_best_ratio(uint64_t wanted,uint64_t parent,uint32_t max_m,uint32_t max_n,uint32_t*m,uint32_t*n){
	uint64_t best_error=UINT64_MAX;
	uint32_t best_m=0,best_n=0;
	if(!wanted||!parent||!max_m||!max_n||!m||!n)return false;
	for(uint32_t divisor=1;divisor<=max_n;divisor++){
		uint64_t scaled,remainder,actual,error;
		uint64_t multiplier;
		if(wanted>UINT64_MAX/divisor)break;
		scaled=wanted*divisor;
		multiplier=scaled/parent;
		remainder=scaled%parent;
		if(remainder>=parent-remainder)multiplier++;
		if(!multiplier||multiplier>max_m)continue;
		actual=parent*multiplier/divisor;
		error=qcom_rate_error(actual,wanted);
		if(error<best_error){
			best_error=error,best_m=(uint32_t)multiplier,best_n=divisor;
			if(!error)break;
		}
	}
	if(!best_m)return false;
	*m=best_m,*n=best_n;
	return true;
}

static int qcom_dp_parameters(qcom_gcc_clock*clock,uint64_t parent_rate,uint64_t wanted,uint32_t*m,uint32_t*n,uint64_t*actual){
	uint32_t limit;
	if(!clock||!parent_rate||!wanted||wanted>parent_rate||!m||!n||!actual)return EINVAL;
	limit=MIN(qcom_mask(clock->desc->shift),(uint32_t)UINT16_MAX);
	if(!qcom_best_ratio(wanted,parent_rate,limit,limit,m,n))return ERANGE;
	*actual=parent_rate*(*m)/(*n);
	return 0;
}

int64_t qcom_dp_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint64_t source,actual;
	uint32_t m,n;
	if(unlikely(!clock||!parent_rate))return -EINVAL;
	source=qcom_hw_get_rate(qcom_rcg_current_parent(hw));
	if(!source)source=*parent_rate;
	if(qcom_dp_parameters(clock,source,wanted,&m,&n,&actual)!=0||actual>INT64_MAX)return -ERANGE;
	*parent_rate=source;
	return (int64_t)actual;
}

int qcom_dp_set_rate(clk_hw*hw,uint64_t wanted,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint64_t actual;
	uint32_t m,n,hid;
	int r;
	if(unlikely(!clock))return EINVAL;
	if(!parent_rate)parent_rate=qcom_hw_get_rate(qcom_rcg_current_parent(hw));
	if((r=qcom_dp_parameters(clock,parent_rate,wanted,&m,&n,&actual))!=0)return r;
	if((r=qcom_rcg_current_hid(clock,&hid))!=0)return r;
	if(m==n)m=n=0;
	return qcom_rcg_configure(clock,false,0,hid,m,n,actual);
}

static int qcom_gp_parameters(
	qcom_gcc_clock*clock,uint64_t parent_rate,uint64_t wanted,uint32_t*hid,uint32_t*m,uint32_t*n,uint64_t*actual
){
	uint64_t best_error=UINT64_MAX,best_actual=0;
	uint32_t best_hid=0,best_m=0,best_n=0;
	uint32_t mnd_max,n_max,prediv_max;
	if(!clock||!parent_rate||!wanted||!hid||!m||!n||!actual)return EINVAL;
	mnd_max=MIN(qcom_mask(clock->desc->shift),(uint32_t)UINT16_MAX);
	n_max=(mnd_max+1U)/2U;
	prediv_max=qcom_mask(clock->desc->width)/2U;
	if(!n_max||!prediv_max)return ERANGE;
	for(uint32_t prediv=1;prediv<=prediv_max;prediv++){
		uint64_t scaled,rate,error;
		uint32_t candidate_m,candidate_n;
		if(wanted>UINT64_MAX/prediv)break;
		scaled=wanted*prediv;
		if(scaled>parent_rate)continue;
		if(!qcom_best_ratio(scaled,parent_rate,mnd_max,n_max,&candidate_m,&candidate_n))continue;
		rate=parent_rate*candidate_m/candidate_n/prediv;
		error=qcom_rate_error(rate,wanted);
		if(error<best_error){
			best_error=error,best_actual=rate,best_hid=prediv*2U-1U;
			best_m=candidate_m,best_n=candidate_n;
			if(!error)break;
		}
	}
	if(!best_m)return ERANGE;
	*hid=best_hid,*m=best_m,*n=best_n,*actual=best_actual;
	return 0;
}

int64_t qcom_gp_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint64_t source,actual;
	uint32_t hid,m,n;
	if(unlikely(!clock||!parent_rate))return -EINVAL;
	source=qcom_hw_get_rate(qcom_rcg_current_parent(hw));
	if(!source)source=*parent_rate;
	if(qcom_gp_parameters(clock,source,wanted,&hid,&m,&n,&actual)!=0||actual>INT64_MAX)return -ERANGE;
	*parent_rate=source;
	return (int64_t)actual;
}

int qcom_gp_set_rate(clk_hw*hw,uint64_t wanted,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint64_t actual;
	uint32_t hid,m,n;
	int r;
	if(unlikely(!clock))return EINVAL;
	if(!parent_rate)parent_rate=qcom_hw_get_rate(qcom_rcg_current_parent(hw));
	if((r=qcom_gp_parameters(clock,parent_rate,wanted,&hid,&m,&n,&actual))!=0)return r;
	return qcom_rcg_configure(clock,false,0,hid,m,n,actual);
}

uint64_t qcom_div_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint32_t value,divisor;
	if(!clock||!clock->owner||!clock->desc)return 0;
	if(qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg,&value)!=0)return 0;
	divisor=((value>>clock->desc->shift)&qcom_mask(clock->desc->width))+1U;
	return divisor?parent_rate/divisor:0;
}

int64_t qcom_div_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint32_t value,divisor;
	if(!clock||!clock->owner||!clock->desc||!parent_rate)return -EINVAL;
	int r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg,&value);
	if(r)return -r;
	divisor=((value>>clock->desc->shift)&qcom_mask(clock->desc->width))+1U;
	if(!(hw->flags&CLK_SET_RATE_PARENT))return *parent_rate/divisor>INT64_MAX?-ERANGE:(int64_t)(*parent_rate/divisor);
	if(wanted>UINT64_MAX/divisor)return -ERANGE;
	/*
	 * As Linux divider_ro_determine_rate(): the fixed divisor passes the
	 * request up, and the parent (a DFS RCG for QUP serial engines) decides
	 * which rate it can actually make.
	 */
	{
		clk_hw*parent=NULL;
		uint64_t source,rounded;
		if(qcom_parent_get(clock,0,&parent)==0&&parent){
			if((r=qcom_hw_round_rate(parent,wanted*divisor,&source))!=0)return -r;
			rounded=(source+divisor-1U)/divisor;
			*parent_rate=source;
			return rounded>INT64_MAX?-ERANGE:(int64_t)rounded;
		}
	}
	*parent_rate=wanted*divisor;
	return wanted>INT64_MAX?-ERANGE:(int64_t)wanted;
}

static int qcom_div_best(uint64_t parent_rate,uint64_t wanted,uint8_t width,uint32_t*best_divisor,uint64_t*best_rate){
	uint64_t maximum,quotient,candidates[2],error,best_error=UINT64_MAX;
	if(!parent_rate||!wanted||!width||width>31U||!best_divisor||!best_rate)return EINVAL;
	maximum=(uint64_t)qcom_mask(width)+1U;
	quotient=parent_rate/wanted;
	candidates[0]=MAX(1ULL,MIN(quotient,maximum));
	candidates[1]=MAX(1ULL,MIN(quotient+1U,maximum));
	*best_divisor=0,*best_rate=0;
	for(unsigned index=0;index<ARRAY_SIZE(candidates);index++){
		uint64_t divisor=candidates[index],rate=parent_rate/divisor;
		error=qcom_rate_error(rate,wanted);
		if(error<best_error){
			best_error=error,*best_divisor=(uint32_t)divisor,*best_rate=rate;
		}
	}
	return *best_divisor?0:ERANGE;
}

int64_t qcom_div_programmable_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint64_t rounded;
	uint32_t divisor;
	if(!clock||!clock->desc||!parent_rate||qcom_div_best(*parent_rate,wanted,clock->desc->width,&divisor,&rounded)!=0||rounded>INT64_MAX)return -ERANGE;
	return (int64_t)rounded;
}

int qcom_div_set_rate(clk_hw*hw,uint64_t wanted,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint64_t rounded;
	uint32_t divisor;
	int r;
	if(!clock||!clock->owner||!clock->desc)return EINVAL;
	if((r=qcom_div_best(parent_rate,wanted,clock->desc->width,&divisor,&rounded))!=0)return r;
	(void)rounded;
	return qcom_gcc_update(
		clock->owner,clock->desc->bank,clock->desc->reg,
		qcom_mask(clock->desc->width)<<clock->desc->shift,(divisor-1U)<<clock->desc->shift
	);
}

unsigned qcom_mux_get_parent(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_parent_desc*parent;
	uint32_t value,selector;
	if(!clock||!clock->owner||!clock->desc||qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg,&value)!=0)return 0;
	selector=(value>>clock->desc->shift)&qcom_mask(clock->desc->width);
	for(unsigned index=0;index<clock->desc->parent_count;index++){
		parent=qcom_parent_desc(clock,index);
		if(parent&&parent->config==selector){
			(void)qcom_parent_resolve(clock,index);
			return index;
		}
	}
	return 0;
}

int qcom_mux_set_parent(clk_hw*hw,unsigned index){
	qcom_gcc_clock*clock=qcom_clock(hw);
	const qcom_gcc_parent_desc*parent;
	uint32_t mask;
	if(!clock||!clock->owner||!clock->desc||!(parent=qcom_parent_desc(clock,index)))return EINVAL;
	mask=qcom_mask(clock->desc->width)<<clock->desc->shift;
	return qcom_gcc_update(clock->owner,clock->desc->bank,clock->desc->reg,mask,(uint32_t)parent->config<<clock->desc->shift);
}

static int qcom_mux_best(qcom_gcc_clock*clock,uint64_t wanted,unsigned*best_index,clk_hw**best_parent,uint64_t*best_rate){
	uint64_t best_error=UINT64_MAX;
	if(!clock||!clock->desc||!best_index||!best_parent||!best_rate)return EINVAL;
	*best_parent=NULL,*best_rate=0;
	for(unsigned index=0;index<clock->desc->parent_count;index++){
		clk_hw*parent=qcom_parent_resolve(clock,index);
		uint64_t rate,error;
		if(!parent||!(rate=qcom_hw_get_rate(parent)))continue;
		error=qcom_rate_error(rate,wanted);
		if(error<best_error){
			best_error=error,*best_index=index,*best_parent=parent,*best_rate=rate;
		}
	}
	return *best_parent?0:ENODEV;
}

int64_t qcom_mux_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	clk_hw*parent;
	uint64_t rate;
	unsigned index;
	if(!parent_rate||qcom_mux_best(clock,wanted,&index,&parent,&rate)!=0||rate>INT64_MAX)return -ENOTSUP;
	*parent_rate=rate;
	return (int64_t)rate;
}

int qcom_mux_set_rate(clk_hw*hw,uint64_t wanted,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	clk_hw*parent;
	uint64_t rate;
	unsigned index;
	clk self={.hw=hw};
	(void)parent_rate;
	if(qcom_mux_best(clock,wanted,&index,&parent,&rate)!=0)return ENODEV;
	(void)index,(void)rate;
	return clk_set_parent(&self,parent);
}

uint64_t qcom_fixed_div_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	return clock&&clock->desc&&clock->desc->mask?parent_rate/clock->desc->mask:0;
}

int64_t qcom_fixed_div_round_rate(clk_hw*hw,uint64_t wanted,uint64_t*parent_rate){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint32_t divisor;
	if(!clock||!clock->desc||!parent_rate||!(divisor=clock->desc->mask))return -EINVAL;
	if(wanted>UINT64_MAX/divisor||wanted>INT64_MAX)return -ERANGE;
	*parent_rate=wanted*divisor;
	return (int64_t)wanted;
}

static const qcom_pll_layout qcom_pll_layouts[]={
	[QCOM_PLL_TYPE_FABIA]={
		0x04,0x38,0x0c,0x10,0x00,0x14,0x18,0x00,0x00,
		0x1c,0x20,0x00,0x00,0x00,0x24,0x2c,
	},
	[QCOM_PLL_TYPE_LUCID]={
		0x04,0x40,0x0c,0x10,0x14,0x18,0x1c,0x20,0x00,
		0x24,0x28,0x2c,0x00,0x00,0x30,0x38,
	},
	[QCOM_PLL_TYPE_ZONDA]={
		0x04,0x08,0x0c,0x00,0x00,0x10,0x14,0x18,0x00,
		0x1c,0x20,0x24,0x00,0x00,0x38,0x28,
	},
	[QCOM_PLL_TYPE_TAYCAN_ELU]={
		0x10,0x14,0x18,0x1c,0x00,0x20,0x24,0x28,0x00,
		0x2c,0x30,0x00,0x00,0x00,0x0c,0x04,
	},
	[QCOM_PLL_TYPE_PONGO_ELU]={
		0x10,0x00,0x14,0x18,0x00,0x1c,0x20,0x24,0x28,
		0x2c,0x30,0x34,0x38,0x3c,0x0c,0x04,
	},
	[QCOM_PLL_TYPE_LUCID_5LPE]={
		0x04,0x40,0x0c,0x10,0x14,0x18,0x1c,0x20,0x00,
		0x24,0x28,0x2c,0x00,0x00,0x30,0x38,
	},
	[QCOM_PLL_TYPE_RIVIAN_ELU]={
		0x10,0x00,0x14,0x18,0x00,0x1c,0x20,0x24,0x28,
		0x2c,0x30,0x00,0x00,0x00,0x0c,0x04,
	},
	[QCOM_PLL_TYPE_LUCID_OLE]={
		0x10,0x14,0x18,0x1c,0x00,0x20,0x24,0x28,0x00,
		0x2c,0x30,0x34,0x38,0x00,0x0c,0x04,
	},
	[QCOM_PLL_TYPE_DEFAULT]={
		0x04,0x08,0x10,0x14,0x00,0x18,0x00,0x00,0x00,
		0x1c,0x20,0x00,0x00,0x00,0x24,0x00,
	},
};

const qcom_pll_layout*qcom_pll_layout_for(uint8_t type){
	return type>0&&type<ARRAY_SIZE(qcom_pll_layouts)?&qcom_pll_layouts[type]:NULL;
}

bool qcom_pll_has_opmode(const qcom_pll_layout*layout){
	return layout&&layout->opmode;
}

int qcom_pll_wait(qcom_gcc_clock*clock,uint32_t mask,bool set){
	uint32_t value;
	int r;
	if(unlikely(!clock||!clock->owner||!clock->desc||!mask))return EINVAL;
	for(unsigned timeout=0;timeout<1500U;timeout++){
		if((r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg,&value))!=0)return r;
		if(set?(value&mask)==mask:!(value&mask))return 0;
		usleep(1);
	}
	return ETIMEDOUT;
}

uint32_t qcom_pll_output_mask(const qcom_gcc_clock_desc*desc){
	if(!desc)return 0;
	if(desc->shift==QCOM_PLL_TYPE_ZONDA)return 0xfU;
	if(desc->shift==QCOM_PLL_TYPE_PONGO_ELU)return 0x3U;
	return 0x7U;
}

int qcom_pll_lock_mask(qcom_gcc_clock*clock,uint32_t*mask){
	const qcom_pll_layout*layout;
	uint32_t test;
	int r;
	if(unlikely(!clock||!clock->desc||!mask||!(layout=qcom_pll_layout_for(clock->desc->shift))))return EINVAL;
	*mask=QCOM_PLL_LOCK_DET;
	if(clock->desc->shift!=3U)return 0;
	if((r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg+layout->test,&test))!=0)return r;
	if(test&BIT(16))*mask=QCOM_PLL_ACK_LATCH;
	return 0;
}

int qcom_pll_vote(qcom_gcc_clock*clock,bool enable){
	const qcom_gcc_clock_desc*desc;
	int cleanup,r;
	if(unlikely(!clock||!clock->owner||(desc=clock->desc)==NULL||!desc->vote_reg||!desc->mask))return ENOTSUP;
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->vote_reg,desc->mask,enable?desc->mask:0))!=0)return r;
	if(!enable)return 0;
	if((r=qcom_pll_wait(clock,QCOM_PLL_ACTIVE_FLAG,enable))==0)return 0;
	cleanup=qcom_gcc_update(clock->owner,desc->bank,desc->vote_reg,desc->mask,0);
	if(cleanup)dev_warn(clock->owner->dev,"%s failed to restore PLL vote: %s",desc->name,strerror(cleanup));
	return r;
}

uint32_t qcom_pll_user_vote_bit(const qcom_gcc_clock_desc*desc){
	if(!desc)return 0;
	if(desc->shift==QCOM_PLL_TYPE_TAYCAN_ELU)return QCOM_PLL_TAYCAN_VOTE_RUN;
	if(desc->shift==QCOM_PLL_TYPE_LUCID_OLE)return QCOM_PLL_LUCID_VOTE_RUN;
	if(desc->shift==QCOM_PLL_TYPE_LUCID_5LPE)return QCOM_PLL_5LPE_VOTE_RUN;
	return 0;
}

int qcom_pll_user_vote(qcom_gcc_clock*clock,bool enable){
	const qcom_gcc_clock_desc*desc;
	int cleanup,r;
	if(unlikely(!clock||!clock->owner||(desc=clock->desc)==NULL||!desc->vote_reg||!desc->mask))return ENOTSUP;
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->vote_reg,desc->mask,enable?desc->mask:0))!=0||!enable)return r;
	if((r=qcom_pll_wait(clock,QCOM_PLL_LOCK_DET,true))==0)return 0;
	cleanup=qcom_gcc_update(clock->owner,desc->bank,desc->vote_reg,desc->mask,0);
	if(cleanup)dev_warn(clock->owner->dev,"%s failed to restore PLL vote: %s",desc->name,strerror(cleanup));
	return r;
}

int qcom_pll_restore(qcom_gcc_clock*clock,uint32_t mode,uint32_t opmode,uint32_t user){
	const qcom_gcc_clock_desc*desc=clock->desc;
	const qcom_pll_layout*layout=qcom_pll_layout_for(desc->shift);
	uint32_t control=QCOM_PLL_OUTCTRL|QCOM_PLL_BYPASSNL|QCOM_PLL_RESET_N;
	int first=0,r;
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg+layout->user,qcom_pll_output_mask(desc),user))!=0)first=r;
	if(qcom_pll_has_opmode(layout)&&
	   (r=qcom_gcc_write(clock->owner,desc->bank,desc->reg+layout->opmode,opmode))!=0&&!first)first=r;
	if((r=qcom_gcc_update(clock->owner,desc->bank,desc->reg,control,mode))!=0&&!first)first=r;
	return first;
}
