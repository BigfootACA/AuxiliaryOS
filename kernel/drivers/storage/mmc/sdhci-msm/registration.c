/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SDCC variant data and driver registration. */

#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include "sdhci-msm.h"

static const qcom_sdhci_offsets qcom_v5_offsets={
	.mci_version=0x318U,
	.generics=0x320U,
	.pwrctl_status=0x240U,
	.pwrctl_mask=0x244U,
	.pwrctl_clear=0x248U,
	.pwrctl_ctl=0x24cU,
	.dll_config=0x200U,
	.dll_status=0x208U,
	.vendor_spec=0x20cU,
	.vendor_capabilities0=0x21cU,
	.ddr_200_cfg=0x224U,
	.vendor_spec3=0x250U,
	.dll_config_2=0x254U,
	.dll_config_3=0x258U,
	.ddr_config=0x25cU,
	.dll_usr_ctl=0x388U,
};

static const qcom_sdhci_offsets qcom_v4_offsets={
	.hc_mode=0x078U,
	.mci_version=0x050U,
	.generics=0x070U,
	.pwrctl_status=0x0dcU,
	.pwrctl_mask=0x0e0U,
	.pwrctl_clear=0x0e4U,
	.pwrctl_ctl=0x0e8U,
	.dll_config=0x100U,
	.dll_status=0x108U,
	.vendor_spec=0x10cU,
	.vendor_capabilities0=0x11cU,
	.ddr_200_cfg=0x184U,
	.vendor_spec3=0x1b0U,
	.dll_config_2=0x1b4U,
	.ddr_config_old=0x1b8U,
	.ddr_config=0x1bcU,
};

static const qcom_sdhci_variant qcom_v4_variant={
	.offsets=&qcom_v4_offsets,
};

static const qcom_sdhci_variant qcom_v4_msm8916_variant={
	.offsets=&qcom_v4_offsets,
	.broken_64bit_dma=true,
};

static const qcom_sdhci_variant qcom_v5_variant={
	.offsets=&qcom_v5_offsets,
	.mci_removed=true,
};

static const qcom_sdhci_variant qcom_v5_restore_variant={
	.offsets=&qcom_v5_offsets,
	.mci_removed=true,
	.restore_dll_config=true,
};

static int qcom_irq_by_name(qcom_sdhci *sdhci,const char *name,unsigned fallback,unsigned *irq,irq_type *type)
{
	fdt tree=of_node_get_fdt(&sdhci->dev->of);
	int index=-1;
	if(tree)index=fdt_stringlist_search(tree,sdhci->dev->of.node,"interrupt-names",name);
	if(index<0)index=(int)fallback;
	return of_irq_get(&sdhci->dev->of,index,irq,type);
}

static int qcom_read_max_frequency(device *dev, uint32_t *frequency)
{
	uint32_t value, maximum = 0;
	int count, r;

	r = of_read_u32(&dev->of, "max-frequency", &value);
	if (!r) {
		if (!value || of_count_u32(&dev->of, "max-frequency") != 1)
			return EINVAL;
		*frequency = value;
		return 0;
	}
	if (r != -FDT_ERR_NOTFOUND)
		return EINVAL;
	count = of_count_u32(&dev->of, "qcom,clk-rates");
	if (count == -FDT_ERR_NOTFOUND)
		return 0;
	if (count <= 0)
		return EINVAL;
	for (int index = 0; index < count; index++) {
		if (of_read_u32_index(&dev->of, "qcom,clk-rates", index, &value))
			return EINVAL;
		maximum = MAX(maximum, value);
	}
	if (!maximum)
		return EINVAL;
	*frequency = maximum;
	return 0;
}

int qcom_sdhci_remove(device *dev);

int qcom_sdhci_map_resources(device *dev,qcom_sdhci *sdhci)
{
	device_mem *host_resource;
	device_mem *core_resource;
	device_mem *cqe_resource;
	if(!dev||!sdhci||!sdhci->variant||!sdhci->variant->offsets)return EINVAL;
	sdhci->offsets=sdhci->variant->offsets;
	host_resource=qcom_sdhci_resource_by_name(dev,NULL,0);
	if(!host_resource)return ENOENT;
	if(host_resource->length<SDHCI_HOST_VERSION+2U)return ERANGE;
	sdhci->base=(uint8_t *)(uintptr_t)host_resource->base;
	if(sdhci->variant->mci_removed){
		if(host_resource->length<sdhci->offsets->dll_usr_ctl+4U)return ERANGE;
		sdhci->core_base=sdhci->base;
	}else{
		core_resource=qcom_sdhci_resource_by_name(dev,NULL,1);
		if(!core_resource)return ENOENT;
		if(core_resource->length<sdhci->offsets->ddr_config+4U)return ERANGE;
		sdhci->core_base=(uint8_t *)(uintptr_t)core_resource->base;
	}
	cqe_resource=qcom_sdhci_resource_by_name(dev,"cqhci",UINT_MAX);
	if(cqe_resource){
		if(cqe_resource->length<CQHCI_VENDOR_CFG1+4U)return ERANGE;
		sdhci->cqe_base=(uint8_t *)(uintptr_t)cqe_resource->base;
		sdhci->cqe_length=cqe_resource->length;
	}
	return 0;
}

