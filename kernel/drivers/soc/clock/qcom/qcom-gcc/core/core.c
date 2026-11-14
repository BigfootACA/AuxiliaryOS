#define TAG "qcom-gcc"
#include"qcom-gcc-private.h"
#include<kernel/core/of.h>
#include <kernel/core/boot-trace.h>

const qcom_gcc_profile*qcom_gcc_find_profile(const qcom_gcc_profile_group*group,const char*compatible){
	if(unlikely(!group||!group->profiles||!compatible))return NULL;
	for(unsigned index=0;index<group->count;index++){
		const qcom_gcc_profile*profile=group->profiles[index];
		if(profile&&profile->compatible&&strcmp(profile->compatible,compatible)==0)return profile;
	}
	return NULL;
}

const qcom_gcc_profile*qcom_gcc_find_compatible_profile(const qcom_gcc_profile_group*group,const char*compatible){
	const char*profile_compatible=compatible;
	if(!compatible)return NULL;
	if(
		strcmp(compatible,"qcom,gcc-sdm845-v2")==0||
		strcmp(compatible,"qcom,gcc-sdm845-v2.1")==0
	)profile_compatible="qcom,gcc-sdm845";
	else if(
		strcmp(compatible,"qcom,dispcc-sdm845")==0||
		strcmp(compatible,"qcom,dispcc-sdm845-v2")==0
	)profile_compatible="qcom,sdm845-dispcc";
	else if(strcmp(compatible,"qcom,video_cc-sdm845-v2")==0)
		profile_compatible="qcom,sdm845-videocc";
	return qcom_gcc_find_profile(group,profile_compatible);
}

static int qcom_gcc_sdm845_downstream_clock_id(unsigned id,unsigned*internal){
	if(unlikely(!internal))return EINVAL;
	if(id>=6U&&id<=21U)*internal=id-6U;
	else if(id==22U)*internal=185U;
	else if(id==23U)*internal=186U;
	else if(id>=24U&&id<=166U)*internal=id-8U;
	else if(id==167U)*internal=160U;
	else if(id==168U)*internal=159U;
	else if(id>=169U&&id<=175U)*internal=id-8U;
	else if(id>=176U&&id<=181U)*internal=id+18U;
	else if(id>=182U&&id<=183U)*internal=id+10U;
	else if(id>=184U&&id<=185U)*internal=id+16U;
	else if(id>=186U&&id<=202U)*internal=id-18U;
	else return ENOENT;
	return 0;
}

static int qcom_gcc_sdm845_downstream_disp_clock_id(unsigned id,unsigned*internal){
	if(unlikely(!internal))return EINVAL;
	if(id<=7U)*internal=id;
	else if(id<=18U)*internal=id+20U;
	else if(id<=29U)*internal=id-11U;
	else if(id<=31U)return ENOENT;
	else if(id<=40U)*internal=id-13U;
	else return ENOENT;
	return 0;
}

clk_hw*qcom_gcc_xlate(clk_provider*provider,const uint32_t*args,unsigned count){
	qcom_gcc_data*data;
	const qcom_gcc_binding*binding;
	const char*compatible;
	bool downstream;
	unsigned id,internal;
	if(unlikely(!provider||!provider->dev||count!=provider->clock_cells))return NULL;
	data=provider->dev->data;
	if(unlikely(!data||!data->profile||!data->hws))return NULL;
	compatible=provider->dev->of.match?provider->dev->of.match->compatible:NULL;
	downstream=compatible&&(
		strcmp(compatible,"qcom,gcc-sdm845-v2")==0||
		strcmp(compatible,"qcom,gcc-sdm845-v2.1")==0
	);
	id=count?args[0]:0U;
	internal=id;
	binding=data->binding;
	if(binding&&binding->clock_ids){
		if(id>=binding->num_clock_ids)return NULL;
		internal=binding->clock_ids[id];
		if(internal==UINT16_MAX)return NULL;
	}
	if(downstream&&qcom_gcc_sdm845_downstream_clock_id(id,&internal)!=0)return NULL;
	downstream=compatible&&(
		strcmp(compatible,"qcom,dispcc-sdm845")==0||
		strcmp(compatible,"qcom,dispcc-sdm845-v2")==0
	);
	if(downstream&&qcom_gcc_sdm845_downstream_disp_clock_id(id,&internal)!=0)return NULL;
	return internal<data->profile->num_clocks?data->hws[internal]:NULL;
}

uint32_t qcom_mask(unsigned width){
	return width>=32U?UINT32_MAX:(width?BIT(width)-1U:0U);
}

