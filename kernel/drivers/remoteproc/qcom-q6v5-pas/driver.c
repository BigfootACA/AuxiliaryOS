/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-q6v5-pas"
#include"soc-data.h"
#include<kernel/soc/qcom/firmware.h>

static int qcom_pas_shutdown_decrypt(qcom_pas*pas){
	int r=EINVAL;
	for(unsigned retry=0;retry<QCOM_PAS_DECRYPT_RETRIES&&r==EINVAL;retry++){
		task_msleep(QCOM_PAS_DECRYPT_RETRY_MS);
		r=qcom_pas_scm_shutdown(pas,pas->desc->pas_id);
	}
	return r;
}

int qcom_pas_stop(remoteproc*rproc){
	qcom_pas*pas=rproc?rproc->private:NULL;
	int first=0,r;
	if(unlikely(!pas))return EINVAL;
	if(pas->main_started&&pas->q6_initialized&&!rproc->stop_crashed){
		r=qcom_q6v5_request_stop(&pas->q6v5,QCOM_PAS_STOP_TIMEOUT_MS);
		if(r==ETIMEDOUT)dev_warn(
			pas->dev,
			"remote processor stop handshake timed out; trusting PAS shutdown"
		);
		else if(r){
			dev_error(pas->dev,"remote processor stop handshake failed: %s",strerror(r));
			first=r;
		}
	}
	if(pas->main_started){
		r=qcom_pas_scm_shutdown(pas,pas->desc->pas_id);
		if(r==EINVAL&&pas->desc->decrypt_shutdown)r=qcom_pas_shutdown_decrypt(pas);
		if(r){
			dev_error(pas->dev,"failed to shut down PAS %u: %s",pas->desc->pas_id,strerror(r));
			if(!first)first=r;
		}else pas->main_started=false,pas->dump_ready=true;
	}
	if(pas->dtb_started){
		r=qcom_pas_scm_shutdown(pas,pas->desc->dtb_pas_id);
		if(r){
			dev_error(pas->dev,"failed to shut down DTB PAS %u: %s",pas->desc->dtb_pas_id,strerror(r));
			if(!first)first=r;
		}else pas->dtb_started=false;
	}
	if(pas->main_started||pas->dtb_started)return first?:EBUSY;
	if(pas->previous_main_pending||pas->previous_dtb_pending){
		if((r=qcom_pas_stop_previous(pas))!=0){
			if(!first)first=r;
			return first;
		}
	}
	if((r=qcom_pas_iommu_unmap(pas,pas->mem_phys,pas->mem_size,&pas->mem_iommu_mapped))!=0&&!first)first=r;
	if((r=qcom_pas_iommu_unmap(pas,pas->dtb_mem_phys,pas->dtb_mem_size,&pas->dtb_iommu_mapped))!=0&&!first)first=r;
	if(pas->mem_iommu_mapped||pas->dtb_iommu_mapped)return first?:EIO;
	if((r=qcom_pas_unassign_memory(pas))!=0&&!qcom_pas_only_kept_regions(pas)){
		if(!first)first=r;
		return first;
	}
	if(pas->q6_initialized&&(r=qcom_q6v5_unprepare(&pas->q6v5))!=0&&!first)first=r;
	qcom_pas_disable_resources(pas);
	if(pas->desc->smem_host_id&&(r=qcom_smem_bust_hwspin_lock_by_host(pas->desc->smem_host_id))!=0&&!first)first=r;
	return first;
}

static int qcom_pas_request_firmware(remoteproc*rproc,const firmware**fw,const char*name){
	return qcom_request_firmware_partitions(fw,name,rproc->dev);
}
static const remoteproc_ops qcom_pas_ops={
	.request_firmware=qcom_pas_request_firmware,
	.load=qcom_pas_load,
	.start=qcom_pas_start,
	.stop=qcom_pas_stop,
	.unprepare=qcom_pas_release_metadata,
	.holds_resources=qcom_pas_holds_resources,
	.holds_only_kept_resources=qcom_pas_holds_only_kept_resources,
	.previous_running=qcom_pas_previous_running,
	.dump_read=qcom_pas_dump_read,
	.coredump=qcom_pas_coredump,
};

static void qcom_pas_put_resources(qcom_pas*pas){
	if(!pas)return;
	qcom_pas_disable_resources(pas);
	for(unsigned index=pas->proxy_regulator_count;index>0;index--){
		regulator_put(pas->proxy_regulators[index-1U]);
		pas->proxy_regulators[index-1U]=NULL;
	}
	pas->proxy_regulator_count=0;
	for(unsigned index=pas->proxy_clock_count;index>0;index--){
		clk_put(pas->proxy_clocks[index-1U]);
		pas->proxy_clocks[index-1U]=NULL;
	}
	pas->proxy_clock_count=0;
	for(unsigned index=pas->proxy_pd_count;index>0;index--){
		power_domain_put(pas->proxy_pds[index-1U]);
		pas->proxy_pds[index-1U]=NULL;
	}
	pas->proxy_pd_count=0;
	if(pas->px)regulator_put(pas->px),pas->px=NULL;
	if(pas->cx){
		(void)regulator_set_load(pas->cx,0);
		regulator_put(pas->cx),pas->cx=NULL;
	}
	if(pas->aggre2)clk_put(pas->aggre2),pas->aggre2=NULL;
	if(pas->xo)clk_put(pas->xo),pas->xo=NULL;
}

