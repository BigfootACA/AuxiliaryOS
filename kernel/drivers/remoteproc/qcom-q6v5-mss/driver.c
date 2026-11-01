/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-q6v5-mss"
#include"qcom-q6v5-mss.h"

static void mss_free_firmware_names(qcom_mss*mss){
	if(!mss)return;
	free(mss->modem_firmware_override),mss->modem_firmware_override=NULL;
	free(mss->mba_firmware_override),mss->mba_firmware_override=NULL;
}

static void mss_put_resources(qcom_mss*mss){
	if(!mss)return;
	if(mss->pdc_reset)reset_control_put(mss->pdc_reset),mss->pdc_reset=NULL;
	if(mss->mss_restart)
		reset_control_put(mss->mss_restart),mss->mss_restart=NULL;
	mss_put_power_domains(mss);
	mss_put_supplies(mss->active_supplies,&mss->active_supply_count);
	mss_put_supplies(mss->fallback_supplies,&mss->fallback_supply_count);
	mss_put_supplies(mss->proxy_supplies,&mss->proxy_supply_count);
	mss_put_clocks(mss->active_clks,&mss->active_clk_count,&mss->active_clks_enabled);
	mss_put_clocks(mss->reset_clks,&mss->reset_clk_count,&mss->reset_clks_enabled);
	mss_put_clocks(mss->proxy_clks,&mss->proxy_clk_count,&mss->proxy_clks_enabled);
}

static char*mss_firmware_name(device*dev,const char*property,unsigned index){
	char*source=of_read_string_index(&dev->of,property,index,NULL);
	char*name;
	size_t length;
	if(!source)return NULL;
	if(strchr(source,'.'))return source;
	length=strlen(source);
	name=malloc(length+sizeof(".mdt"));
	if(name){
		memcpy(name,source,length);
		memcpy(name+length,".mdt",sizeof(".mdt"));
	}
	free(source);
	return name;
}

static int mss_init_firmware_names(qcom_mss*mss){
	int count;
	if(mss->desc->downstream){
		mss->modem_firmware_override=mss_firmware_name(mss->dev,"qcom,firmware-name",0);
		if(!mss->modem_firmware_override)return errno?:EINVAL;
		mss->mba_firmware=mss->desc->mba_firmware;
		mss->modem_firmware=mss->modem_firmware_override;
		return !mss->mba_firmware||!mss->mba_firmware[0]?EINVAL:0;
	}
	count=of_count_string(&mss->dev->of,"firmware-name");
	if(count<0&&count!=-FDT_ERR_NOTFOUND)return EINVAL;
	if(!count)return EINVAL;
	if(count>0){
		mss->mba_firmware_override=of_read_string_index(&mss->dev->of,"firmware-name",0,NULL);
		if(!mss->mba_firmware_override)return ENOMEM;
	}
	if(count>1){
		mss->modem_firmware_override=of_read_string_index(&mss->dev->of,"firmware-name",1,NULL);
		if(!mss->modem_firmware_override)return ENOMEM;
	}
	mss->mba_firmware=mss->mba_firmware_override?:mss->desc->mba_firmware;
	mss->modem_firmware=mss->modem_firmware_override?:"modem.mdt";
	return !mss->mba_firmware||!mss->mba_firmware[0]||!mss->modem_firmware[0]?EINVAL:0;
}