int qcom_gcc_check_reg(qcom_gcc_data*data,uint8_t bank,uint32_t reg){
	qcom_gcc_bank*region;
	if(unlikely(!data||!data->banks||bank>=data->num_banks||(reg&3U)))
		return EINVAL;
	region=&data->banks[bank];
	if(unlikely(!region->base||reg>region->size||sizeof(uint32_t)>region->size-reg))return ERANGE;
	return 0;
}

int qcom_gcc_read(qcom_gcc_data*data,uint8_t bank,uint32_t reg,uint32_t*value){
	int r;
	if(unlikely(!value))return EINVAL;
	if((r=qcom_gcc_check_reg(data,bank,reg))!=0)return r;
	if(data->banks[bank].read)
		return data->banks[bank].read(data->banks[bank].context,reg,value);
	*value=mmio_read32(data->banks[bank].base+reg);
	return 0;
}

int qcom_gcc_write(qcom_gcc_data*data,uint8_t bank,uint32_t reg,uint32_t value){
	int r;
	if((r=qcom_gcc_check_reg(data,bank,reg))!=0)return r;
	spinlock_lock(&data->lock);
	mmio_write32(data->banks[bank].base+reg,value);
	(void)mmio_read32(data->banks[bank].base+reg);
	spinlock_unlock(&data->lock);
	return 0;
}

int qcom_gcc_update(qcom_gcc_data*data,uint8_t bank,uint32_t reg,uint32_t mask,uint32_t value){
	uint32_t old;
	int r;
	if(!mask)return 0;
	if((r=qcom_gcc_check_reg(data,bank,reg))!=0)return r;
	spinlock_lock(&data->lock);
	old=mmio_read32(data->banks[bank].base+reg);
	mmio_write32(data->banks[bank].base+reg,(old&~mask)|(value&mask));
	(void)mmio_read32(data->banks[bank].base+reg);
	spinlock_unlock(&data->lock);
	return 0;
}

qcom_gcc_clock*qcom_clock(clk_hw*hw){
	return hw?hw->private:NULL;
}

const qcom_gcc_parent_desc*qcom_parent_desc(qcom_gcc_clock*clock,unsigned index){
	const qcom_gcc_clock_desc*desc;
	const qcom_gcc_profile*profile;
	unsigned position;
	if(!clock||!clock->owner||(desc=clock->desc)==NULL||!(profile=clock->owner->profile)||index>=desc->parent_count)return NULL;
	position=(unsigned)desc->parent_start+index;
	return position<profile->num_parents?&profile->parents[position]:NULL;
}

static int qcom_parent_lookup(qcom_gcc_data *data,
			      const qcom_gcc_parent_desc *parent, clk **handle)
{
	const qcom_gcc_binding *binding = data->binding;
	qcom_gcc_parent_desc named;
	of_phandle_args args;
	fdt tree;
	int node, r;

	if (binding && parent->input >= 0 && (unsigned int)parent->input < binding->num_input_names &&
	    binding->input_names[parent->input]) {
		named = *parent;
		named.name = binding->input_names[parent->input];
		named.input = -1;
		parent = &named;
	}
	if (parent->input >= 0)
		r = of_parse_phandle_with_args(&data->dev->of, "clocks",
					       "#clock-cells", parent->input, &args);
	else
		r = of_parse_phandle_with_args_by_name(&data->dev->of, "clocks",
					       "#clock-cells", "clock-names",
					       parent->name, &args);
	if (r)
		return r;
	tree = of_node_get_fdt(&args.node);
	if (!tree)
		return ENODEV;
	for (node = args.node.node; node >= 0; node = of_parent_offset(tree, node))
		if (!fdt_is_enabled(tree, node))
			return ENODEV;
	if (parent->input >= 0)
		*handle = clk_get_index(data->dev, (unsigned int)parent->input);
	else
		*handle = clk_get(data->dev, parent->name);
	return *handle ? 0 : (errno ? errno : ENODEV);
}

