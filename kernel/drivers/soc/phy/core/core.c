/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Generic PHY framework modelled after Linux PHY.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/soc/phy.h>

static spinlock phy_lock=spinlock_initiator;
static phy_provider*phy_providers;

#define PICOSECONDS_PER_SECOND 1000000000000ULL

static int phy_mipi_dphy_calc_config(
	uint64_t pixel_clock,unsigned bpp,
	unsigned lanes,uint64_t hs_clk_rate,phy_configure_opts_mipi_dphy*config
){
	uint64_t ui,trail;
	if(unlikely(!config||!lanes||lanes>4))RET(EINVAL);
	if(!hs_clk_rate){
		if(unlikely(!pixel_clock||!bpp||pixel_clock>UINT64_MAX/bpp))
			RET(EINVAL);
		hs_clk_rate=pixel_clock*bpp/lanes;
	}
	if(unlikely(!hs_clk_rate))RET(EINVAL);
	ui=(PICOSECONDS_PER_SECOND+hs_clk_rate-1U)/hs_clk_rate;
	if(unlikely(ui>UINT32_MAX))RET(ERANGE);
	memzero(config,sizeof(*config));
	config->clk_post=(uint32_t)MIN(60000ULL+52U*ui,UINT32_MAX);
	config->clk_pre=8;
	config->clk_prepare=38000;
	config->clk_settle=95000;
	config->clk_trail=60000;
	config->clk_zero=262000;
	config->hs_exit=100000;
	config->hs_prepare=(uint32_t)MIN(40000ULL+4U*ui,UINT32_MAX);
	config->hs_zero=(uint32_t)MIN(105000ULL+6U*ui,UINT32_MAX);
	config->hs_settle=(uint32_t)MIN(85000ULL+6U*ui,UINT32_MAX);
	config->hs_skip=40000;
	trail=MAX(32U*ui,60000ULL+16U*ui);
	config->hs_trail=(uint32_t)MIN(trail,UINT32_MAX);
	config->init=100;
	config->lpx=50000;
	config->ta_get=5U*config->lpx;
	config->ta_go=4U*config->lpx;
	config->ta_sure=config->lpx;
	config->wakeup=1000;
	config->hs_clk_rate=hs_clk_rate;
	config->lp_clk_rate=20000000U;
	config->lanes=(uint8_t)lanes;
	return 0;
}

int phy_mipi_dphy_get_default_config(
	uint64_t pixel_clock,unsigned bpp,
	unsigned lanes,phy_configure_opts_mipi_dphy*config
){
	return phy_mipi_dphy_calc_config(pixel_clock,bpp,lanes,0,config);
}

int phy_mipi_dphy_get_default_config_for_hsclk(
	uint64_t hs_clk_rate,
	unsigned lanes,phy_configure_opts_mipi_dphy*config
){
	return phy_mipi_dphy_calc_config(0,0,lanes,hs_clk_rate,config);
}

int phy_mipi_dphy_config_validate(const phy_configure_opts_mipi_dphy*config){
	uint64_t ui;
	bool invalid;
	if(unlikely(!config||!config->hs_clk_rate||!config->lanes||config->lanes>4))RET(EINVAL);
	ui=(PICOSECONDS_PER_SECOND+config->hs_clk_rate-1U)/
		config->hs_clk_rate;
	invalid=config->clk_miss>60000U||
	config->clk_post<60000ULL+52U*ui||config->clk_pre<8U||
	config->clk_prepare<38000U||config->clk_prepare>95000U||
	config->clk_settle<95000U||config->clk_settle>300000U||
	config->clk_term_en>38000U||config->clk_trail<60000U||
	(uint64_t)config->clk_prepare+config->clk_zero<300000U||
	config->d_term_en>35000ULL+4U*ui||
	config->eot>105000ULL+12U*ui||config->hs_exit<100000U||
	config->hs_prepare<40000ULL+4U*ui||
	config->hs_prepare>85000ULL+6U*ui||
	(uint64_t)config->hs_prepare+config->hs_zero<145000ULL+10U*ui||
	config->hs_settle<85000ULL+6U*ui||
	config->hs_settle>145000ULL+10U*ui||
	config->hs_skip<40000U||config->hs_skip>55000ULL+4U*ui||
	config->hs_trail<MAX(8U*ui,60000ULL+4U*ui)||
	config->init<100U||config->lpx<50000U||
	config->ta_get!=5U*config->lpx||
	config->ta_go!=4U*config->lpx||
	config->ta_sure<config->lpx||
	config->ta_sure>2U*config->lpx||config->wakeup<1000U;
	if(invalid)RET(EINVAL);
	return 0;
}