static void qcom_pas_free_names(qcom_pas*pas){
	if(!pas)return;
	free(pas->dtb_firmware_override),pas->dtb_firmware_override=NULL;
	free(pas->firmware_override),pas->firmware_override=NULL;
}

static int qcom_pas_legacy_desc(qcom_pas*pas){
	const qcom_pas_data*base;
	uint32_t value;
	if(of_read_u32(&pas->dev->of,"qcom,pas-id",&value))return EINVAL;
	switch(value){
	case 1:
		base=&sdm845_adsp_resource_init;
		break;
	case 9:
		base=&sdm845_venus_resource;
		break;
	case 12:
		base=&sdm845_slpi_resource_init;
		break;
	case 13:
		base=&sdm845_gpu_pas_resource;
		break;
	case 14:
		base=&sdm845_spss_resource;
		break;
	case 15:
		base=&sdm845_ipa_fws_resource;
		break;
	case 18:
		base=&sdm845_cdsp_resource_init;
		break;
	default:
		return ENODEV;
	}
	pas->legacy_desc=*base;
	pas->legacy_desc.pas_id=value;
	pas->legacy_desc.proxy_pd_names=NULL;
	if(value==14U){
		pas->legacy_desc.crash_reason_smem=0;
		pas->legacy_desc.load_state="spss";
		pas->legacy_desc.ssr_name="spss";
		pas->legacy_desc.sysmon_name="spss";
		pas->legacy_desc.ssctl_id=0;
	}
	if(!of_read_u32(&pas->dev->of,"qcom,smem-id",&value))pas->legacy_desc.crash_reason_smem=value;
	if(!of_read_u32(&pas->dev->of,"qcom,ssctl-instance-id",&value))pas->legacy_desc.ssctl_id=value;
	pas->desc=&pas->legacy_desc;
	pas->legacy_binding=true;
	return 0;
}

