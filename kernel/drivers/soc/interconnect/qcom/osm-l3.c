/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm OSM/EPSS L3 interconnect provider, derived from Linux mainline.
 */

#define TAG "qcom-osm-l3"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/interconnect.h>

#include "osm-l3.h"

#define QCOM_L3_LUT_SRC_SHIFT 30U
#define QCOM_L3_LUT_SRC_MASK 3U
#define QCOM_L3_LUT_L_MASK 0xffU
#define QCOM_L3_CLOCK_HW_DIV 2U

#define QCOM_L3_MASTER 0U
#define QCOM_L3_SLAVE 1U
#define QCOM_L3_NUM_NODES 2U

typedef struct qcom_l3_desc{
	uint32_t lut_row_size;
	uint32_t reg_freq_lut;
	uint32_t reg_perf_state;
	uint16_t buswidth;
}qcom_l3_desc;

typedef struct qcom_l3_node{
	uint16_t buswidth;
	uint8_t id;
}qcom_l3_node;

typedef struct qcom_l3_request{
	const icc_path*cookie;
	uint32_t peak;
	struct qcom_l3_request*next;
}qcom_l3_request;

typedef struct qcom_l3_provider{
	device*dev;
	const qcom_l3_desc*desc;
	uint8_t*base;
	uint64_t lut[QCOM_L3_LUT_MAX_ENTRIES];
	size_t max_state;
	uint32_t current_state;
	qcom_l3_node node[QCOM_L3_NUM_NODES];
	void*nodes[QCOM_L3_NUM_NODES];
	icc_provider provider;
	qcom_l3_request*requests;
	mutex lock;
	bool registered;
}qcom_l3_provider;

static const qcom_l3_desc qcom_osm_l3_desc={
	.lut_row_size=QCOM_OSM_LUT_ROW_SIZE,
	.reg_freq_lut=QCOM_OSM_REG_FREQ_LUT,
	.reg_perf_state=QCOM_OSM_REG_PERF_STATE,
	.buswidth=16,
};

static const qcom_l3_desc qcom_epss_l3_perf_desc={
	.lut_row_size=QCOM_EPSS_LUT_ROW_SIZE,
	.reg_freq_lut=QCOM_EPSS_REG_FREQ_LUT,
	.reg_perf_state=QCOM_EPSS_REG_PERF_STATE,
	.buswidth=32,
};

static const qcom_l3_desc qcom_epss_l3_vote_desc={
	.lut_row_size=QCOM_EPSS_LUT_ROW_SIZE,
	.reg_freq_lut=QCOM_EPSS_REG_FREQ_LUT,
	.reg_perf_state=QCOM_EPSS_REG_L3_VOTE,
	.buswidth=32,
};

static of_match qcom_osm_l3_of_match[]={
	{.compatible="qcom,epss-l3",.data=&qcom_epss_l3_vote_desc},
	{.compatible="qcom,osm-l3",.data=&qcom_osm_l3_desc},
	{.compatible="qcom,sa8775p-epss-l3",.data=&qcom_epss_l3_perf_desc},
	{.compatible="qcom,sc7180-osm-l3",.data=&qcom_osm_l3_desc},
	{.compatible="qcom,sc7280-epss-l3",.data=&qcom_epss_l3_perf_desc},
	{.compatible="qcom,sdm845-osm-l3",.data=&qcom_osm_l3_desc},
	{.compatible="qcom,sm8150-osm-l3",.data=&qcom_osm_l3_desc},
	{.compatible="qcom,sc8180x-osm-l3",.data=&qcom_osm_l3_desc},
	{.compatible="qcom,sm8250-epss-l3",.data=&qcom_epss_l3_perf_desc},
	{},
};

uint32_t qcom_l3_peak_max(const uint32_t*peaks,size_t count){
	uint32_t peak=0;
	for(size_t i=0;i<count;i++)if(peaks[i]>peak)peak=peaks[i];
	return peak;
}

uint32_t qcom_l3_state_for(
	const uint64_t*lut,size_t max_state,size_t buswidth,uint32_t peak
){
	uint64_t rate=(uint64_t)peak*1000U;
	uint32_t state=0;
	if(buswidth)rate/=buswidth;
	while((size_t)state+1U<max_state&&lut[state]<rate)state++;
	return state;
}