static phy*phy_simple_xlate(
	phy_provider*provider,const uint32_t*args,unsigned count
){
	unsigned id=0;
	if(!provider||count!=provider->cells)return NULL;
	if(count)id=args[0];
	return id<provider->count?provider->phys[id]:NULL;
}

static bool phy_owner_ready(const phy_provider *provider)
{
	return provider->dev->status == DEVICE_STARTED &&
		!provider->dev->unregistering && !provider->dev->remove_pending;
}

static bool phy_owner_can_activate(const phy_provider *provider, const phy *lane)
{
	device *owner = provider->dev;

	if (owner->unregistering || owner->remove_pending)
		return false;
	if (owner->status == DEVICE_STARTED)
		return true;
	/* Providers may initialize an internal lane before their probe returns. */
	return owner->status == DEVICE_PROBING && lane->dev == owner &&
		!lane->get_count && !lane->consumer && lane->id < provider->count &&
		provider->phys[lane->id] == lane;
}

static void phy_unpin(phy_provider *provider, phy *lane)
{
	spinlock_lock(&phy_lock);
	if (lane)
		lane->active_ops--;
	provider->active_ops--;
	spinlock_unlock(&phy_lock);
}

static int phy_begin(phy *lane, bool cleanup, phy_provider **result)
{
	phy_provider *provider;
	int r = 0;

	if (!lane || !result)
		return EINVAL;
	spinlock_lock(&phy_lock);
	provider = lane->provider;
	if (!lane->registered || !provider || !provider->registered)
		r = EINVAL;
	else if (!cleanup && !phy_owner_can_activate(provider, lane))
		r = ENODEV;
	else if (provider->active_ops == UINT_MAX || lane->active_ops == UINT_MAX)
		r = EOVERFLOW;
	else {
		provider->active_ops++;
		lane->active_ops++;
	}
	spinlock_unlock(&phy_lock);
	if (r)
		return r;
	r = mutex_lock_uninterruptible(&provider->lock);
	if (r) {
		phy_unpin(provider, lane);
		return r;
	}
	if (!cleanup && !phy_owner_can_activate(provider, lane)) {
		mutex_unlock(&provider->lock);
		phy_unpin(provider, lane);
		return ENODEV;
	}
	*result = provider;
	return 0;
}

static void phy_end(phy_provider *provider, phy *lane)
{
	mutex_unlock(&provider->lock);
	phy_unpin(provider, lane);
}

int phy_provider_register(phy_provider *provider)
{
	phy_provider *it;
	int r = 0;

	if (!provider || !provider->dev || !provider->phys || !provider->count ||
	    provider->cells > OF_MAX_PHANDLE_ARGS)
		return EINVAL;
	spinlock_lock(&phy_lock);
	for (it = phy_providers; it; it = it->next)
		if (it == provider || it->dev == provider->dev)
			break;
	if (it || provider->registered || provider->active_ops) {
		r = EEXIST;
		goto out;
	}
	for (unsigned int i = 0; i < provider->count; i++) {
		phy *lane = provider->phys[i];

		if (!lane)
			continue;
		if (lane->registered || lane->provider || lane->get_count ||
		    lane->active_ops || lane->init_count || lane->power_count ||
		    lane->cleanup_pending) {
			r = EBUSY;
			goto out;
		}
		for (unsigned int j = 0; j < i; j++)
			if (provider->phys[j] == lane) {
				r = EINVAL;
				goto out;
			}
	}
	mutex_init(&provider->lock, "phy-provider");
	for (unsigned int i = 0; i < provider->count; i++) {
		phy *lane = provider->phys[i];

		if (!lane)
			continue;
		lane->dev = provider->dev;
		lane->provider = provider;
		lane->id = i;
		lane->consumer = NULL;
		lane->transition = 0;
		lane->registered = true;
	}
	provider->next = phy_providers;
	phy_providers = provider;
	provider->registered = true;
out:
	spinlock_unlock(&phy_lock);
	return r;
}