static int mss_probe(device*dev){
	qcom_mss*mss=dev?dev->data:NULL;
	const qcom_mss_desc*desc=dev&&dev->of.match?dev->of.match->data:NULL;
	uint64_t hlos=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
	int cleanup,r;
	if(unlikely(!dev||!mss||!desc))return EINVAL;
	if((desc->need_mem_protection||desc->need_pas_mem_setup)&&!qcom_scm_is_available())return EPROBE_DEFER;
	memzero(mss,sizeof(*mss));
	mss->dev=dev,mss->desc=desc;
	device_trace_probe(dev,"mss-dma");
	if((r=dma_set_mask_and_coherent(dev,UINT32_MAX))!=0)goto fail;
	device_trace_probe(dev,"mss-firmware-names");
	if((r=mss_init_firmware_names(mss))!=0)goto fail;
	device_trace_probe(dev,"mss-registers");
	if((r=mss_init_registers(mss))!=0)goto fail;
	device_trace_probe(dev,"mss-memory");
	if((r=mss_init_memory_regions(mss))!=0)goto fail;
	device_trace_probe(dev,"mss-proxy-clocks");
	r=mss_init_clocks(mss,mss->proxy_clks,MSS_MAX_PROXY_CLOCKS,desc->proxy_clocks,&mss->proxy_clk_count);
	if(r)goto fail;
	device_trace_probe(dev,"mss-reset-clocks");
	r=mss_init_clocks(mss,mss->reset_clks,MSS_MAX_RESET_CLOCKS,desc->reset_clocks,&mss->reset_clk_count);
	if(r)goto fail;
	device_trace_probe(dev,"mss-active-clocks");
	r=mss_init_clocks(mss,mss->active_clks,MSS_MAX_ACTIVE_CLOCKS,desc->active_clocks,&mss->active_clk_count);
	if(r)goto fail;
	device_trace_probe(dev,"mss-proxy-supplies");
	r=mss_init_supplies(mss,mss->proxy_supplies,MSS_MAX_PROXY_SUPPLIES,desc->proxy_supplies,&mss->proxy_supply_count);
	if(r)goto fail;
	device_trace_probe(dev,"mss-active-supplies");
	r=mss_init_supplies(mss,mss->active_supplies,MSS_MAX_ACTIVE_SUPPLIES,desc->active_supplies,&mss->active_supply_count);
	if(r)goto fail;
	device_trace_probe(dev,"mss-power-domains");
	r=mss_init_power_domains(mss);
	if(r==ENOENT&&desc->fallback_supplies){
		mss->use_fallback_supplies=true;
		r=mss_init_supplies(mss,mss->fallback_supplies,MSS_MAX_FALLBACK_SUPPLIES,desc->fallback_supplies,&mss->fallback_supply_count);
	}
	if(r)goto fail;
	device_trace_probe(dev,"mss-resets");
	if((r=mss_init_resets(mss))!=0)goto fail;
	mss->mba_perm=hlos,mss->mpss_perm=hlos,mss->metadata_perm=hlos;
	device_trace_probe(dev,"mss-remoteproc-init");
	if((r=remoteproc_init(&mss->rproc,dev,dev->id,&mss_ops,mss->mba_firmware,mss,true))!=0)goto fail;
	mss->rproc.firmware_fallback=QCOM_FIRMWARE_PARTITION_DIR;
	mss->rproc.firmware_fallback_name=mss->desc->mba_firmware;
	device_trace_probe(dev,"mss-glink");
	if((r=qcom_glink_remoteproc_init(
		&mss->rproc,&mss->glink,"modem"
	))!=0)goto fail;
	device_trace_probe(dev,"mss-smd");
	if((r=qcom_smd_remoteproc_init(&mss->rproc,&mss->smd))!=0)goto fail;
	device_trace_probe(dev,"mss-ssr");
	if((r=qcom_ssr_remoteproc_init(&mss->rproc,&mss->ssr,"mpss"))!=0)goto fail;
	device_trace_probe(dev,"mss-q6v5-irqs");
	if((r=qcom_q6v5_init(&mss->q6v5,dev,&mss->rproc,MSS_CRASH_REASON_SMEM,"modem",mss_handover))!=0)goto fail;
	mss->q6_initialized=true;
	device_trace_probe(dev,"mss-remoteproc-register");
	if((r=remoteproc_register(&mss->rproc))!=0)goto fail;
	mss->rproc_registered=true;
	dev_info(dev,"Qualcomm MSS remote processor (%s, %s)",mss->mba_firmware,mss->modem_firmware);
	return 0;
fail:
	device_trace_probe(dev,"mss-probe-cleanup");
	if(mss->rproc_registered){
		cleanup=remoteproc_unregister(&mss->rproc);
		mss->rproc_registered=mss->rproc.registered;
		if(cleanup&&mss->rproc_registered)return cleanup;
	}
	if((cleanup=qcom_ssr_remoteproc_deinit(&mss->rproc,&mss->ssr))!=0)return cleanup;
	if((cleanup=qcom_smd_remoteproc_deinit(&mss->rproc,&mss->smd))!=0)return cleanup;
	if((cleanup=qcom_glink_remoteproc_deinit(&mss->rproc,&mss->glink))!=0)return cleanup;
	if(mss->q6_initialized){
		qcom_q6v5_deinit(&mss->q6v5);
		mss->q6_initialized=false;
	}
	device_trace_probe(dev,"mss-probe-shutdown");
	cleanup=mss_shutdown(mss);
	if(cleanup)return cleanup;
	device_trace_probe(dev,"mss-probe-release");
	mss_put_resources(mss);
	mss_unmap_memory_regions(mss);
	mss_free_firmware_names(mss);
	return r;
}