static int qcom_parent_find(qcom_gcc_clock *clock, unsigned int index, clk_hw **result)
{
	const qcom_gcc_parent_desc *parent;
	qcom_gcc_parent_desc named;
	qcom_gcc_data *data;
	clk *handle = NULL;
	clk_hw *hw = NULL;
	fdt tree;
	int r;

	if (result)
		*result = NULL;
	if (!clock || !clock->owner || !clock->desc || !result ||
	    index >= clock->desc->parent_count || !clock->parent_hws ||
	    !clock->parent_handles)
		return EINVAL;
	data = clock->owner;
	if (clock->parent_hws[index]) {
		*result = clock->parent_hws[index];
		return 0;
	}
	parent = qcom_parent_desc(clock, index);
	if (!parent)
		return EINVAL;
	if (parent->internal < 0 && parent->input >= 0 && data->binding &&
	    (unsigned int)parent->input < data->binding->num_input_names &&
	    data->binding->input_names[parent->input]) {
		named = *parent;
		named.name = data->binding->input_names[parent->input];
		named.input = -1;
		parent = &named;
	}
	if (parent->internal >= 0) {
		if ((unsigned int)parent->internal >= data->profile->num_clocks)
			return ERANGE;
		hw = data->hws[parent->internal];
		if (!hw)
			return ENODEV;
	} else if (parent->input >= 0) {
		r = qcom_parent_lookup(data, parent, &handle);
		if (r)
			return r;
		hw = handle->hw;
	} else if (parent->name && *parent->name) {
		tree = of_node_get_fdt(&data->dev->of);
		if (tree && fdt_stringlist_search(tree, data->dev->of.node,
						 "clock-names", parent->name) >= 0) {
			r = qcom_parent_lookup(data, parent, &handle);
			if (r)
				return r;
			hw = handle->hw;
		} else {
			hw = clk_hw_get_by_name(parent->name);
			if (!hw)
				return errno ? errno : ENOENT;
		}
	} else {
		return ENOENT;
	}
	clock->parent_hws[index] = hw;
	clock->parent_handles[index] = handle;
	*result = hw;
	return 0;
}

/*
 * Every rate query walks up to the PLLs, and a parent whose provider has not
 * registered yet costs a devicetree walk each time; try it again only once
 * another provider has registered.
 */
int qcom_parent_get(qcom_gcc_clock *clock, unsigned int index, clk_hw **result)
{
	unsigned int generation = clk_provider_generation();
	int r;

	/* A deferred provider and an absent input can coexist on one root. */
	if (clock && index < 32 && clock->parent_missed_generation == generation &&
	    ((clock->parent_missed | clock->parent_deferred) & BIT(index))) {
		if (result)
			*result = NULL;
		return clock->parent_deferred & BIT(index) ? EPROBE_DEFER : ENOENT;
	}
	r = qcom_parent_find(clock, index, result);
	if (clock && index < 32 && (r == ENOENT || r == EPROBE_DEFER)) {
		if (clock->parent_missed_generation != generation) {
			clock->parent_missed = 0;
			clock->parent_deferred = 0;
			clock->parent_missed_generation = generation;
		}
		if (r == EPROBE_DEFER)
			clock->parent_deferred |= BIT(index);
		else
			clock->parent_missed |= BIT(index);
	}
	return r;
}

clk_hw *qcom_parent_resolve(qcom_gcc_clock *clock, unsigned int index)
{
	clk_hw *hw = NULL;
	int saved_errno = errno;

	(void)qcom_parent_get(clock, index, &hw);
	errno = saved_errno;
	return hw;
}

bool qcom_is_rcg(uint8_t type){
	return type>=QCOM_CLK_RCG2&&type<=QCOM_CLK_RCG2_DP;
}

static int qcom_branch_hwcg_enabled(qcom_gcc_clock*clock,bool*enabled){
	const qcom_gcc_clock_desc*desc;
	uint32_t value;
	int r;
	if(unlikely(!clock||!clock->owner||(desc=clock->desc)==NULL||!enabled))
		return EINVAL;
	*enabled=false;
	if(!desc->hwcg_reg)return 0;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->hwcg_reg,&value))!=0)
		return r;
	*enabled=!!(value&BIT(desc->hwcg_bit));
	return 0;
}

static int qcom_branch_status(qcom_gcc_clock*clock,bool enabling,bool*done){
	const qcom_gcc_clock_desc*desc;
	uint32_t value,clock_off;
	bool invert;
	int r;
	if(unlikely(!clock||!clock->owner||(desc=clock->desc)==NULL||!done))
		return EINVAL;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->halt_reg,&value))!=0)
		return r;
	invert=!!(desc->halt_check&QCOM_BRANCH_HALT_ENABLE);
	if(desc->branch_mode==QCOM_BRANCH_MODE_STATUS){
		bool halted=!!(value&BIT(desc->halt_bit));
		if(invert)halted=!halted;
		*done=halted==!enabling;
		return 0;
	}
	if(desc->branch_mode!=QCOM_BRANCH_MODE_STATUS2)return EINVAL;
	clock_off=value&QCOM_BRANCH_CLK_OFF;
	if(enabling){
		*done=clock_off==(invert?QCOM_BRANCH_CLK_OFF:0U)||
			((value&QCOM_BRANCH_NOC_FSM_STATUS)>>28)==
			QCOM_BRANCH_FSM_STATUS_ON;
	}else *done=clock_off==(invert?0U:QCOM_BRANCH_CLK_OFF);
	return 0;
}