/* Stops ADMA with the CMD and DATA line resets; a pending request is unsafe. */
int qcom_sdhci_handoff_stop(device *dev)
{
	qcom_sdhci *sdhci=dev->data;
	const uint8_t mask=SDHCI_RESET_CMD|SDHCI_RESET_DATA;
	uint64_t deadline;
	uintn_t flags;
	int r;
	if(!sdhci||!sdhci->base)return EINVAL;
	if((r=qcom_sdhci_quiesce(sdhci))!=0)return r;
	flags=spinlock_lock_irqsave(&sdhci->lock);
	if(sdhci->request||
	   (sdhci->cqe_initialized&&
	    (sdhci->cqe.qcnt||(sdhci->cqe.enabled&&!sdhci->cqe.halted)))){
		spinlock_unlock_irqrestore(&sdhci->lock,flags);
		return EBUSY;
	}
	qcom_write32(sdhci,SDHCI_SIGNAL_ENABLE,0);
	qcom_write32(sdhci,SDHCI_INT_ENABLE,0);
	spinlock_unlock_irqrestore(&sdhci->lock,flags);
	qcom_write8(sdhci,SDHCI_SOFTWARE_RESET,mask);
	deadline=timer_read_milliseconds()+QCOM_SDCC_HANDOFF_TIMEOUT_MS;
	unsigned spins=QCOM_SDCC_TIMEOUT;
	while(qcom_read8(sdhci,SDHCI_SOFTWARE_RESET)&mask){
		if((timer_is_initialized()&&timer_read_milliseconds()>=deadline)||
			(!timer_is_initialized()&&!--spins))return ETIMEDOUT;
		qcom_sdhci_wait_pause();
	}
	qcom_write32(sdhci,SDHCI_INT_STATUS,UINT32_MAX);
	return 0;
}

