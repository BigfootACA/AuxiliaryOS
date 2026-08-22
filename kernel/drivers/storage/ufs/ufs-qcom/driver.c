/* SPDX-License-Identifier: GPL-2.0 */
#include"ufs-qcom.h"

static int qcom_ufs_get_core_reset(qcom_ufs*q){
	int r;
	errno=0,q->core_reset=reset_control_get_optional(q->dev,"rst");
	if(q->core_reset)return 0;
	if(errno)return errno;
	errno=0,q->core_reset=reset_control_get_optional(q->dev,"core_reset");
	if(!q->core_reset&&(r=errno)!=0)return r;
	return 0;
}

int qcom_ufs_release(qcom_ufs*q){
	int r;
	if(!q)return 0;
	q->online=false;
	if(q->host&&q->host->registered&&(r=scsi_remove_host(q->host))!=0)return r;
	if((r=qcom_ufs_quiesce(q))!=0)return r;
	if((r=qcom_ufs_crypto_release(q))!=0)return r;
	if(q->host)scsi_host_free(q->host),q->host=NULL;
	qcom_ufs_disable_lane_clocks(q);
	if(q->phy_powered)phy_power_off(q->generic_phy),q->phy_powered=false;
	if(q->phy_initialized)phy_exit(q->generic_phy),q->phy_initialized=false;
	phy_put(q->generic_phy),q->generic_phy=NULL;
	if(q->reset_registered){
		if((r=reset_controller_unregister(&q->phy_reset))!=0)return r;
		q->reset_registered=false;
	}
	q->hs_mode=false;
	q->mcq_enabled=false;
	q->mcq_inflight=false;
	q->mcq_capabilities=0;
	q->mcq_config_base=0;
	q->mcq_sq_head_reg=0,q->mcq_sq_tail_reg=0;
	q->mcq_cq_head_reg=0,q->mcq_cq_tail_reg=0;
	q->mcq_depth=0,q->mcq_sq_tail=0,q->mcq_cq_head=0,q->mcq_cq_tail=0;
	qcom_ufs_icc_release(q);
	if(q->mcq_cq)dma_free_coherent(q->dev,sizeof(*q->mcq_cq)*QCOM_UFS_MCQ_DEPTH,q->mcq_cq,q->mcq_cq_dma),q->mcq_cq=NULL;
	if(q->mcq_sq)dma_free_coherent(q->dev,sizeof(*q->mcq_sq)*QCOM_UFS_MCQ_DEPTH,q->mcq_sq,q->mcq_sq_dma),q->mcq_sq=NULL;
	if(q->bounce)dma_free_coherent(q->dev,QCOM_UFS_BOUNCE_SIZE,q->bounce,q->bounce_dma),q->bounce=NULL;
	if(q->descriptors)dma_free_coherent(q->dev,QCOM_UFS_DESC_SIZE,q->descriptors,q->descriptors_dma),q->descriptors=NULL;
	if(q->device_reset)gpiod_put(q->device_reset),q->device_reset=NULL;
	q->device_reset_pinctrl=false;
	reset_control_put(q->core_reset),q->core_reset=NULL;
	qcom_ufs_disable_clocks(q);
	q->mmio_active=false,q->core_rate=0,q->unipro_rate=0;
	for(unsigned i=0;i<q->clock_count;i++)
		clk_put(q->clocks[i]),q->clocks[i]=NULL;
	q->clock_count=0;
	memzero(q->lane_clocks,sizeof(q->lane_clocks));
	if((r=qcom_ufs_disable_supplies(q))!=0)return r;
	for(unsigned i=0;i<QCOM_UFS_MAX_SUPPLIES;i++)
		regulator_put(q->supplies[i]),q->supplies[i]=NULL;
	q->supply_count=0;
	return 0;
}

int qcom_ufs_alloc_dma(qcom_ufs*q){
	q->descriptors=dma_alloc_coherent(q->dev,QCOM_UFS_DESC_SIZE,&q->descriptors_dma);
	if(!q->descriptors)return ENOMEM;
	q->bounce=dma_alloc_coherent(q->dev,QCOM_UFS_BOUNCE_SIZE,&q->bounce_dma);
	if(!q->bounce){
		dma_free_coherent(q->dev,QCOM_UFS_DESC_SIZE,q->descriptors,q->descriptors_dma);
		q->descriptors=NULL;
		return ENOMEM;
	}
	q->utrd=q->descriptors;
	q->request=(uint8_t*)q->descriptors+QCOM_UFS_UCD_OFFSET;
	q->response=q->request+QCOM_UFS_RESPONSE_OFFSET;
	q->prd=(qcom_ufs_prd*)(q->request+QCOM_UFS_PRDT_OFFSET);
	q->mcq_sq=dma_alloc_coherent(
		q->dev,sizeof(*q->mcq_sq)*QCOM_UFS_MCQ_DEPTH,&q->mcq_sq_dma
	);
	if(!q->mcq_sq){
		dma_free_coherent(q->dev,QCOM_UFS_BOUNCE_SIZE,q->bounce,q->bounce_dma);
		q->bounce=NULL;
		dma_free_coherent(q->dev,QCOM_UFS_DESC_SIZE,q->descriptors,q->descriptors_dma);
		q->descriptors=NULL;
		return ENOMEM;
	}
	q->mcq_cq=dma_alloc_coherent(
		q->dev,sizeof(*q->mcq_cq)*QCOM_UFS_MCQ_DEPTH,&q->mcq_cq_dma
	);
	if(!q->mcq_cq){
		dma_free_coherent(q->dev,sizeof(*q->mcq_sq)*QCOM_UFS_MCQ_DEPTH,q->mcq_sq,q->mcq_sq_dma);
		q->mcq_sq=NULL;
		dma_free_coherent(q->dev,QCOM_UFS_BOUNCE_SIZE,q->bounce,q->bounce_dma);
		q->bounce=NULL;
		dma_free_coherent(q->dev,QCOM_UFS_DESC_SIZE,q->descriptors,q->descriptors_dma);
		q->descriptors=NULL;
		return ENOMEM;
	}
	return 0;
}