static int mss_remove(device*dev){
	qcom_mss*mss=dev?dev->data:NULL;
	int r;
	if(unlikely(!mss))return EINVAL;
	if(mss->rproc_registered){
		r=remoteproc_unregister(&mss->rproc);
		mss->rproc_registered=mss->rproc.registered;
		if(r&&mss->rproc_registered)return r;
	}
	if(mss->mba_loaded||mss->mba_booted||mss->modem_authenticated||mss->reset_released||mss->q6v5.prepared)
		if((r=mss_shutdown(mss))!=0)return r;
	if((r=qcom_ssr_remoteproc_deinit(&mss->rproc,&mss->ssr))!=0)return r;
	if((r=qcom_smd_remoteproc_deinit(&mss->rproc,&mss->smd))!=0)return r;
	if((r=qcom_glink_remoteproc_deinit(&mss->rproc,&mss->glink))!=0)return r;
	if(mss->q6_initialized){
		qcom_q6v5_deinit(&mss->q6v5);
		mss->q6_initialized=false;
	}
	if((r=mss_cleanup_metadata(mss))!=0)return r;
	mss_put_resources(mss);
	mss_unmap_memory_regions(mss);
	mss_free_firmware_names(mss);
	return 0;
}

static const qcom_mss_supply_desc supply_pll[]={
	{"pll",0,100000},{NULL,0,0},
};
static const qcom_mss_supply_desc supply_pll_mx[]={
	{"pll",0,100000},{"mx",1050000,0},{NULL,0,0},
};
static const qcom_mss_supply_desc supply_fallback_mx_cx[]={
	{"mx",1050000,0},{"cx",0,100000},{NULL,0,0},
};
static const qcom_mss_supply_desc supply_fallback_cx[]={
	{"cx",0,100000},{NULL,0,0},
};
static const qcom_mss_supply_desc supply_active_mss[]={
	{"mss",1050000,100000},{NULL,0,0},
};
static const qcom_mss_supply_desc supply_downstream_proxy[]={
	{"vdd_cx",0,100000},{"vdd_mx",0,0},{NULL,0,0},
};
static const qcom_mss_supply_desc supply_downstream_active[]={
	{"vdd_mss",0,100000},{NULL,0,0},
};

static const char*const clocks_xo[]={"xo",NULL};
static const char*const clocks_xo_pka[]={"xo","pka",NULL};
static const char*const clocks_xo_prng[]={"xo","prng",NULL};
static const char*const clocks_xo_qdss[]={"xo","qdss",NULL};
static const char*const clocks_xo_qdss_mem[]={"xo","qdss","mem",NULL};
static const char*const clocks_iface_bus_mem[]={"iface","bus","mem",NULL};
static const char*const clocks_iface_bus_snoc[]={
	"iface","bus","snoc_axi",NULL,
};
static const char*const clocks_iface_snoc[]={"iface","snoc_axi",NULL};
static const char*const clocks_mnoc_nav[]={"mnoc_axi","nav",NULL};
static const char*const clocks_iface_offline_snoc[]={
	"iface","offline","snoc_axi",NULL,
};
static const char*const clocks_iface_bus_gpll_mnoc_snoc[]={
	"iface","bus","gpll0_mss","mnoc_axi","snoc_axi",NULL,
};
static const char*const clocks_iface_bus_mem_gpll_snoc_mnoc[]={
	"iface","bus","mem","gpll0_mss","snoc_axi","mnoc_axi",NULL,
};
static const char*const clocks_bus_mem_gpll_mnoc[]={
	"bus","mem","gpll0_mss","mnoc_axi",NULL,
};
static const char*const clocks_downstream_proxy[]={"xo","prng_clk",NULL};
static const char*const clocks_downstream_reset[]={"iface_clk","snoc_axi_clk",NULL};
static const char*const clocks_downstream_active[]={"bus_clk","mem_clk","gpll0_mss_clk","mnoc_axi_clk",NULL};

static const char*const pds_cx[]={"cx",NULL};
static const char*const pds_cx_mx[]={"cx","mx",NULL};
static const char*const pds_mx_cx[]={"mx","cx",NULL};
static const char*const pds_cx_mss[]={"cx","mss",NULL};
static const char*const pds_cx_mx_mss[]={"cx","mx","mss",NULL};