int phy_provider_unregister(phy_provider *provider)
{
	phy_provider **at;
	int r = 0;

	if (!provider)
		return EINVAL;
	spinlock_lock(&phy_lock);
	for (at = &phy_providers; *at && *at != provider; at = &(*at)->next)
		;
	if (!*at) {
		r = ENOENT;
		goto out;
	}
	if (provider->active_ops) {
		r = EBUSY;
		goto out;
	}
	for (unsigned int i = 0; i < provider->count; i++) {
		phy *lane = provider->phys[i];

		if (lane && (lane->get_count || lane->active_ops || lane->init_count ||
			     lane->power_count || lane->cleanup_pending)) {
			r = EBUSY;
			goto out;
		}
	}
	*at = provider->next;
	provider->next = NULL;
	provider->registered = false;
	for (unsigned int i = 0; i < provider->count; i++)
		if (provider->phys[i]) {
			provider->phys[i]->registered = false;
			provider->phys[i]->provider = NULL;
			provider->phys[i]->consumer = NULL;
		}
out:
	spinlock_unlock(&phy_lock);
	return r;
}

static phy *phy_resolve_args(device *consumer, const of_phandle_args *args,
			     const char *property)
{
	phy_provider *provider;
	device *provider_dev;
	phy *lane = NULL, *direct = NULL;
	fdt tree;
	int r = EPROBE_DEFER;

	if (!consumer || !args || !property || args->args_count < 0 ||
	    args->args_count > OF_MAX_PHANDLE_ARGS)
		EPRET(EINVAL);
	tree = of_node_get_fdt((of_node *)&args->node);
	provider_dev = device_find_by_node(tree, args->node.node);
	spinlock_lock(&phy_lock);
	for (provider = phy_providers; provider; provider = provider->next) {
		if (!provider->registered || !phy_owner_ready(provider))
			continue;
		if (provider_dev && provider->dev == provider_dev)
			break;
		if (of_node_get_fdt(&provider->dev->of) != tree)
			continue;
		for (unsigned int i = 0; i < provider->count; i++) {
			phy *candidate = provider->phys[i];

			if (candidate && candidate->of_node_valid &&
			    candidate->of_node == args->node.node) {
				direct = candidate;
				break;
			}
		}
		if (direct)
			break;
	}
	if (provider) {
		if (provider->active_ops == UINT_MAX)
			r = EOVERFLOW;
		else {
			provider->active_ops++;
			r = 0;
		}
	}
	spinlock_unlock(&phy_lock);
	if (r) {
		if (r == EPROBE_DEFER)
			device_defer_supplier(consumer, &args->node, property);
		EPRET(r);
	}
	r = mutex_lock_uninterruptible(&provider->lock);
	if (r) {
		phy_unpin(provider, NULL);
		EPRET(r);
	}
	if (!phy_owner_ready(provider)) {
		r = EPROBE_DEFER;
		goto out;
	}
	if (provider->count == 1 && provider->phys[0] &&
	    provider->phys[0]->get_count && provider->phys[0]->consumer != consumer) {
		r = EBUSY;
		goto out;
	}
	lane = direct;
	if (!lane) {
		phy_xlate_fn xlate = provider->xlate ? provider->xlate : phy_simple_xlate;

		errno = 0;
		lane = xlate(provider, args->args, (unsigned int)args->args_count);
		if (!lane) {
			r = errno ? errno : EPROBE_DEFER;
			goto out;
		}
	}
	for (unsigned int i = 0; i < provider->count; i++)
		if (provider->phys[i] == lane) {
			if (!lane->registered || lane->provider != provider)
				r = ENODEV;
			else if (lane->get_count && lane->consumer != consumer)
				r = EBUSY;
			else if (lane->get_count == UINT_MAX)
				r = EOVERFLOW;
			else {
				spinlock_lock(&phy_lock);
				lane->get_count++;
				lane->consumer = consumer;
				spinlock_unlock(&phy_lock);
				r = 0;
			}
			goto out;
		}
	r = EINVAL;
out:
	mutex_unlock(&provider->lock);
	phy_unpin(provider, NULL);
	if (r) {
		if (r == EPROBE_DEFER)
			device_defer_supplier(consumer, &args->node, property);
		EPRET(r);
	}
	return lane;
}

int phy_mark_cleanup_pending(phy *lane, unsigned int phases)
{
	int r = 0;

	if (!lane || !phases || (phases & ~(PHY_CLEANUP_INIT | PHY_CLEANUP_POWER)))
		return EINVAL;
	spinlock_lock(&phy_lock);
	if (!lane->registered || !lane->provider || !lane->active_ops ||
	    (lane->transition & phases) != phases)
		r = EBUSY;
	else if (!lane->ops || ((phases & PHY_CLEANUP_INIT) && !lane->ops->exit_checked) ||
		 ((phases & PHY_CLEANUP_POWER) && !lane->ops->power_off_checked))
		r = ENOTSUP;
	else
		lane->cleanup_pending |= phases;
	spinlock_unlock(&phy_lock);
	return r;
}