static uint32_t qcom_l3_aggregate_peak(const qcom_l3_provider*l3){
	uint32_t peak=0;
	for(
		const qcom_l3_request*request=l3->requests;request;
		request=request->next
	)if(request->peak>peak)peak=request->peak;
	return peak;
}

static int qcom_l3_set(
	icc_provider*provider,const icc_path*cookie,
	const icc_endpoint*source,const icc_endpoint*destination,
	uint32_t average,uint32_t peak,bool releasing
){
	qcom_l3_provider*l3=provider?provider->data:NULL;
	qcom_l3_request**at,*request=NULL;
	bool invalid;
	uint32_t state;
	int r;
	(void)average;
	invalid=!l3||!cookie||!source||!destination||source->provider!=provider||destination->provider!=provider||
		source->node!=&l3->node[QCOM_L3_MASTER]||destination->node!=&l3->node[QCOM_L3_SLAVE];
	if(unlikely(invalid))return EINVAL;
	if((r=mutex_lock(&l3->lock))!=0)return r;
	for(at=&l3->requests;*at&&(*at)->cookie!=cookie;at=&(*at)->next);
	if(*at)request=*at;
	if(releasing||(!average&&!peak)){
		if(request)*at=request->next;
	}else if(request)request->peak=peak;
	else{
		if(!(request=zalloc(sizeof(*request)))){
			mutex_unlock(&l3->lock);
			return ENOMEM;
		}
		request->cookie=cookie;
		request->peak=peak;
		request->next=l3->requests;
		l3->requests=request;
	}
	state=qcom_l3_state_for(
		l3->lut,l3->max_state,l3->node[QCOM_L3_MASTER].buswidth,
		qcom_l3_aggregate_peak(l3)
	);
	if(state!=l3->current_state){
		mmio_write32(l3->base+l3->desc->reg_perf_state,state);
		l3->current_state=state;
	}
	mutex_unlock(&l3->lock);
	if((releasing||(!average&&!peak))&&request)free(request);
	return 0;
}

static int qcom_l3_read_clock(device*dev,const char*name,uint64_t*rate){
	clk*clock;
	if(unlikely(!dev||!name||!rate))return EINVAL;
	if(!(clock=clk_get(dev,name)))return errno?:EPROBE_DEFER;
	*rate=clk_get_rate(clock);
	clk_put(clock);
	return *rate?0:EINVAL;
}

static uint32_t qcom_l3_mmio_read(void*context,uint32_t offset){
	return mmio_read32((uint8_t*)context+offset);
}

int qcom_l3_lut_parse(
	uint64_t*lut,size_t capacity,size_t*max_state,uint64_t xo,uint64_t alternate,
	qcom_l3_lut_read read,void*context,uint32_t reg,uint32_t row_size
){
	uint64_t frequency=0,previous=0;
	uint32_t info,source,lval;
	if(!lut||!capacity||!max_state||!read||!row_size||!xo)return EINVAL;
	*max_state=0;
	for(size_t i=0;i<capacity;i++){
		if((uint64_t)reg+(uint64_t)i*row_size>UINT32_MAX)return EOVERFLOW;
		info=read(context,reg+(uint32_t)i*row_size);
		source=(info>>QCOM_L3_LUT_SRC_SHIFT)&QCOM_L3_LUT_SRC_MASK;
		lval=info&QCOM_L3_LUT_L_MASK;
		if(source&&lval>UINT64_MAX/xo)return EOVERFLOW;
		frequency=source?xo*lval:alternate;
		if(i&&frequency==previous){
			*max_state=i;
			break;
		}
		lut[i]=frequency;
		previous=frequency;
	}
	if(!*max_state)*max_state=capacity;
	return *max_state&&lut[0]?0:ENODEV;
}