static int qcom_branch_wait(qcom_gcc_clock*clock,bool enabling){
	const qcom_gcc_clock_desc*desc;
	bool done,hwcg,voted;
	int r;
	if(unlikely(!clock||(desc=clock->desc)==NULL))return EINVAL;
	if(desc->branch_mode==QCOM_BRANCH_MODE_SIMPLE)return 0;
	if((r=qcom_branch_hwcg_enabled(clock,&hwcg))!=0)return r;
	if(desc->halt_check==QCOM_BRANCH_HALT_SKIP||hwcg)return 0;
	voted=!!(desc->halt_check&QCOM_BRANCH_VOTED);
	if(desc->halt_check==QCOM_BRANCH_HALT_DELAY||(!enabling&&voted)){
		usleep(10);
		return 0;
	}
	if(desc->halt_check!=QCOM_BRANCH_HALT&&desc->halt_check!=QCOM_BRANCH_HALT_ENABLE&&!(enabling&&voted))return 0;
	for(unsigned timeout=0;timeout<200U;timeout++){
		if((r=qcom_branch_status(clock,enabling,&done))!=0)return r;
		if(done)return 0;
		usleep(1);
	}
	return EBUSY;
}

int qcom_branch_enable(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	int r;
	if(unlikely(!clock||!clock->owner||!clock->desc))return EINVAL;
	if(clock->desc->type==QCOM_CLK_PHY_MUX)
		r=qcom_gcc_update(clock->owner,clock->desc->bank,clock->desc->reg,clock->desc->mask,0);
	else{
		r=qcom_gcc_update(clock->owner,clock->desc->bank,clock->desc->reg,clock->desc->mask,clock->desc->mask);
		/* The consumer owns the vote even if the halt poll later times out. */
		if(!r)clock->handoff_hold=false;
		if(!r)r=qcom_branch_wait(clock,true);
		return r;
	}
	if(!r)clock->handoff_hold=false;
	return r;
}

void qcom_branch_disable(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	if(!clock||!clock->owner||!clock->desc||(clock->desc->flags&QCOM_CLK_NO_DISABLE))return;
	/* Keep whatever the bootloader left running until a consumer owns it. */
	if(clock->handoff_hold)return;
	if(clock->desc->type==QCOM_CLK_PHY_MUX)
		(void)qcom_gcc_update(clock->owner,clock->desc->bank,clock->desc->reg,clock->desc->mask,2U);
	else{
		int r=qcom_gcc_update(clock->owner,clock->desc->bank,clock->desc->reg,clock->desc->mask,0);
		if(!r)r=qcom_branch_wait(clock,false);
		if(r)dev_warn(clock->owner->dev,"%s failed to halt: %s",clock->desc->name,strerror(r));
	}
}

int qcom_branch_is_enabled(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint32_t value;
	int r;
	if(unlikely(!clock||!clock->owner||!clock->desc))return EINVAL;
	if((r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg,&value)))return r;
	if(clock->desc->type==QCOM_CLK_PHY_MUX)
		return (value&clock->desc->mask)==0;
	return (value&clock->desc->mask)==clock->desc->mask;
}

uint64_t qcom_parent_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	return parent_rate;
}

const qcom_gcc_rate*qcom_rcg_find_rate(qcom_gcc_clock*clock,uint64_t wanted){
	const qcom_gcc_clock_desc*desc=clock->desc;
	const qcom_gcc_profile*profile=clock->owner->profile;
	const qcom_gcc_rate*last=NULL;
	unsigned end=(unsigned)desc->rate_start+desc->rate_count;
	if(end>profile->num_rates)return NULL;
	if(desc->flags&QCOM_CLK_RCG_FLOOR){
		for(unsigned index=desc->rate_start;index<end;index++){
			const qcom_gcc_rate*rate=&profile->rates[index];
			if(rate->rate>wanted)break;
			last=rate;
		}
		return last;
	}
	for(unsigned index=desc->rate_start;index<end;index++){
		const qcom_gcc_rate*rate=&profile->rates[index];
		last=rate;
		if(rate->rate>=wanted)return rate;
	}
	return last;
}

bool qcom_rcg_shared(qcom_gcc_clock*clock){
	return clock && clock->desc && !clock->dfs_enabled &&
	       (clock->desc->flags & QCOM_CLK_RCG_SHARED);
}

/*
 * A NO_INIT_PARK root registered without a state of its own has no known source
 * or rate until a consumer requests one: the clock core then cannot skip an
 * explicit request that matches the safe source we merely hold for it.
 */