bool phy_cleanup_pending(phy *lane, unsigned int phases)
{
	bool pending;

	if (!lane)
		return false;
	spinlock_lock(&phy_lock);
	pending = !!(lane->cleanup_pending & phases);
	spinlock_unlock(&phy_lock);
	return pending;
}

int phy_put_checked(phy *lane)
{
	phy_provider *provider;
	int r;

	if (!lane)
		return 0;
	r = phy_begin(lane, true, &provider);
	if (r)
		return r;
	spinlock_lock(&phy_lock);
	if (!lane->get_count)
		r = EINVAL;
	else if (lane->get_count == 1 && (lane->init_count || lane->power_count ||
		 lane->cleanup_pending || lane->active_ops > 1))
		r = EBUSY;
	else {
		if (!--lane->get_count)
			lane->consumer = NULL;
		r = 0;
	}
	spinlock_unlock(&phy_lock);
	phy_end(provider, lane);
	return r;
}

void phy_put(phy *lane)
{
	(void)phy_put_checked(lane);
}

int phy_init(phy *lane)
{
	phy_provider *provider;
	int r;

	r = phy_begin(lane, false, &provider);
	if (r)
		return r;
	if (lane->cleanup_pending)
		r = EBUSY;
	else if (lane->init_count == UINT_MAX)
		r = EOVERFLOW;
	else {
		lane->transition = PHY_CLEANUP_INIT;
		r = 0;
		if (!lane->init_count && lane->ops && lane->ops->init)
			r = lane->ops->init(lane);
		lane->transition = 0;
		if (!r && (lane->cleanup_pending & PHY_CLEANUP_INIT))
			r = EIO;
		if (!r)
			lane->init_count++;
	}
	phy_end(provider, lane);
	return r;
}

int phy_exit_checked(phy *lane)
{
	phy_provider *provider;
	int r;

	if (!lane)
		return 0;
	r = phy_begin(lane, true, &provider);
	if (r)
		return r;
	if (lane->init_count <= 1 &&
	    (lane->power_count || (lane->cleanup_pending & PHY_CLEANUP_POWER))) {
		r = EBUSY;
		goto out;
	}
	r = 0;
	if (lane->init_count == 1 || (lane->cleanup_pending & PHY_CLEANUP_INIT)) {
		if (lane->ops && lane->ops->exit_checked)
			r = lane->ops->exit_checked(lane);
		else if (lane->ops && lane->ops->exit)
			lane->ops->exit(lane);
	}
	if (r) {
		spinlock_lock(&phy_lock);
		lane->cleanup_pending |= PHY_CLEANUP_INIT;
		spinlock_unlock(&phy_lock);
	}
	if (!r) {
		if (lane->init_count)
			lane->init_count--;
		spinlock_lock(&phy_lock);
		lane->cleanup_pending &= ~PHY_CLEANUP_INIT;
		spinlock_unlock(&phy_lock);
	}
out:
	phy_end(provider, lane);
	return r;
}

void phy_exit(phy *lane)
{
	(void)phy_exit_checked(lane);
}

int phy_power_on(phy *lane)
{
	phy_provider *provider;
	int r;

	r = phy_begin(lane, false, &provider);
	if (r)
		return r;
	if (lane->cleanup_pending)
		r = EBUSY;
	else if (lane->power_count == UINT_MAX)
		r = EOVERFLOW;
	else {
		lane->transition = PHY_CLEANUP_POWER;
		r = 0;
		if (!lane->power_count && lane->ops && lane->ops->power_on)
			r = lane->ops->power_on(lane);
		lane->transition = 0;
		if (!r && (lane->cleanup_pending & PHY_CLEANUP_POWER))
			r = EIO;
		if (!r)
			lane->power_count++;
	}
	phy_end(provider, lane);
	return r;
}