static int qcom_probe(device *dev)
{
	qcom_sdhci *sdhci;
	device_mem *host_resource;
	irq_type hc_type=IRQ_TYPE_NONE;
	irq_type pwr_type=IRQ_TYPE_NONE;
	uint32_t bus_width=4U;
	uint32_t max_frequency=QCOM_SDCC_DEFAULT_MAX_CLOCK;
	uint32_t max_block_size;
	uint32_t config;
	uint32_t version;
	uint16_t host_version;
	bool pending;
	const char*stage="mapping";
	int r;
	if(!dev||!(sdhci=dev->data)||!dev->of.match||!dev->res)return ENODEV;
	memzero(sdhci,sizeof(*sdhci));
	sdhci->dev=dev;
	sdhci->host.dev=dev;
	sdhci->variant=dev->of.match->data;
	if(!sdhci->variant||!sdhci->variant->offsets)return ENODEV;
	host_resource=qcom_sdhci_resource_by_name(dev,NULL,0);
	if((r=qcom_sdhci_map_resources(dev,sdhci)))goto fail;
	spinlock_init(&sdhci->lock);
	spinlock_init(&sdhci->pwr_lock);
	stage="reset";
	if((r=qcom_sdhci_get_reset(sdhci)))goto fail;
	stage="clocks";
	if((r=qcom_sdhci_get_clocks(sdhci)))goto fail;
	stage="OPP and interconnects";
	if((r=qcom_sdhci_power_init(sdhci)))goto fail;
	stage="pin control";
	if((r=pinctrl_apply_default(dev)))goto fail;
	stage="supplies and card GPIOs";
	if(
		(r=qcom_sdhci_optional_regulator(dev,"vmmc",&sdhci->vmmc))||
		(r=qcom_sdhci_optional_regulator(dev,"vqmmc",&sdhci->vqmmc))||
		(r=qcom_sdhci_optional_gpio(dev,"cd",&sdhci->cd_gpio))||
		(r=qcom_sdhci_optional_gpio(dev,"wp",&sdhci->wp_gpio))
	)goto fail;
	stage="controller setup";
	sdhci->non_removable=qcom_sdhci_dt_bool(dev,"non-removable");
	sdhci->broken_cd=qcom_sdhci_dt_bool(dev,"broken-cd");
	sdhci->disable_wp=qcom_sdhci_dt_bool(dev,"disable-wp");
	sdhci->cd_inverted=qcom_sdhci_dt_bool(dev,"cd-inverted");
	sdhci->wp_inverted=qcom_sdhci_dt_bool(dev,"wp-inverted");
	sdhci->fixed_1v8=qcom_sdhci_dt_bool(dev,"mmc-ddr-1_8v")||qcom_sdhci_dt_bool(dev,"mmc-hs200-1_8v")||qcom_sdhci_dt_bool(dev,"mmc-hs400-1_8v");
	if(of_read_u32(&dev->of,"bus-width",&bus_width)&&of_read_u32(&dev->of,"qcom,bus-width",&bus_width))
		bus_width=4U;
	if((r=qcom_read_max_frequency(dev,&max_frequency)))goto fail;
	if(bus_width!=1U&&bus_width!=4U&&bus_width!=8U){
		r=EINVAL;
		goto fail;
	}
	if(!max_frequency){
		r=EINVAL;
		goto fail;
	}
	qcom_sdhci_detect_regulator_caps(sdhci);
	if(qcom_sdhci_dt_bool(dev,"no-1-8-v"))sdhci->supports_1v8=false;
	if((r=qcom_irq_by_name(sdhci,"hc_irq",0,&sdhci->hc_irq,&hc_type)))goto fail;
	if((r=qcom_irq_by_name(sdhci,"pwr_irq",1,&sdhci->pwr_irq,&pwr_type)))goto fail;
	if((r=qcom_sdhci_reset_controller(sdhci,SDHCI_RESET_ALL)))goto fail;
	qcom_core_write(sdhci,sdhci->offsets->vendor_spec,CORE_VENDOR_SPEC_POR_VAL);
	if(!sdhci->variant->mci_removed){
		qcom_core_write(sdhci,sdhci->offsets->hc_mode,CORE_HC_MODE_EN);
		config=qcom_core_read(sdhci,sdhci->offsets->hc_mode);
		qcom_core_write(sdhci,sdhci->offsets->hc_mode,config|CORE_FF_CLK_SW_RST_DIS);
	}
	host_version=qcom_read16(sdhci,SDHCI_HOST_VERSION);
	sdhci->host_version=host_version;
	version=qcom_core_read(sdhci,sdhci->offsets->mci_version);
	sdhci->core_major=(version&CORE_VERSION_MAJOR_MASK)>>CORE_VERSION_MAJOR_SHIFT;
	sdhci->core_minor=version&CORE_VERSION_MINOR_MASK;
	sdhci->use_14lpp_dll_reset=sdhci->core_major==1U&&sdhci->core_minor>=0x42U;
	sdhci->updated_ddr_cfg=sdhci->core_major==1U&&sdhci->core_minor>=0x49U;
	sdhci->uses_tassadar_dll=sdhci->core_major==1U&&sdhci->core_minor>=0x71U;
	sdhci->use_cdclp533=sdhci->core_major==1U&&sdhci->core_minor<0x34U;
	if(of_read_u32(&dev->of,"qcom,ddr-config",&sdhci->ddr_config))sdhci->ddr_config=0x80040873U;
	(void)of_read_u32(&dev->of,"qcom,dll-config",&sdhci->dll_config);
	if((r=qcom_sdhci_parse_dll_hsr(dev,sdhci)))goto fail;
	sdhci->restore_after_cx=qcom_sdhci_dt_bool(dev,"qcom,restore-after-cx-collapse");
	sdhci->caps=qcom_read32(sdhci,SDHCI_CAPABILITIES);
	if(sdhci->core_major>=1U&&sdhci->core_minor!=0x11U&&sdhci->core_minor!=0x12U)sdhci->caps|=SDHCI_CAN_VDD_300|SDHCI_CAN_DO_8BIT;
	if(sdhci->supports_1v8)sdhci->caps|=SDHCI_CAN_VDD_180;
	if(sdhci->supports_3v)sdhci->caps|=SDHCI_CAN_VDD_300;
	qcom_core_write(sdhci,sdhci->offsets->vendor_capabilities0,sdhci->caps);
	max_block_size=512U<<((sdhci->caps>>16)&3U);
	if(max_block_size>2048U)max_block_size=2048U;
	if((r=qcom_sdhci_setup_adma(sdhci)))goto fail;
	qcom_write8(sdhci,SDHCI_TIMEOUT_CONTROL,0x0fU);
	qcom_write32(sdhci,SDHCI_INT_STATUS,UINT32_MAX);
	qcom_write32(sdhci,SDHCI_INT_ENABLE,SDHCI_INT_REQUEST_MASK);
	qcom_write32(sdhci,SDHCI_SIGNAL_ENABLE,0);
	sdhci->host=(mmc_host){
		.name=dev->id,
		.dev=dev,
		.ops=&qcom_sdhci_mmc_ops,
		.f_min=QCOM_SDCC_MIN_CLOCK,
		.f_max=max_frequency,
		.max_req_size=QCOM_SDCC_ADMA_DESCS*QCOM_SDCC_ADMA_MAX/2U,
		.max_blk_size=max_block_size,
		.max_blk_count=0xffffU,
		.bus_width=bus_width,
		.non_removable=sdhci->non_removable,
	};
	qcom_sdhci_timing_init(sdhci);
	r = qcom_sdhci_cqe_probe(dev, sdhci);
	if (r && r != ENOTSUP) {
		dev_warn(dev, "CQE init failed: %s; using legacy mode",
			 strerror(r));
		qcom_sdhci_cqe_free(sdhci);
	}
	r = qcom_sdhci_crypto_init(dev, sdhci);
	if (r && r != ENOTSUP) {
		dev_warn(dev, "inline encryption init failed: %s",
			 strerror(r));
		(void)qcom_sdhci_crypto_release(sdhci);
	}
	pending=qcom_sdhci_handle_power_irq(sdhci);
	if(!pending){
		sdhci->curr_pwr_state=qcom_read8(sdhci,SDHCI_POWER_CONTROL)&SDHCI_POWER_ON?REQ_BUS_ON:REQ_BUS_OFF;
		sdhci->curr_io_level=qcom_read16(sdhci,SDHCI_HOST_CONTROL2)&SDHCI_CTRL_VDD_180?REQ_IO_LOW:REQ_IO_HIGH;
		qcom_sdhci_update_pad_voltage(sdhci,sdhci->curr_io_level);
	}
	qcom_core_write(sdhci,sdhci->offsets->pwrctl_mask,CORE_PWRCTL_INT_MASK);
	/* The acked power status must reach the controller before the line is
	 * enabled, or GIC delivers the stale level as an unclaimed interrupt. */
	mem_barrier();
	if((r=irq_register(sdhci->pwr_irq,qcom_sdhci_pwr_irq,sdhci,"sdhci-msm-power")))goto fail;
	sdhci->pwr_irq_registered=true;
	if(pwr_type!=IRQ_TYPE_NONE&&(r=irq_set_type(sdhci->pwr_irq,pwr_type)))goto fail;
	if((r=irq_register(sdhci->hc_irq,qcom_sdhci_hc_irq,sdhci,"sdhci-msm")))goto fail;
	sdhci->hc_irq_registered=true;
	if(hc_type!=IRQ_TYPE_NONE&&(r=irq_set_type(sdhci->hc_irq,hc_type)))goto fail;
	if((r=qcom_sdhci_init_work(sdhci)))goto fail;
	if((r=mmc_add_host(&sdhci->host)))goto fail;
	irq_enable(sdhci->pwr_irq);
	irq_enable(sdhci->hc_irq);
	if((r=device_dma_handoff_register(&sdhci->handoff,dev,qcom_sdhci_handoff_stop))){
		int cleanup = qcom_sdhci_remove(dev);
		if(cleanup){
			dev->remove_pending=true;
			return cleanup;
		}
		return r;
	}
	dev_info(
		dev,
		"Qualcomm SDCC v%u.%02x at 0x%" FMT_H64 " (SDHCI %x, %s, %u-bit bus)",
		sdhci->core_major,
		sdhci->core_minor,
		host_resource->real,
		host_version&0xffU,
		sdhci->adma?(sdhci->adma64?"64-bit ADMA2":"32-bit ADMA2"):"PIO",
		bus_width
	);
	r=mmc_attach(&sdhci->host);
	if(r&&r!=ENOMEDIUM&&r!=ENOTSUP)
		dev_warn(dev,"card discovery failed: %s",strerror(r));
	return 0;
fail:
	if(r!=EPROBE_DEFER)dev_err(dev,"%s failed: %s",stage,strerror(r));
	{
		int release_error=qcom_sdhci_release(sdhci);
		if(release_error){
			dev->remove_pending=true;
			return release_error;
		}
	}
	return r;
}