bool qcom_rcg_unclaimed(qcom_gcc_clock*clock){
	return qcom_rcg_shared(clock)&&(clock->desc->flags&QCOM_CLK_RCG_NO_INIT_PARK)&&
	       clock->parked&&!clock->software_cfg_ready;
}

int qcom_branch_is_quiesced(clk_hw *hw, bool *quiesced)
{
	qcom_gcc_clock *clock = qcom_clock(hw), *parent_clock;
	clk_hw *parent;
	uint32_t command, config;
	int r;

	if (!clock || !clock->desc || !quiesced)
		return EINVAL;
	*quiesced = false;
	r = qcom_branch_is_enabled(hw);
	if (r != 0 && r != 1)
		return r > 1 ? r : EIO;
	if (!r) {
		*quiesced = true;
		return 0;
	}
	if (!(clock->desc->flags & QCOM_CLK_NO_DISABLE))
		return 0;
	if (hw->num_parents != 1)
		return ENOTSUP;
	r = qcom_parent_get(clock, 0, &parent);
	if (r)
		return r;
	if (!parent->ops || parent->ops->recalc_rate != qcom_rcg_recalc_rate)
		return ENOTSUP;
	if (parent->enable_count || parent->prepare_count || clk_hw_boot_protected(parent))
		return 0;
	parent_clock = qcom_clock(parent);
	if (!qcom_rcg_shared(parent_clock))
		return ENOTSUP;
	if (!parent_clock->parked || !parent_clock->parked_valid)
		return 0;
	r = qcom_gcc_read(parent_clock->owner, parent_clock->desc->bank,
			  parent_clock->desc->reg, &command);
	if (r)
		return r;
	r = qcom_gcc_read(parent_clock->owner, parent_clock->desc->bank,
			  parent_clock->desc->reg + QCOM_RCG_CFG_REG, &config);
	if (r)
		return r;
	if (command & (QCOM_RCG_CMD_UPDATE | QCOM_RCG_CMD_ROOT_EN))
		return 0;
	*quiesced = config == ((uint32_t)parent_clock->desc->safe_src << 8);
	return 0;
}

int qcom_rcg_is_enabled(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	uint32_t command;
	int r;
	if(unlikely(!clock||!clock->owner||!clock->desc))return EINVAL;
	if((r=qcom_gcc_read(clock->owner,clock->desc->bank,clock->desc->reg,&command)))return r;
	return !(command&QCOM_RCG_CMD_ROOT_OFF);
}

int qcom_rcg_wait_update(qcom_gcc_clock*clock){
	const qcom_gcc_clock_desc*desc=clock->desc;
	uint32_t command;
	int r;
	for(unsigned timeout=0;timeout<500U;timeout++){
		if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg,&command)))return r;
		if(!(command&QCOM_RCG_CMD_UPDATE))return 0;
		usleep(1);
	}
	log_warn("%s: configuration update timed out",desc->name);
	return ETIMEDOUT;
}

int qcom_rcg_force_enable(qcom_gcc_clock*clock){
	int enabled,r;
	if(unlikely(!clock||!clock->owner||!clock->desc))return EINVAL;
	if((r=qcom_gcc_update(clock->owner,clock->desc->bank,clock->desc->reg,QCOM_RCG_CMD_ROOT_EN,QCOM_RCG_CMD_ROOT_EN)))return r;
	for(unsigned timeout=0;timeout<500U;timeout++){
		enabled=qcom_rcg_is_enabled(&clock->hw);
		if(enabled!=0&&enabled!=1){
			r=enabled;
			goto fail;
		}
		if(enabled)return 0;
		usleep(1);
	}
	log_warn("%s: root stayed off when forced on",clock->desc->name);
	r=ETIMEDOUT;
fail:
	(void)qcom_gcc_update(clock->owner,clock->desc->bank,clock->desc->reg,QCOM_RCG_CMD_ROOT_EN,0);
	return r;
}

int qcom_rcg_clear_force_enable(qcom_gcc_clock*clock){
	if(unlikely(!clock||!clock->owner||!clock->desc))return EINVAL;
	return qcom_gcc_update(clock->owner,clock->desc->bank,clock->desc->reg,QCOM_RCG_CMD_ROOT_EN,0);
}

int qcom_rcg_hold_parent(qcom_gcc_clock*clock,uint8_t source,clk*parent){
	const qcom_gcc_parent_desc*desc;
	int r;
	*parent=(clk){0};
	for(unsigned index=0;index<clock->desc->parent_count;index++){
		desc=qcom_parent_desc(clock,index);
		if(!desc||desc->config!=source)continue;
		if((r=qcom_parent_get(clock,index,&parent->hw)))return r;
		/* CFG update needs edges from the newly selected source. */
		return clk_prepare_enable(parent);
	}
	return ENOENT;
}