int qcom_l3_layout_range(
	uint32_t reg_freq_lut,uint32_t row_size,uint32_t reg_perf_state,
	size_t*required
){
	uint64_t last;
	if(!required||!row_size)return EINVAL;
	last=MAX((uint64_t)reg_freq_lut+
		(uint64_t)(QCOM_L3_LUT_MAX_ENTRIES-1U)*row_size,reg_perf_state);
	if(last>UINT32_MAX-sizeof(uint32_t))return EOVERFLOW;
	*required=(size_t)last+sizeof(uint32_t);
	return 0;
}

bool qcom_l3_enabled(uint32_t enable){
	return !!(enable&1U);
}

static int qcom_l3_probe(device*dev){
	qcom_l3_provider*l3;
	const qcom_l3_desc*desc;
	uint64_t xo,alternate;
	size_t required;
	int r;
	if(unlikely(!dev||(l3=dev->data)==NULL||!dev->of.match||!dev->res||dev->res->next))return EINVAL;
	desc=dev->of.match->data;
	if(unlikely(!desc||!dev->res->base||dev->res->base>(uint64_t)(uintptr_t)-1))return EINVAL;
	if((r=qcom_l3_layout_range(
		desc->reg_freq_lut,desc->lut_row_size,desc->reg_perf_state,&required
	))!=0)return r;
	if(dev->res->length<required)return ERANGE;
	memzero(l3,sizeof(*l3));
	l3->dev=dev;
	l3->desc=desc;
	l3->base=(uint8_t*)(uintptr_t)dev->res->base;
	mutex_init(&l3->lock,"qcom-l3");
	if(!qcom_l3_enabled(mmio_read32(l3->base+QCOM_L3_REG_ENABLE)))return ENODEV;
	if((r=qcom_l3_read_clock(dev,"xo",&xo))!=0)return r;
	if((r=qcom_l3_read_clock(dev,"alternate",&alternate))!=0)return r;
	alternate/=QCOM_L3_CLOCK_HW_DIV;
	if(!alternate)return EINVAL;
	if((r=qcom_l3_lut_parse(
		l3->lut,ARRAY_SIZE(l3->lut),&l3->max_state,xo,alternate,
		qcom_l3_mmio_read,l3->base,desc->reg_freq_lut,desc->lut_row_size
	))!=0)return r;
	l3->node[QCOM_L3_MASTER]=(qcom_l3_node){
		.buswidth=desc->buswidth,
		.id=QCOM_L3_MASTER,
	};
	l3->node[QCOM_L3_SLAVE]=(qcom_l3_node){
		.buswidth=desc->buswidth,
		.id=QCOM_L3_SLAVE,
	};
	l3->nodes[QCOM_L3_MASTER]=&l3->node[QCOM_L3_MASTER];
	l3->nodes[QCOM_L3_SLAVE]=&l3->node[QCOM_L3_SLAVE];
	l3->current_state=mmio_read32(l3->base+desc->reg_perf_state);
	if(l3->current_state>=l3->max_state)l3->current_state=UINT32_MAX;
	l3->provider=(icc_provider){
		.dev=dev,
		.xlate=icc_provider_onecell_xlate,
		.set=qcom_l3_set,
		.nodes=l3->nodes,
		.num_nodes=ARRAY_SIZE(l3->nodes),
		.data=l3,
	};
	if((r=icc_provider_register(&l3->provider))!=0)return r;
	l3->registered=true;
	dev_info(
		dev,"Qualcomm L3 interconnect ready (%zu performance states)",l3->max_state
	);
	return 0;
}

static int qcom_l3_remove(device*dev){
	qcom_l3_provider*l3=dev?dev->data:NULL;
	qcom_l3_request*request;
	int r;
	if(unlikely(!l3))return EINVAL;
	if(!l3->registered)return ENOENT;
	if((r=icc_provider_unregister(&l3->provider))!=0)return r;
	l3->registered=false;
	while((request=l3->requests)){
		l3->requests=request->next;
		free(request);
	}
	return 0;
}

static driver qcom_osm_l3_driver={
	.id="qcom-osm-l3",
	.name="Qualcomm OSM/EPSS L3 Interconnect",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_l3_provider),
	.of=qcom_osm_l3_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
	.probe=qcom_l3_probe,
	.remove=qcom_l3_remove,
};

REGISTER_DRIVER(qcom_osm_l3_driver);