static char*qcom_pas_firmware_name(device*dev,const char*property,unsigned index){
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

static int qcom_pas_probe(device*dev){
	qcom_pas*pas=dev?dev->data:NULL;
	const qcom_pas_data*match_desc=dev&&dev->of.match?dev->of.match->data:NULL;
	const qcom_pas_data*desc;
	const char*step="binding";
	bool use_shm_bridge=false;
	int cleanup,r;
	if(unlikely(!dev||!pas||!match_desc))return EINVAL;
	if(!qcom_scm_is_available())return EPROBE_DEFER;
	memzero(pas,sizeof(*pas));
	pas->dev=dev,pas->desc=match_desc;
	if(match_desc==&downstream_pil_tz_resource){
		if((r=qcom_pas_legacy_desc(pas))!=0)goto fail;
	}else{
		fdt tree=of_node_get_fdt(&dev->of);
		pas->supply_binding=tree&&!fdt_getprop(tree,dev->of.node,"power-domains",NULL)&&
			fdt_getprop(tree,dev->of.node,"cx-supply",NULL);
	}
	desc=pas->desc;
	pas->firmware_override=qcom_pas_firmware_name(dev,pas->legacy_binding?"qcom,firmware-name":"firmware-name",0);
	pas->firmware_name=pas->firmware_override?:desc->firmware_name;
	if(unlikely(!pas->firmware_name||!pas->firmware_name[0])){
		r=EINVAL;
		goto fail;
	}
	if(desc->dtb_firmware_name){
		pas->dtb_firmware_override=qcom_pas_firmware_name(dev,"firmware-name",1);
		pas->dtb_firmware_name=pas->dtb_firmware_override?:desc->dtb_firmware_name;
	}
	step="memory regions";
	if((r=qcom_pas_init_memory(pas))!=0)goto fail;
	step="clocks";
	if((r=qcom_pas_get_clocks(pas))!=0)goto fail;
	step="regulators";
	if((r=qcom_pas_get_regulators(pas))!=0)goto fail;
	step="power domains";
	if((r=qcom_pas_get_power_domains(pas))!=0)goto fail;
	step="PAS context";
	r=qcom_scm_pas_context_init(&pas->pas_context,dev,desc->pas_id,pas->mem_phys,pas->mem_size);
	if(r)goto fail;
	pas->pas_context.use_shm_bridge=use_shm_bridge;
	if(desc->dtb_pas_id){
		r=qcom_scm_pas_context_init(&pas->dtb_context,dev,desc->dtb_pas_id,pas->dtb_mem_phys,pas->dtb_mem_size);
		if(r)goto fail;
		pas->dtb_context.use_shm_bridge=use_shm_bridge;
	}
	step="remoteproc";
	r=remoteproc_init(&pas->rproc,dev,desc->sysmon_name?:dev->id,&qcom_pas_ops,pas->firmware_name,pas,desc->auto_boot);
	if(r)goto fail;
	pas->rproc.firmware_fallback_name=desc->firmware_name;
	dev_info(dev,
		 "PAS %u descriptor: firmware %s, memory %zu bytes, auto boot %s",
		 desc->pas_id, pas->firmware_name, pas->mem_size,
		 desc->auto_boot ? "on" : "off");
	dev_info(dev, "PAS %u descriptor: load state %s, GLINK edge %s",
		 desc->pas_id, desc->load_state ?: "none",
		 desc->ssr_name ?: "none");
	step="glink edge";
	if((r=qcom_glink_remoteproc_init(
		&pas->rproc,&pas->glink,desc->ssr_name
	))!=0)goto fail;
	step="SMD edge";
	if((r=qcom_smd_remoteproc_init(&pas->rproc,&pas->smd))!=0)goto fail;
	step="SSR notifications";
	if((r=qcom_ssr_remoteproc_init(&pas->rproc,&pas->ssr,desc->ssr_name))!=0)goto fail;
	if(!desc->no_q6v5){
		step="Q6 interrupts and states";
		r=qcom_q6v5_init(&pas->q6v5,dev,&pas->rproc,desc->crash_reason_smem,desc->load_state,qcom_pas_handover);
		if(r)goto fail;
		pas->q6_initialized=true;
	}
	step="registration";
	if((r=remoteproc_register(&pas->rproc))!=0)goto fail;
	pas->rproc_registered=true;
	dev_info(
		dev,
		"Qualcomm PAS %s (id %u)%s%s",
		desc->sysmon_name?:dev->id,
		desc->pas_id,
		desc->dtb_pas_id?" with authenticated DTB":"",
		use_shm_bridge?" using EL2/IOMMU SHM bridge path":""
	);
	return 0;
fail:
	if(r!=EPROBE_DEFER)dev_err(dev,"%s setup failed: %s",step,strerror(r));
	if(pas->rproc_registered){
		cleanup=remoteproc_unregister(&pas->rproc);
		if(cleanup)return cleanup;
		pas->rproc_registered=false;
	}
	if((cleanup=qcom_ssr_remoteproc_deinit(&pas->rproc,&pas->ssr))!=0)return cleanup;
	if((cleanup=qcom_smd_remoteproc_deinit(&pas->rproc,&pas->smd))!=0)return cleanup;
	if((cleanup=qcom_glink_remoteproc_deinit(&pas->rproc,&pas->glink))!=0)return cleanup;
	if(pas->q6_initialized){
		qcom_q6v5_deinit(&pas->q6v5);
		pas->q6_initialized=false;
	}
	qcom_scm_pas_context_cleanup(&pas->dtb_context);
	qcom_scm_pas_context_cleanup(&pas->pas_context);
	qcom_pas_put_resources(pas);
	cleanup=qcom_pas_unassign_memory(pas);
	if(cleanup)return cleanup;
	qcom_pas_unmap_memory(pas);
	qcom_pas_free_names(pas);
	return r;
}

static int qcom_pas_remove(device*dev){
	qcom_pas*pas=dev?dev->data:NULL;
	int r;
	if(unlikely(!pas))return EINVAL;
	if(pas->rproc_registered){
		r=remoteproc_unregister(&pas->rproc);
		pas->rproc_registered=pas->rproc.registered;
		if(r&&pas->rproc_registered)return r;
	}
	if(pas->main_started||pas->dtb_started||pas->resources_on||
	   pas->previous_main_pending||pas->previous_dtb_pending)
		if((r=qcom_pas_stop(&pas->rproc))!=0)return r;
	if((r=qcom_ssr_remoteproc_deinit(&pas->rproc,&pas->ssr))!=0)return r;
	if((r=qcom_smd_remoteproc_deinit(&pas->rproc,&pas->smd))!=0)return r;
	if((r=qcom_glink_remoteproc_deinit(&pas->rproc,&pas->glink))!=0)return r;
	if(pas->q6_initialized){
		qcom_q6v5_deinit(&pas->q6v5);
		pas->q6_initialized=false;
	}
	qcom_scm_pas_context_cleanup(&pas->dtb_context);
	qcom_scm_pas_context_cleanup(&pas->pas_context);
	if(pas->dtb_context.metadata||pas->pas_context.metadata)return EBUSY;
	if((r=qcom_pas_unassign_memory(pas))!=0)return r;
	qcom_pas_put_resources(pas);
	qcom_pas_unmap_memory(pas);
	qcom_pas_free_names(pas);
	return 0;
}

extern const struct driver_acpi_ops qcom_pas_acpi;

static driver qcom_pas_driver={
	.acpi=&qcom_pas_acpi,
	.id="qcom-q6v5-pas",
	.name="Qualcomm PAS remote processor",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_pas),
	.features={.irq=true,.manual_power=true},
	.probe=qcom_pas_probe,
	.remove=qcom_pas_remove,
	.of=qcom_pas_matches,
};

REGISTER_DRIVER(qcom_pas_driver);