int qcom_rcg_commit_cfg(qcom_gcc_clock*clock,uint32_t cfg,bool force){
	const qcom_gcc_clock_desc*desc;
	qcom_gcc_data*data;
	clk parent;
	int clear,r;
	if(unlikely(!clock||(data=clock->owner)==NULL||(desc=clock->desc)==NULL))
		return EINVAL;
	if(qcom_gcc_check_reg(data,desc->bank,desc->reg+QCOM_RCG_CFG_REG)!=0)
		return ERANGE;
	if((r=qcom_rcg_hold_parent(clock,(cfg&QCOM_RCG_CFG_SRC_SEL_MASK)>>8,&parent)))return r;
	if(force&&(r=qcom_rcg_force_enable(clock))!=0)goto out;
	spinlock_lock(&data->lock);
	mmio_write32(data->banks[desc->bank].base+desc->reg+QCOM_RCG_CFG_REG,cfg);
	mmio_write32(data->banks[desc->bank].base+desc->reg,mmio_read32(data->banks[desc->bank].base+desc->reg)|QCOM_RCG_CMD_UPDATE);
	spinlock_unlock(&data->lock);
	r=qcom_rcg_wait_update(clock);
	if(force){
		clear=qcom_rcg_clear_force_enable(clock);
		if(!r)r=clear;
	}
out:
	clk_disable_unprepare(&parent);
	return r;
}

static int qcom_rcg_park(qcom_gcc_clock*clock){
	const qcom_gcc_clock_desc*desc;
	uint32_t cfg;
	int r;
	if(unlikely(!clock||(desc=clock->desc)==NULL))return EINVAL;
	if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+QCOM_RCG_CFG_REG,&cfg)))return r;
	clock->parked_cfg=cfg;
	clock->parked_valid=true;
	clock->parked = false;
	if((r=qcom_rcg_commit_cfg(clock,(uint32_t)desc->safe_src<<8,true))==0)
		clock->parked=true;
	return r;
}

/* The single table parent of one of this controller's clocks, if also ours. */
static clk_hw*qcom_table_parent(qcom_gcc_data*data,clk_hw*hw){
	qcom_gcc_clock*clock;
	clk_hw*parent;
	uintptr_t first;
	uintptr_t end;
	uintptr_t at;
	if(!hw||!data->clocks)
		return NULL;
	first=(uintptr_t)data->clocks;
	end=(uintptr_t)(data->clocks+data->profile->num_clocks);
	at=(uintptr_t)hw->private;
	if(at<first||at>=end)
		return NULL;
	clock=hw->private;
	if(&clock->hw!=hw||!clock->desc||clock->desc->parent_count!=1)
		return NULL;
	if(qcom_parent_get(clock,0,&parent)!=0)
		return NULL;
	at=(uintptr_t)parent->private;
	if(at<first||at>=end)
		return NULL;
	return parent;
}

/* Two sources share a clock when one is, or derives from, a clock of the other. */
static bool qcom_sources_share_clock(qcom_gcc_data*data,clk_hw*first,clk_hw*second){
	clk_hw*left=first;
	for(unsigned i=0;left&&i<8U;i++){
		clk_hw*right=second;
		for(unsigned j=0;right&&j<8U;j++){
			if(left==right)
				return true;
			right=qcom_table_parent(data,right);
		}
		left=qcom_table_parent(data,left);
	}
	return false;
}

/* A source a boot-protected or NO_INIT_PARK root can select stays as it is. */
static bool qcom_rcg_source_kept(qcom_gcc_clock*clock,clk_hw*source){
	qcom_gcc_data*data=clock->owner;
	if(clk_hw_boot_protected(source))
		return true;
	for(unsigned id=0;data->clocks&&id<data->profile->num_clocks;id++){
		qcom_gcc_clock*other=&data->clocks[id];
		bool kept;
		if(other==clock||!other->desc||!qcom_is_rcg(other->desc->type))
			continue;
		kept=(other->desc->flags&QCOM_CLK_RCG_NO_INIT_PARK)||clk_hw_boot_protected(&other->hw);
		if(!kept)
			continue;
		for(unsigned index=0;index<other->desc->parent_count;index++){
			clk_hw*parent;
			if(qcom_parent_get(other,index,&parent)!=0)
				continue;
			if(qcom_sources_share_clock(data,source,parent))
				return true;
		}
	}
	return false;
}

