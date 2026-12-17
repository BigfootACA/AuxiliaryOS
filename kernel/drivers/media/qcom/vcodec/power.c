// SPDX-License-Identifier: GPL-2.0-only
/*
 * Load model, OPP and bandwidth selection, and the power-on and power-off
 * order around the VPU sequences (design §11). The idle power collapse
 * (core.c) powers the VPU down with vcodec_power_off() after the collapse
 * handshake and up again with vcodec_power_on() before the boot registers
 * are rewritten; nothing here polls (review item 6).
 */
#define TAG "qcom-vcodec"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/interconnect.h>
#include<kernel/power/power_domain.h>
#include"vcodec-internal.h"

uint64_t vcodec_load_mbps(const vcodec_load*load){
	if(!load)return 0;
	return (uint64_t)((load->width+15U)/16U)*((load->height+15U)/16U)*load->fps;
}

/*
 * Core cycles per second one session needs.
 * gen2: iris_vpu3x_vpu4x_calculate_frequency (iris/iris_vpu_common.c:479)
 * with the table's pipes and the default two-stage pipeline; the coded
 * stream stands in for fps times the largest input buffer.
 * gen1: calculate_inst_freq (venus/pm_helpers.c:1201) with the
 * per-macroblock cycles of venus/hfi_platform_v4.c:395.
 */
uint64_t vcodec_load_hz(const vcodec_soc*soc,const vcodec_load*load){
	uint64_t mbps=vcodec_load_mbps(load),vpp,vsp;
	if(!soc||!mbps)return 0;
	if(soc->hfi==VCODEC_HFI_GEN2){
		uint64_t pipes=soc->num_vpp?:1U,fw=(uint64_t)load->fps*soc->mb_cycles_fw;
		uint64_t fw_vpp=(uint64_t)load->fps*soc->mb_cycles_fw_vpp;
		uint32_t per_mb=load->direction==VCODEC_ENCODE?soc->mb_cycles_vpp_enc:soc->mb_cycles_vpp_dec;
		vpp=mbps*per_mb/pipes;
		vpp+=MAX(vpp/20U,fw_vpp);
		if(pipes>1U)vpp+=vpp*59U/1000U;
		vpp+=vpp*5U/100U;
		vsp=load->bitrate/2U*21U/20U;
		return MAX(MAX(vpp,vsp),fw);
	}
	vpp=mbps*(load->direction==VCODEC_ENCODE?soc->mb_cycles_vpp_enc:soc->mb_cycles_vpp_dec);
	vpp+=vpp/20U;
	vsp=mbps*soc->mb_cycles_vsp+load->bitrate*10U/7U;
	return MAX(vpp,vsp);
}

/* The lowest rate that carries hz; the highest when none does; 0 without a table. */
uint64_t vcodec_pick_rate(const vcodec_opp_table*table,uint64_t hz){
	if(!table||!table->count)return 0;
	for(unsigned i=0;i<table->count;i++)if(table->opp[i].hz>=hz)return table->opp[i].hz;
	return table->opp[table->count-1].hz;
}

/*
 * The smallest row whose load covers mbps, else the largest row, as
 * mbs_to_bw (venus/pm_helpers.c:193) and iris_calc_bw (iris/iris_power.c)
 * walk their descending tables. Values are interconnect units, as Linux
 * passes them to icc_set_bw().
 */
void vcodec_pick_bw(const vcodec_soc*soc,unsigned direction,uint64_t mbps,uint32_t*avg_kbps,uint32_t*peak_kbps){
	const vcodec_bw*table=soc?(direction==VCODEC_ENCODE?soc->bw_enc:soc->bw_dec):NULL;
	const vcodec_bw*fit=NULL,*largest=NULL;
	*avg_kbps=*peak_kbps=0;
	if(!table||!mbps)return;
	for(const vcodec_bw*row=table;row->load_mbps;row++){
		if(!largest||row->load_mbps>largest->load_mbps)largest=row;
		if(row->load_mbps>=mbps&&(!fit||row->load_mbps<fit->load_mbps))fit=row;
	}
	if(!fit)fit=largest;
	if(fit)*avg_kbps=fit->avg_kbps,*peak_kbps=fit->peak_kbps;
}

static int set_levels(vcodec_core*core,const vcodec_opp*opp){
	vcodec_resources*res=core->res;
	int first=0;
	for(unsigned i=0;i<res->names.nopp&&i<res->opps.levels;i++){
		int r=ENOENT;
		if(res->opp_domain[i])r=power_domain_set_performance_state(res->opp_domain[i],opp?opp->level[i]:0);
		if(r&&!first)first=r;
	}
	return first;
}