static int qcom_ufs_scan_reported_luns(scsi_host*host,uint32_t lun_mask){
	int first=0;
	for(unsigned lun=0;lun<host->max_lun;lun++)if(lun_mask&BIT(lun)){
		int r=scsi_scan_target(host,0,lun,NULL);
		if(r==ENODEV||r==ENOMEDIUM||r==EAGAIN||r==EEXIST)continue;
		if(r&&!first)first=r;
	}
	return first;
}

int qcom_ufs_start(qcom_ufs*q){
	uint32_t lun_mask;
	int r;
	if(unlikely(!q||!q->dev||!q->cfg||!q->base))return EINVAL;
	if((r=qcom_ufs_hw_init(q))!=0)return r;
	q->host=scsi_host_alloc(&qcom_ufs_scsi_template,0);
	if(!q->host)return errno?:ENOMEM;
	q->host->hostdata=q;
	q->host->max_id=1;
	q->host->max_lun=SCSI_MAX_LUNS;
	q->host->max_sectors=QCOM_UFS_BOUNCE_SIZE/512U;
	q->host->crypto_profile=q->crypto_initialized?&q->crypto_profile:NULL;
	if((r=scsi_add_host(q->host,q->dev))!=0)return r;
	r=qcom_ufs_report_luns(q,&lun_mask);
	if(r==ENOTSUP)r=scsi_scan_host(q->host);
	else if(!r)r=qcom_ufs_scan_reported_luns(q->host,lun_mask);
	if(r&&q->host->device_count)
		dev_warn(q->dev,"some UFS logical units were not scanned: %s",strerror(r));
	else if(r||!q->host->device_count)return r?:ENODEV;
	dev_info(
		q->dev,"UFSHCI %x, controller %x, %u logical unit%s",
		q->hci_version,q->hw_version,q->host->device_count,
		q->host->device_count==1?"":"s"
	);
	return 0;
}

static int qcom_ufs_probe(device*dev){
	qcom_ufs*q;
	device_mem*resource;
	int probe_error;
	int release_error;
	int r;
	if(unlikely(!dev||!dev->data||!dev->res||!dev->of.match||!dev->of.match->data))return EINVAL;
	q=dev->data;
	q->cfg=dev->of.match->data;
	resource=dev->res;
	if(resource->length>SIZE_MAX||resource->length<0x1000||resource->base>(uint64_t)(uintptr_t)-1)return ERANGE;
	q->dev=dev,q->base=(uint8_t*)(uintptr_t)resource->base;
	q->length=(size_t)resource->length;
	if(!q->cfg->firmware_managed&&(r=qcom_ufs_icc_init(q))!=0)goto fail;
	if((r=qcom_ufs_get_enable_supplies(q))!=0)goto fail;
	if(!q->cfg->firmware_managed&&(r=qcom_ufs_get_enable_clocks(q))!=0)goto fail;
	if((r=qcom_ufs_get_device_reset(q))!=0)goto fail;
	/* Firmware-managed controllers are made accessible by their power domain. */
	if(q->cfg->firmware_managed)q->mmio_active=true;
	if((r=qcom_ufs_get_core_reset(q))!=0)goto fail;
	if((r=qcom_ufs_alloc_dma(q))!=0)goto fail;
	if(!q->cfg->firmware_managed){
		q->phy_reset=(reset_controller){
			.dev=dev,
			.of_fdt=of_node_get_fdt(&dev->of),
			.of_node=dev->of.node,
			.ops=&qcom_ufs_phy_reset_ops,
			.count=1,
			.private=q,
			.of_node_valid=true,
		};
		if((r=reset_controller_register(&q->phy_reset))!=0)goto fail;
		q->reset_registered=true;
		q->generic_phy=phy_get(dev,"ufsphy");
		if(!q->generic_phy){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	if((r=qcom_ufs_start(q))!=0)goto fail;
	return 0;
fail:
	probe_error=r;
	release_error=qcom_ufs_release(q);
	if(unlikely(release_error!=0)){
		dev->remove_pending=true;
		return release_error;
	}
	return probe_error;
}

static int qcom_ufs_remove(device*dev){
	qcom_ufs*q=dev?dev->data:NULL;
	if(unlikely(!q))return EINVAL;
	return qcom_ufs_release(q);
}

static const qcom_ufs_cfg qcom_ufs_generic_cfg={0};
static const qcom_ufs_cfg qcom_ufs_firmware_cfg={.firmware_managed=true};

static const of_match qcom_ufs_of_match[]={
	{"qcom,ufshc",&qcom_ufs_generic_cfg},
	{"qcom,sm8550-ufshc",&qcom_ufs_generic_cfg},
	{"qcom,sm8650-ufshc",&qcom_ufs_generic_cfg},
	{"qcom,sa8255p-ufshc",&qcom_ufs_firmware_cfg},
	{NULL,NULL},
};

static driver qcom_ufs_driver={
	.id="ufs-qcom",
	.name="Qualcomm UFS host controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_ufs),
	.probe=qcom_ufs_probe,
	.remove=qcom_ufs_remove,
	.of=(of_match*)qcom_ufs_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_ufs_driver);