/* The voted PLL of our table a source is or derives from, if any. */
static qcom_gcc_clock*qcom_source_voted_pll(qcom_gcc_data*data,clk_hw*source){
	uintptr_t first;
	uintptr_t end;
	clk_hw*hw=source;
	if(!data->clocks)
		return NULL;
	first=(uintptr_t)data->clocks;
	end=(uintptr_t)(data->clocks+data->profile->num_clocks);
	for(unsigned i=0;hw&&i<8U;i++){
		uintptr_t at=(uintptr_t)hw->private;
		qcom_gcc_clock*owned=hw->private;
		if(at>=first&&at<end&&&owned->hw==hw&&owned->desc&&
		   owned->desc->type==QCOM_CLK_PLL&&owned->desc->vote_reg)
			return owned;
		hw=qcom_table_parent(data,hw);
	}
	return NULL;
}

/*
 * Other masters vote for a voted PLL too, so dropping ours could stop it under
 * a firmware user: the vote taken for the park stays until the driver unbinds.
 */
static int qcom_rcg_keep_park_vote(qcom_gcc_clock*clock,clk_hw*source,qcom_gcc_clock**voted){
	qcom_gcc_clock*pll=qcom_source_voted_pll(clock->owner,source);
	int r;
	if(voted)
		*voted=NULL;
	if(!pll||pll->park_vote.hw)
		return 0;
	pll->park_vote.hw=&pll->hw;
	r=clk_prepare_enable(&pll->park_vote);
	if(r)
		pll->park_vote.hw=NULL;
	else if(voted)
		*voted=pll;
	return r;
}

/*
 * An RCG switches only while its old and new sources both run, and nothing
 * says which source firmware left selected, so run every source of our table.
 */
static void qcom_rcg_unwind_park_sources(const qcom_gcc_clock_desc*desc,clk*sources,
	qcom_gcc_clock**votes){
	for(unsigned index=desc->parent_count;index>0;index--){
		if(sources[index-1U].hw)
			clk_disable_unprepare(&sources[index-1U]);
		if(votes[index-1U]&&votes[index-1U]->park_vote.hw){
			clk_disable_unprepare(&votes[index-1U]->park_vote);
			votes[index-1U]->park_vote.hw=NULL;
		}
	}
}

static int qcom_rcg_park_at_registration(qcom_gcc_clock*clock){
	const qcom_gcc_clock_desc*desc=clock->desc;
	clk*sources;
	qcom_gcc_clock**votes;
	int r;
	sources=zalloc(sizeof(*sources)*(desc->parent_count?:1U));
	if(!sources)
		return ENOMEM;
	votes=zalloc(sizeof(*votes)*(desc->parent_count?:1U));
	if(!votes){
		free(sources);
		return ENOMEM;
	}
	for(unsigned index=0;index<desc->parent_count;index++){
		clk_hw*parent;
		if(qcom_parent_get(clock,index,&parent)!=0)
			continue;
		if(qcom_rcg_source_kept(clock,parent))
			continue;
		if((r=qcom_rcg_keep_park_vote(clock,parent,&votes[index]))!=0)
			goto fail;
		sources[index].hw=parent;
		if((r=clk_prepare_enable(&sources[index]))!=0){
			sources[index].hw=NULL;
			goto fail;
		}
	}
	r=qcom_rcg_park(clock);
	if(r)
		qcom_rcg_unwind_park_sources(desc,sources,votes);
	else
		for(unsigned index=desc->parent_count;index>0;index--)
			if(sources[index-1U].hw)
				clk_disable_unprepare(&sources[index-1U]);
	free(votes);
	free(sources);
	/* A parent that is not registered yet retries the probe: expected, not a warning. */
	if(r==EPROBE_DEFER){
		dev_dbg(clock->owner->dev,"%s parks after its parents register",desc->name);
		return r;
	}
	if(r){
		uint32_t cmd=0;
		(void)qcom_gcc_read(clock->owner,desc->bank,desc->reg,&cmd);
		dev_warn(clock->owner->dev,"%s cannot park at registration: %s, CMD_RCGR %#x",desc->name,strerror(r),cmd);
	}
	return r;
fail:
	qcom_rcg_unwind_park_sources(desc,sources,votes);
	free(votes);
	free(sources);
	dev_warn(clock->owner->dev,"%s cannot prepare a park source: %s",desc->name,strerror(r));
	return r;
}