static const qcom_mss_desc sc7180_mss={
	.mba_firmware="mba.mbn",
	.proxy_clocks=clocks_xo,
	.reset_clocks=clocks_iface_bus_snoc,
	.active_clocks=clocks_mnoc_nav,
	.proxy_pds=pds_cx_mx_mss,
	.version=MSS_SC7180,
	.rmb_size=MSS_RMB_FSM_SIZE,
	.need_mem_protection=true,
	.has_mba_logs=true,
	.has_spare_reg=true,
};
static const qcom_mss_desc sc7280_mss={
	.mba_firmware="mba.mbn",
	.proxy_clocks=clocks_xo_pka,
	.active_clocks=clocks_iface_offline_snoc,
	.proxy_pds=pds_cx_mss,
	.version=MSS_SC7280,
	.rmb_size=MSS_RMB_FSM_SIZE,
	.need_mem_protection=true,
	.has_mba_logs=true,
	.has_qaccept_regs=true,
	.has_ext_cntl_regs=true,
	.has_vq6=true,
};
static const qcom_mss_desc sdm660_mss={
	.mba_firmware="mba.mbn",
	.proxy_clocks=clocks_xo_qdss_mem,
	.active_clocks=clocks_iface_bus_gpll_mnoc_snoc,
	.proxy_pds=pds_cx_mx,
	.version=MSS_SDM660,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
	.need_mem_protection=true,
};
static const qcom_mss_desc sdm845_mss={
	.mba_firmware="mba.mbn",
	.proxy_clocks=clocks_xo_prng,
	.reset_clocks=clocks_iface_snoc,
	.active_clocks=clocks_bus_mem_gpll_mnoc,
	.proxy_pds=pds_cx_mx_mss,
	.version=MSS_SDM845,
	.rmb_size=MSS_RMB_ALT_RESET_SIZE,
	.need_mem_protection=true,
	.has_alt_reset=true,
};
static const qcom_mss_desc sdm845_downstream_mss={
	.mba_firmware="mba.mbn",
	.proxy_supplies=supply_downstream_proxy,
	.active_supplies=supply_downstream_active,
	.proxy_clocks=clocks_downstream_proxy,
	.reset_clocks=clocks_downstream_reset,
	.active_clocks=clocks_downstream_active,
	.version=MSS_SDM845,
	/* Downstream reset registers have separate MMIO resources. */
	.rmb_size=MSS_RMB_FSM_SIZE,
	.need_mem_protection=true,
	.has_alt_reset=true,
	.downstream=true,
};
static const qcom_mss_desc msm8998_mss={
	.mba_firmware="mba.mbn",
	.proxy_clocks=clocks_xo_qdss_mem,
	.active_clocks=clocks_iface_bus_gpll_mnoc_snoc,
	.proxy_pds=pds_cx_mx,
	.version=MSS_MSM8998,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
	.need_mem_protection=true,
};
static const qcom_mss_desc msm8996_mss={
	.mba_firmware="mba.mbn",
	.proxy_supplies=supply_pll,
	.proxy_clocks=clocks_xo_qdss,
	.active_clocks=clocks_iface_bus_mem_gpll_snoc_mnoc,
	.proxy_pds=pds_mx_cx,
	.version=MSS_MSM8996,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
	.need_mem_protection=true,
};
static const qcom_mss_desc mdm9607_mss={
	.mba_firmware="mba.mbn",
	.proxy_supplies=supply_pll,
	.proxy_clocks=clocks_xo,
	.active_clocks=clocks_iface_bus_mem,
	.proxy_pds=pds_mx_cx,
	.version=MSS_MDM9607,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
};
static const qcom_mss_desc msm8909_mss={
	.mba_firmware="mba.mbn",
	.proxy_supplies=supply_pll,
	.proxy_clocks=clocks_xo,
	.active_clocks=clocks_iface_bus_mem,
	.proxy_pds=pds_mx_cx,
	.version=MSS_MSM8909,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
};
static const qcom_mss_desc msm8916_mss={
	.mba_firmware="mba.mbn",
	.proxy_supplies=supply_pll,
	.fallback_supplies=supply_fallback_mx_cx,
	.proxy_clocks=clocks_xo,
	.active_clocks=clocks_iface_bus_mem,
	.proxy_pds=pds_mx_cx,
	.version=MSS_MSM8916,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
};
static const qcom_mss_desc msm8917_mss={
	.mba_firmware="mba.mbn",
	.proxy_supplies=supply_pll,
	.active_supplies=supply_active_mss,
	.proxy_clocks=clocks_xo,
	.active_clocks=clocks_iface_bus_mem,
	.proxy_pds=pds_cx_mx,
	.version=MSS_MSM8917,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
};
static const qcom_mss_desc msm8937_mss={
	.mba_firmware="mba.mbn",
	.proxy_supplies=supply_pll,
	.active_supplies=supply_active_mss,
	.proxy_clocks=clocks_xo,
	.active_clocks=clocks_iface_bus_mem,
	.proxy_pds=pds_cx_mx,
	.version=MSS_MSM8937,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
	.need_pas_mem_setup=true,
};
static const qcom_mss_desc msm8940_mss={
	.mba_firmware="mba.mbn",
	.proxy_supplies=supply_pll,
	.active_supplies=supply_active_mss,
	.proxy_clocks=clocks_xo,
	.active_clocks=clocks_iface_bus_mem,
	.proxy_pds=pds_cx_mx,
	.version=MSS_MSM8940,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
	.need_pas_mem_setup=true,
};
static const qcom_mss_desc msm8953_mss={
	.mba_firmware="mba.mbn",
	.proxy_supplies=supply_pll,
	.proxy_clocks=clocks_xo,
	.active_clocks=clocks_iface_bus_mem,
	.proxy_pds=pds_cx_mx_mss,
	.version=MSS_MSM8953,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
	.need_pas_mem_setup=true,
};
static const qcom_mss_desc msm8974_mss={
	.mba_firmware="mba.b00",
	.proxy_supplies=supply_pll_mx,
	.fallback_supplies=supply_fallback_cx,
	.active_supplies=supply_active_mss,
	.proxy_clocks=clocks_xo,
	.active_clocks=clocks_iface_bus_mem,
	.proxy_pds=pds_cx,
	.version=MSS_MSM8974,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
};
static const qcom_mss_desc msm8226_mss={
	.mba_firmware="mba.b00",
	.proxy_supplies=supply_pll_mx,
	.proxy_clocks=clocks_xo,
	.active_clocks=clocks_iface_bus_mem,
	.proxy_pds=pds_cx,
	.version=MSS_MSM8226,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
	.has_ext_bhs_reg=true,
};
static const qcom_mss_desc msm8926_mss={
	.mba_firmware="mba.b00",
	.proxy_supplies=supply_pll_mx,
	.active_supplies=supply_active_mss,
	.proxy_clocks=clocks_xo,
	.active_clocks=clocks_iface_bus_mem,
	.proxy_pds=pds_cx,
	.version=MSS_MSM8926,
	.rmb_size=MSS_RMB_LEGACY_SIZE,
};