int qcom_sdhci_remove(device *dev)
{
	qcom_sdhci *sdhci;
	int r;

	if (!dev)
		return EINVAL;
	sdhci = dev->data;
	if (!sdhci)
		return EINVAL;
	if (sdhci->host.registered && (r=mmc_close_host(&sdhci->host))!=0)
		return r;
	if ((r=qcom_sdhci_quiesce(sdhci))!=0)
		return r;
	if ((r=mmc_host_check_idle(&sdhci->host))!=0)
		return r;
	if ((r=qcom_sdhci_cqe_quiesce(sdhci))!=0)
		return r;
	if ((r=qcom_sdhci_crypto_quiesce(sdhci))!=0)
		return r;
	if (sdhci->handoff.dev && (r=device_dma_handoff_unregister(&sdhci->handoff))!=0)
		return r;
	if ((r=mmc_detach(&sdhci->host))!=0)
		return r;
	if (sdhci->host.registered && (r=mmc_remove_host(&sdhci->host))!=0)
		return r;
	qcom_write32(sdhci, SDHCI_SIGNAL_ENABLE, 0);
	qcom_write32(sdhci, SDHCI_INT_ENABLE, 0);
	qcom_write32(sdhci, SDHCI_INT_STATUS, UINT32_MAX);
	if (sdhci->core_base && sdhci->offsets)
		qcom_core_write(sdhci, sdhci->offsets->pwrctl_mask, 0);
	if ((r=qcom_sdhci_crypto_release(sdhci))!=0)
		return r;
	qcom_sdhci_cqe_free(sdhci);
	if ((r=qcom_sdhci_release(sdhci))!=0)
		return r;
	return 0;
}