/* Snapshot boot state only for profiles that explicitly retain the handoff. */
int qcom_gcc_handoff_hold(qcom_gcc_data*data){
	if(unlikely(!data||!data->profile))return EINVAL;
	if(!data->profile->hold_boot_handoff)return 0;
	if(unlikely(!data->clocks))return EINVAL;
	for(unsigned id=0;id<data->profile->num_clocks;id++){
		qcom_gcc_clock*clock=&data->clocks[id];
		int enabled;
		if(!clock->desc||!clock->desc->name||!clock->hw.ops||!clock->hw.ops->is_enabled)continue;
		enabled=clock->hw.ops->is_enabled(&clock->hw);
		/* A clock whose state cannot be read is left to its consumer. */
		if(enabled<0){
			dev_warn(data->dev,"%s handoff state unreadable: %s",
				clock->desc->name,strerror(enabled));
			clock->handoff_hold=false;
			continue;
		}
		clock->handoff_hold=enabled==1;
	}
	return 0;
}

int qcom_rcg_initialize(qcom_gcc_clock*clock){
	const qcom_gcc_clock_desc*desc;
	uint32_t value;
	int r;
	if(unlikely(!clock||!clock->owner||(desc=clock->desc)==NULL||!qcom_is_rcg(desc->type)))return EINVAL;
	if(desc->flags&QCOM_CLK_DFS){
		if((r=qcom_gcc_read(clock->owner,desc->bank,desc->reg+QCOM_RCG_DFS_CMD_OFFSET,&value)))return r;
		clock->dfs_enabled=!!(value&QCOM_RCG_DFS_ENABLE);
	}
	if (clk_hw_boot_protected(&clock->hw)) {
		uintptr_t trace_base;
		size_t trace_size;
		uint32_t after;

		r = qcom_gcc_read(clock->owner, desc->bank,
				  desc->reg + QCOM_RCG_CFG_REG, &clock->parked_cfg);
		if (r)
			return r;
		clock->parked_valid = true;
		clock->parked = false;
		if (boot_trace_get_range(&trace_base, &trace_size)) {
			r = qcom_gcc_read(clock->owner, desc->bank,
					  desc->reg + QCOM_RCG_CFG_REG, &after);
			if (r)
				return r;
			dev_dbg(clock->owner->dev,
				 "%s firmware clock CFG before %#x after %#x DFS %u",
				 desc->name, clock->parked_cfg, after, clock->dfs_enabled);
		}
		return 0;
	}
	if(clock->dfs_enabled||!qcom_rcg_shared(clock))return 0;
	if(!(desc->flags&QCOM_CLK_RCG_NO_INIT_PARK)){
		/* Firmware may leave the root on a source nobody keeps running. */
		r=qcom_rcg_park_at_registration(clock);
		if(r==ETIMEDOUT){
			clock->parked=false;
			clock->parked_valid=false;
			return r;
		}
		if(r)
			return r;
		dev_dbg(clock->owner->dev,"%s firmware CFG %#x, parked on source %u",
			desc->name,clock->parked_cfg,desc->safe_src);
		/* A consumer enables the rate it sets, never the firmware CFG. */
		clock->parked_cfg=(uint32_t)desc->safe_src<<8;
		return 0;
	}
	/* A firmware consumer may still need this root before its driver probes. */
	clock->parked_cfg=(uint32_t)desc->safe_src<<8;
	clock->parked_valid=true;
	clock->parked=true;
	clock->software_cfg_ready=false;
	return 0;
}

int qcom_rcg_enable(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	int r;
	if (clk_hw_boot_protected(hw)) {
		if(clock)clock->handoff_hold=false;
		return 0;
	}
	/* The first consumer to enable a boot clock takes over its vote. */
	if(!qcom_rcg_shared(clock)){
		clock->handoff_hold=false;
		return 0;
	}
	if(unlikely(!clock->parked_valid))return EINVAL;
	if((clock->desc->flags&QCOM_CLK_RCG_NO_INIT_PARK)&&!clock->software_cfg_ready)
		return EINVAL;
	/* From our own state only: the consumer gets the safe source's rate. */
	if(clock->parked&&!clock->rate_requested&&!clock->parked_enable_noted&&
	   clock->parked_cfg==((uint32_t)clock->desc->safe_src<<8)){
		clock->parked_enable_noted=true;
		dev_dbg(clock->owner->dev,"%s enabled on its safe source: no consumer set a rate",clock->desc->name);
	}
	if((r=qcom_rcg_commit_cfg(clock,clock->parked_cfg,true))==0){
		clock->parked=false;
		clock->handoff_hold=false;
	}
	return r;
}

void qcom_rcg_disable(clk_hw*hw){
	qcom_gcc_clock*clock=qcom_clock(hw);
	int r;
	/* Never re-parent or gate a boot clock no consumer has taken over. */
	if(clock&&clock->handoff_hold)return;
	if(!qcom_rcg_shared(clock))return;
	if((r=qcom_rcg_park(clock))!=0)
		dev_warn(clock->owner->dev,"%s failed to park: %s",clock->desc->name,strerror(r));
}