static of_match mss_matches[]={
	{"qcom,pil-q6v55-mss",&sdm845_downstream_mss},
	{"qcom,q6v5-pil",&msm8916_mss},
	{"qcom,mdm9607-mss-pil",&mdm9607_mss},
	{"qcom,msm8226-mss-pil",&msm8226_mss},
	{"qcom,msm8909-mss-pil",&msm8909_mss},
	{"qcom,msm8916-mss-pil",&msm8916_mss},
	{"qcom,msm8917-mss-pil",&msm8917_mss},
	{"qcom,msm8926-mss-pil",&msm8926_mss},
	{"qcom,msm8937-mss-pil",&msm8937_mss},
	{"qcom,msm8940-mss-pil",&msm8940_mss},
	{"qcom,msm8953-mss-pil",&msm8953_mss},
	{"qcom,msm8974-mss-pil",&msm8974_mss},
	{"qcom,msm8996-mss-pil",&msm8996_mss},
	{"qcom,msm8998-mss-pil",&msm8998_mss},
	{"qcom,sc7180-mss-pil",&sc7180_mss},
	{"qcom,sc7280-mss-pil",&sc7280_mss},
	{"qcom,sdm660-mss-pil",&sdm660_mss},
	{"qcom,sdm845-mss-pil",&sdm845_mss},
	{NULL,NULL},
};

static driver mss_driver={
	.id="qcom-q6v5-mss",
	.name="Qualcomm MSS remote processor",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_mss),
	.features={.mmio=true,.irq=true},
	.probe=mss_probe,
	.remove=mss_remove,
	.of=mss_matches,
};

REGISTER_DRIVER(mss_driver);