#endif
static of_match qcom_sdhci_of_match[]={
	OF_MATCH("qcom,sdhci-msm-v4",&qcom_v4_variant),
	OF_MATCH("qcom,sdhci-msm",&qcom_v4_variant),
	OF_MATCH("qcom,apq8084-sdhci",&qcom_v4_variant),
	OF_MATCH("qcom,ipq4019-sdhci",&qcom_v4_variant),
	OF_MATCH("qcom,ipq8074-sdhci",&qcom_v4_variant),
	OF_MATCH("qcom,msm8226-sdhci",&qcom_v4_variant),
	OF_MATCH("qcom,msm8916-sdhci",&qcom_v4_msm8916_variant),
	OF_MATCH("qcom,msm8953-sdhci",&qcom_v4_variant),
	OF_MATCH("qcom,msm8974-sdhci",&qcom_v4_variant),
	OF_MATCH("qcom,msm8976-sdhci",&qcom_v4_variant),
	OF_MATCH("qcom,msm8992-sdhci",&qcom_v4_variant),
	OF_MATCH("qcom,msm8994-sdhci",&qcom_v4_variant),
	OF_MATCH("qcom,msm8996-sdhci",&qcom_v4_variant),
	OF_MATCH("qcom,msm8998-sdhci",&qcom_v4_variant),
	OF_MATCH("qcom,sdhci-msm-v5",&qcom_v5_variant),
	OF_MATCH("qcom,ipq5018-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,ipq5210-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,ipq5332-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,ipq5424-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,ipq6018-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,ipq9574-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,ipq9650-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,kaanapali-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,milos-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,qcm2290-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,qcs404-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,qcs615-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,qcs8300-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,qdu1000-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sa8775p-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sar2130p-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sc7280-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sc8280xp-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sdm630-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sdx55-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sdx65-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sdx75-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sm6115-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sm6125-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sm6350-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sm6375-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sm7150-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sm8150-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sm8250-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sm8350-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sm8450-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sm8550-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sm8650-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sm8750-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,x1e80100-sdhci",&qcom_v5_variant),
	OF_MATCH("qcom,sdm670-sdhci",&qcom_v5_restore_variant),
	OF_MATCH("qcom,sdm845-sdhci",&qcom_v5_restore_variant),
	OF_MATCH("qcom,sc7180-sdhci",&qcom_v5_restore_variant),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_sdhci_acpi,qcom_sdhci_of_match,false);
#else
extern const struct driver_acpi_ops qcom_sdhci_acpi;

static driver qcom_sdhci_driver={
	.acpi=&qcom_sdhci_acpi,
	.id="sdhci-msm",
	.name="Qualcomm SDHCI controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_sdhci),
	.probe=qcom_probe,
	.remove = qcom_sdhci_remove,
	.of=qcom_sdhci_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qcom_sdhci_driver);
#endif