static int set_rates(vcodec_core*core,uint64_t hz){
	vcodec_resources*res=core->res;
	for(const char*const*name=core->soc->rate_clocks;name&&*name;name++){
		for(unsigned i=0;i<res->names.nclocks;i++){
			int r;
			if(strcmp(core->soc->clocks[i],*name)||!res->clock[i])continue;
			if((r=clk_set_rate(res->clock[i],hz))){
				dev_warn(core->dev,"clock %s at %"FMT_U64" Hz: %s",res->names.clock[i],hz,strerror(r));
				return r;
			}
		}
	}
	return 0;
}

static const vcodec_opp*opp_of(vcodec_resources*res,uint64_t hz){
	for(unsigned i=0;hz&&i<res->opps.count;i++)if(res->opps.opp[i].hz==hz)return &res->opps.opp[i];
	return NULL;
}

/*
 * Raise the rail levels before the rate, lower them after it. A step that
 * fails puts back what the steps before it changed, so the rails never
 * stay below the rate the clocks run at.
 */
static int apply_rate(vcodec_core*core,uint64_t want){
	vcodec_resources*res=core->res;
	const vcodec_opp*opp,*old;
	uint64_t hz;
	int r;
	if(!res||!(hz=vcodec_pick_rate(&res->opps,want)))return 0;
	opp=opp_of(res,hz);
	old=opp_of(res,res->rate_hz);
	if(hz>=res->rate_hz){
		if((r=set_levels(core,opp)))goto levels;
		if((r=set_rates(core,hz))){
			if(res->rate_hz)(void)set_rates(core,res->rate_hz);
			goto levels;
		}
	}else{
		if((r=set_rates(core,hz)))goto rates;
		if((r=set_levels(core,opp)))goto rates;
	}
	res->rate_hz=hz;
	return 0;
rates:
	(void)set_rates(core,res->rate_hz);
levels:
	(void)set_levels(core,old);
	return r;
}

static void drop_rate(vcodec_core*core){
	if(!core->res)return;
	(void)set_levels(core,NULL);
	core->res->rate_hz=0;
}

/* The table's vote, video-mem following the sessions once they report a load. */
static int vote_icc(vcodec_core*core,bool on){
	vcodec_resources*res=core->res;
	int first=0;
	if(!res)return 0;
	for(unsigned i=0;i<res->names.nicc;i++){
		const vcodec_icc*icc=&core->soc->icc[i];
		uint32_t avg=on?icc->avg_kbps:0,peak=on?icc->peak_kbps:0;
		int r;
		if(on&&!strcmp(icc->name,"video-mem")&&(core->vote.avg_kbps||core->vote.peak_kbps)){
			avg=core->vote.avg_kbps,peak=core->vote.peak_kbps;
			if(icc->peak_kbps)avg=MIN(avg,icc->peak_kbps),peak=MIN(peak,icc->peak_kbps);
		}
		if(!res->icc[i])continue;
		if((r=icc_set_bw(res->icc[i],avg,peak))&&!first)first=r;
	}
	return first;
}

/*
 * Bandwidth first, then the rate, then the VPU's own order
 * (iris_vpu_power_on). With rail levels to vote the boot runs at the
 * highest rate, as Linux iris does; without them, at the lowest, which
 * needs no rail above the minimum.
 */
int vcodec_power_on(vcodec_core*core){
	uint64_t boot_hz;
	int r;
	if(!core||!core->soc||!core->vpu)return EINVAL;
	if(core->powered)return 0;
	boot_hz=core->res&&core->res->opps.levels?UINT64_MAX:0;
	if((r=vote_icc(core,true))||(r=apply_rate(core,boot_hz)))goto fail;
	if((r=core->vpu->power_on(core)))goto fail;
	core->powered=true;
	return 0;
fail:
	drop_rate(core);
	(void)vote_icc(core,false);
	return r;
}

/* The performance vote goes before the clocks and domains (iris_vpu_power_off, venus core_power_v4). */
void vcodec_power_off(vcodec_core*core){
	if(!core||!core->powered)return;
	drop_rate(core);
	core->vpu->power_off(core);
	(void)vote_icc(core,false);
	core->powered=false;
}

int vcodec_power_scale(vcodec_core*core){
	int r;
	if(!core)return EINVAL;
	if(!core->powered)return 0;
	if((r=apply_rate(core,core->vote.hz)))return r;
	return vote_icc(core,true);
}

/* Sum what the sessions ask; applied now when powered, else at the next scale. */
int vcodec_power_set_load(vcodec_core*core,const vcodec_load*loads,size_t count){
	vcodec_vote vote={0};
	if(!core||(count&&!loads))return EINVAL;
	for(size_t i=0;i<count;i++){
		uint32_t avg,peak;
		vote.hz+=vcodec_load_hz(core->soc,&loads[i]);
		vcodec_pick_bw(core->soc,loads[i].direction,vcodec_load_mbps(&loads[i]),&avg,&peak);
		vote.avg_kbps+=avg,vote.peak_kbps+=peak;
	}
	core->vote=vote;
	return vcodec_power_scale(core);
}