int phy_power_off_checked(phy *lane)
{
	phy_provider *provider;
	int r;

	if (!lane)
		return 0;
	r = phy_begin(lane, true, &provider);
	if (r)
		return r;
	r = 0;
	if (lane->power_count == 1 || (lane->cleanup_pending & PHY_CLEANUP_POWER)) {
		if (lane->ops && lane->ops->power_off_checked)
			r = lane->ops->power_off_checked(lane);
		else if (lane->ops && lane->ops->power_off)
			lane->ops->power_off(lane);
	}
	if (r) {
		spinlock_lock(&phy_lock);
		lane->cleanup_pending |= PHY_CLEANUP_POWER;
		spinlock_unlock(&phy_lock);
	}
	if (!r) {
		if (lane->power_count)
			lane->power_count--;
		spinlock_lock(&phy_lock);
		lane->cleanup_pending &= ~PHY_CLEANUP_POWER;
		spinlock_unlock(&phy_lock);
	}
	phy_end(provider, lane);
	return r;
}

void phy_power_off(phy *lane)
{
	(void)phy_power_off_checked(lane);
}

int phy_set_mode(phy *lane, phy_mode mode, unsigned int submode)
{
	phy_provider *provider;
	int r;

	if (mode == PHY_MODE_INVALID)
		return EINVAL;
	r = phy_begin(lane, false, &provider);
	if (r)
		return r;
	if (lane->cleanup_pending)
		r = EBUSY;
	else {
		r = lane->ops && lane->ops->set_mode ? lane->ops->set_mode(lane, mode, submode) : 0;
		if (!r) {
			lane->mode = mode;
			lane->submode = submode;
		}
	}
	phy_end(provider, lane);
	return r;
}

int phy_apply_usb_config(phy *lane, unsigned *generation, bool *retrain)
{
	phy_provider *provider;
	int r;

	r = phy_begin(lane, false, &provider);
	if (r)
		return r;
	if (lane->cleanup_pending)
		r = EBUSY;
	else if (!lane->ops || !lane->ops->apply_usb_config || !lane->ops->finish_usb_config)
		r = ENOTSUP;
	else
		r = lane->ops->apply_usb_config(lane, generation, retrain);
	phy_end(provider, lane);
	return r;
}

int phy_finish_usb_config(phy *lane, bool commit)
{
	phy_provider *provider;
	int r = phy_begin(lane, true, &provider);

	if (r)
		return r;
	r = lane->ops && lane->ops->finish_usb_config ?
		lane->ops->finish_usb_config(lane, commit) : ENOTSUP;
	phy_end(provider, lane);
	return r;
}

int phy_configure(phy *lane, const void *options)
{
	phy_provider *provider;
	int r;

	if (!options)
		return EINVAL;
	r = phy_begin(lane, false, &provider);
	if (r)
		return r;
	if (lane->cleanup_pending)
		r = EBUSY;
	else
		r = lane->ops && lane->ops->configure ?
			lane->ops->configure(lane, options) : ENOTSUP;
	phy_end(provider, lane);
	return r;
}

static phy*phy_get_int(device*consumer,const char*name,bool optional){
	of_phandle_args args;
	fdt tree;
	int index=0,r;
	if(unlikely(!consumer))EPRET(EINVAL);
	if(name){
		tree=of_node_get_fdt(&consumer->of);
		if(!tree)EPRET(ENODEV);
		index=fdt_stringlist_search(tree,consumer->of.node,"phy-names",name);
		if(index<0){
			if(optional){
				errno=0;
				return NULL;
			}
			EPRET(ENOENT);
		}
	}
	r=of_parse_phandle_with_args(&consumer->of,"phys","#phy-cells",index,&args);
	if(r){
		if(optional&&(r==ENOENT||r==ENODEV)){
			errno=0;
			return NULL;
		}
		EPRET(r);
	}
	return phy_resolve_args(consumer, &args, "phys");
}

phy*phy_get(device*consumer,const char*name){
	return phy_get_int(consumer,name,false);
}

phy*phy_get_optional(device*consumer,const char*name){
	return phy_get_int(consumer,name,true);
}

phy*phy_get_fixed(device*consumer,const char*property,unsigned index,unsigned cells){
	return phy_get_fixed_from_node(consumer,consumer?&consumer->of:NULL,property,index,cells);
}

phy*phy_get_fixed_from_node(device*consumer,of_node*node,const char*property,unsigned index,unsigned cells){
	of_phandle_args args;
	int r;
	if(unlikely(!consumer||!node||!property||index>INT_MAX||cells>OF_MAX_PHANDLE_ARGS))EPRET(EINVAL);
	if((r=of_parse_phandle_with_fixed_args(node,property,(int)cells,(int)index,&args))!=0)EPRET(r);
	return phy_resolve_args(consumer, &args, property);
}
