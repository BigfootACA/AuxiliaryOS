/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm MSS MBA and modem firmware lifecycle. */

#define TAG "qcom-q6v5-mss"
#include"qcom-q6v5-mss.h"
#include"../qcom-minidump.h"

static bool mss_legacy_b00(qcom_mss_version version){
	return version==MSS_MSM8974||version==MSS_MSM8226||version==MSS_MSM8926;
}

static void mss_load_debug_policy(qcom_mss*mss){
	const firmware*fw=NULL;
	int r=request_firmware(&fw,"msadp",mss->dev);
	mss->dp_size=0;
	if(r)return;
	if(fw->size<=UINT32_MAX&&mss->mba_size>=MSS_MBA_MAX_SIZE&&fw->size<=mss->mba_size-MSS_MBA_MAX_SIZE){
		memcpy((uint8_t*)mss->mba_region+MSS_MBA_MAX_SIZE,fw->data,fw->size);
		mss->dp_size=fw->size;
	}
	release_firmware(fw);
}

static int mss_load_mba(remoteproc*rproc,const firmware*fw){
	qcom_mss*mss=rproc?rproc->private:NULL;
	const uint8_t*source;
	size_t size;
	int r;
	if(unlikely(!mss||!fw||!fw->data||!fw->size))return EINVAL;
	mss->dump_ready=false;
	if(unlikely(mss->mba_booted||mss->reset_released||mss->mba_loaded))
		return EBUSY;
	if((r=mss_map_memory_regions(mss))!=0)return r;
	if(unlikely(fw->size>mss->mba_size||fw->size>MSS_MBA_MAX_SIZE))return EFBIG;
	source=fw->data,size=fw->size;
	if(mss_legacy_b00(mss->desc->version)&&size>MSS_LEGACY_B00_OFFSET&&size>=SELFMAG&&!memcmp(source,ELFMAG,SELFMAG))
		source+=MSS_LEGACY_B00_OFFSET,size-=MSS_LEGACY_B00_OFFSET;
	memzero(mss->mba_region,MIN(mss->mba_size,(size_t)MSS_MBA_MAX_SIZE));
	memcpy(mss->mba_region,source,size);
	mss_load_debug_policy(mss);
	mem_barrier();
	mss->mba_loaded=true;
	return 0;
}

int mss_cleanup_metadata(qcom_mss*mss){
	uint64_t hlos=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
	int r;
	if(mss->metadata_perm&&mss->metadata_perm!=hlos){
		uint64_t physical=mss->metadata_assigned_phys;
		size_t size=mss->metadata_assigned_size;
		if(unlikely(!size))return EPROTO;
		if((r=mss_xfer_ownership(mss,&mss->metadata_perm,true,false,physical,size))!=0)return r;
	}
	mss->metadata_assigned_phys=0,mss->metadata_assigned_size=0;
	if(mss->metadata_dma_buffer){
		dma_free_coherent(mss->dev,mss->metadata_dma_size,mss->metadata_dma_buffer,mss->metadata_dma);
		mss->metadata_dma_buffer=NULL,mss->metadata_dma=0;
		mss->metadata_dma_size=0;
	}
	mss->metadata_perm=hlos;
	return 0;
}

static int mss_authenticate_metadata(qcom_mss*mss,const firmware*fw){
	void*metadata=NULL,*destination;
	size_t metadata_size=0;
	uint64_t physical;
	int status=0,cleanup,r;
	if((r=mss_cleanup_metadata(mss))!=0)return r;
	if((r=qcom_mdt_read_metadata(mss->dev,fw,mss->modem_firmware,&metadata,&metadata_size))!=0)return r;
	if(mss->mdata_region){
		if(unlikely(metadata_size>mss->mdata_size)){
			r=EFBIG;
			goto out;
		}
		destination=mss->mdata_region,physical=mss->mdata_phys;
	}else{
		mss->metadata_dma_buffer=dma_alloc_coherent(mss->dev,metadata_size,&mss->metadata_dma);
		if(!mss->metadata_dma_buffer){
			r=errno?:ENOMEM;
			goto out;
		}
		mss->metadata_dma_size=metadata_size;
		destination=mss->metadata_dma_buffer,physical=mss->metadata_dma;
	}
	if(unlikely(metadata_size>SIZE_MAX-(PAGE_SIZE-1U))){
		r=EOVERFLOW;
		goto release_buffer;
	}
	if(unlikely(physical>UINT32_MAX)){
		r=ERANGE;
		goto release_buffer;
	}
	memcpy(destination,metadata,metadata_size);
	mem_barrier();
	if(mss->metadata_dma_buffer)dma_sync_single_for_device(mss->dev,mss->metadata_dma,metadata_size,DMA_TO_DEVICE);
	mss->metadata_perm=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
	if((r=mss_xfer_ownership(mss,&mss->metadata_perm,false,true,physical,metadata_size))!=0)goto release_buffer;
	mss->metadata_assigned_phys=physical;
	mss->metadata_assigned_size=round_up(metadata_size,PAGE_SIZE);
	mss_rmb_write(mss,RMB_PMI_META_DATA_REG,(uint32_t)physical);
	mss_rmb_write(mss,RMB_MBA_COMMAND_REG,RMB_CMD_META_DATA_READY);
	status=mss_rmb_wait(mss,RMB_MBA_META_DATA_AUTH_SUCCESS,MSS_METADATA_TIMEOUT_MS);
	if(status==-ETIMEDOUT)r=ETIMEDOUT;
	else if(status<0)r=EACCES;
	else r=0;
	cleanup=mss_xfer_ownership(mss,&mss->metadata_perm,true,false,physical,metadata_size);
	if(cleanup&&!r)r=cleanup;
	if(!cleanup)
		mss->metadata_assigned_phys=0,mss->metadata_assigned_size=0;
release_buffer:
	cleanup=mss_cleanup_metadata(mss);
	if(cleanup&&!r)r=cleanup;
out:
	free(metadata);
	return r;
}

static int mss_segment_loaded(void*context,unsigned index,uint64_t physical,size_t file_size,size_t memory_size){
	qcom_mss_load_progress*progress=context;
	qcom_mss*mss=progress?progress->mss:NULL;
	uint64_t boot;
	int32_t status;
	(void)index,(void)physical,(void)file_size;
	if(unlikely(!mss||memory_size>UINT32_MAX||progress->loaded>UINT32_MAX-memory_size))return EOVERFLOW;
	progress->loaded+=memory_size;
	if(!progress->command_sent){
		boot=progress->info.relocatable?mss->mpss_phys:progress->info.minimum;
		if(unlikely(boot>UINT32_MAX))return ERANGE;
		mss_rmb_write(mss,RMB_PMI_CODE_START_REG,(uint32_t)boot);
		mss_rmb_write(mss,RMB_MBA_COMMAND_REG,RMB_CMD_LOAD_READY);
		progress->command_sent=true;
	}
	mss_rmb_write(mss,RMB_PMI_CODE_LENGTH_REG,(uint32_t)progress->loaded);
	status=(int32_t)mss_rmb_read(mss,RMB_MBA_STATUS_REG);
	return status<0?EACCES:0;
}

static int mss_load_modem(qcom_mss*mss){
	const firmware*fw=NULL;
	qcom_mss_load_progress progress={.mss=mss};
	uint64_t span;
	int status,r;
	if((r=remoteproc_request_firmware(&mss->rproc,&fw,mss->modem_firmware,"modem.mdt"))!=0)return r;
	if((r=qcom_mdt_get_info(fw,&progress.info))!=0)goto out;
	span=progress.info.maximum-progress.info.minimum;
	if(unlikely(!span||span>mss->mpss_size)){
		r=EFBIG;
		goto out;
	}
	mss_rmb_write(mss,RMB_PMI_CODE_LENGTH_REG,0);
	if((r=mss_authenticate_metadata(mss,fw))!=0)goto out;
	if(mss->desc->need_pas_mem_setup&&(r=qcom_scm_pas_mem_setup(MSS_PAS_ID,mss->mpss_phys,mss->mpss_size))!=0)goto out;
	if((r=mss_xfer_ownership(mss,&mss->mpss_perm,true,false,mss->mpss_phys,mss->mpss_size))!=0)goto out;
	if((r=mss_xfer_ownership(mss,&mss->mpss_perm,true,true,mss->mpss_phys,mss->mpss_size))!=0)goto out;
	r=qcom_mdt_load_no_init_cb(
		mss->dev,
		fw,
		mss->modem_firmware,
		mss->mpss_region,
		mss->mpss_phys,
		mss->mpss_size,
		&mss->mpss_reloc,
		mss_segment_loaded,
		&progress
	);
	if(r)goto out;
	if(unlikely(!progress.command_sent)){
		r=ENODATA;
		goto out;
	}
	if((r=mss_xfer_ownership(mss,&mss->mpss_perm,false,true,mss->mpss_phys,mss->mpss_size))!=0)goto out;
	status=mss_rmb_wait(mss,RMB_MBA_AUTH_COMPLETE,MSS_AUTH_TIMEOUT_MS);
	if(status==-ETIMEDOUT)r=ETIMEDOUT;
	else if(status<0)r=EACCES;
	else r=0;
	if(!r){
		mss->modem_authenticated=true;
		r=qcom_register_dump_segments(&mss->rproc,fw,mss->mpss_reloc,mss->mpss_size);
		(void)qcom_pil_info_store("modem",mss->mpss_phys,mss->mpss_size);
	}
out:
	release_firmware(fw);
	return r;
}

static int mss_halt_hardware(qcom_mss*mss){
	int first=0,r;
	if((r=mss_halt_axi(mss,mss->halt_q6))!=0&&!first)first=r;
	if(mss->desc->has_vq6&&(r=mss_halt_axi(mss,mss->halt_vq6))!=0&&!first)first=r;
	if((r=mss_halt_axi(mss,mss->halt_modem))!=0&&!first)first=r;
	if((r=mss_halt_axi(mss,mss->halt_nc))!=0&&!first)first=r;
	if((r=mss_disable_qchannel(mss,mss->qaccept_mdm))!=0&&!first)first=r;
	if((r=mss_disable_qchannel(mss,mss->qaccept_cx))!=0&&!first)first=r;
	if((r=mss_disable_qchannel(mss,mss->qaccept_axi))!=0&&!first)first=r;
	return first;
}

int mss_shutdown(qcom_mss*mss){
	uint64_t hlos=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
	uint32_t value;
	int first=0,r;
	if(unlikely(!mss))return EINVAL;
	if(mss->reset_released){
		r=mss_halt_hardware(mss);
		if(r&&!first)first=r;
		if(mss->desc->version==MSS_MSM8996){
			value=mss_qdsp_read(mss,QDSP6SS_PWR_CTL_REG)|Q6SS_CLAMP_IO|
				QDSP6V56_CLAMP_WL|QDSP6V56_CLAMP_QMC_MEM;
			mss_qdsp_write(mss,QDSP6SS_PWR_CTL_REG,value);
		}
		if(mss->desc->has_ext_cntl_regs){
			if((r=regmap_write(mss->conn_map,mss->rscc_disable,1))!=0&&!first)first=r;
			if((r=mss_poll_regmap(mss->halt_map,mss->axim1_clk_off,UINT32_MAX,false,1,Q6SS_CBCR_TIMEOUT_US))!=0&&!first)first=r;
			if((r=mss_poll_regmap(mss->halt_map,mss->crypto_clk_off,UINT32_MAX,false,1,Q6SS_CBCR_TIMEOUT_US))!=0&&!first)first=r;
		}
		if((r=mss_reset_assert(mss))!=0)return r;
		mss->dump_ready=true;
	}
	mss->mba_booted=false,mss->modem_authenticated=false;
	mss_disable_clocks(mss->reset_clks,&mss->reset_clks_enabled);
	mss_disable_clocks(mss->active_clks,&mss->active_clks_enabled);
	if((r=mss_disable_external_bhs(mss))!=0&&!first)first=r;
	if((r=mss_disable_supplies(mss->active_supplies,mss->active_supply_count))!=0&&!first)first=r;
	if(mss->mba_perm&&mss->mba_perm!=hlos&&(r=mss_xfer_ownership(mss,&mss->mba_perm,true,false,mss->mba_phys,mss->mba_size))!=0&&!first)first=r;
	if(mss->mpss_perm&&mss->mpss_perm!=hlos&&(r=mss_xfer_ownership(mss,&mss->mpss_perm,true,false,mss->mpss_phys,mss->mpss_size))!=0&&!first)first=r;
	if((r=mss_cleanup_metadata(mss))!=0&&!first)first=r;
	if(mss->q6v5.prepared&&(r=qcom_q6v5_unprepare(&mss->q6v5))!=0&&!first)first=r;
	if((r=mss_disable_proxy_resources(mss))!=0&&!first)first=r;
	if(!first)mss->mba_loaded=false;
	return first;
}

static int mss_start(remoteproc*rproc){
	qcom_mss*mss=rproc?rproc->private:NULL;
	const char*stage="q6v5 prepare";
	int cleanup,r,status;
	if(unlikely(!mss||!mss->mba_loaded))return EINVAL;
	if(mss->reset_released||mss->mba_booted)return EBUSY;
	device_trace_probe(mss->dev,stage);
	if((r=qcom_q6v5_prepare(&mss->q6v5))!=0){
		dev_error(mss->dev,"MSS start failed in %s: %s",stage,strerror(r));
		return r;
	}
	stage="power domains";
	device_trace_probe(mss->dev,stage);
	if((r=mss_enable_power_domains(mss))!=0)goto fail;
	stage="fallback supplies";
	device_trace_probe(mss->dev,stage);
	if((r=mss_enable_supplies(mss->fallback_supplies,mss->fallback_supply_count))!=0)goto fail;
	stage="proxy supplies";
	device_trace_probe(mss->dev,stage);
	if((r=mss_enable_supplies(mss->proxy_supplies,mss->proxy_supply_count))!=0)goto fail;
	stage="proxy clocks";
	device_trace_probe(mss->dev,stage);
	if((r=mss_enable_clocks(mss->proxy_clks,mss->proxy_clk_count,&mss->proxy_clks_enabled))!=0)goto fail;
	stage="active supplies";
	device_trace_probe(mss->dev,stage);
	if((r=mss_enable_supplies(mss->active_supplies,mss->active_supply_count))!=0)goto fail;
	stage="external BHS";
	device_trace_probe(mss->dev,stage);
	if((r=mss_enable_external_bhs(mss))!=0)goto fail;
	stage="reset clocks";
	device_trace_probe(mss->dev,stage);
	if((r=mss_enable_clocks(mss->reset_clks,mss->reset_clk_count,&mss->reset_clks_enabled))!=0)goto fail;
	if(mss->desc->downstream){
		stage="active clocks";
		device_trace_probe(mss->dev,stage);
		if((r=mss_enable_clocks(mss->active_clks,mss->active_clk_count,&mss->active_clks_enabled))!=0)goto fail;
		stage="reset assert";
		device_trace_probe(mss->dev,stage);
		if((r=mss_reset_assert(mss))!=0)goto fail;
		usleep(200);
	}
	stage="reset deassert";
	device_trace_probe(mss->dev,stage);
	if((r=mss_reset_deassert(mss))!=0)goto fail;
	if(!mss->desc->downstream){
		stage="active clocks";
		device_trace_probe(mss->dev,stage);
		if((r=mss_enable_clocks(mss->active_clks,mss->active_clk_count,&mss->active_clks_enabled))!=0)goto fail;
	}
	stage="qchannel";
	device_trace_probe(mss->dev,stage);
	if((r=mss_enable_qchannel(mss,mss->qaccept_axi))!=0)goto fail;
	stage="MPSS ownership";
	device_trace_probe(mss->dev,stage);
	if((r=mss_xfer_ownership(mss,&mss->mpss_perm,false,true,mss->mpss_phys,mss->mpss_size))!=0)goto fail;
	stage="MBA ownership";
	device_trace_probe(mss->dev,stage);
	if((r=mss_xfer_ownership(mss,&mss->mba_perm,false,true,mss->mba_phys,mss->mba_size))!=0)goto fail;
	if(mss->desc->has_mba_logs)
		(void)qcom_pil_info_store("mba",mss->mba_phys,MSS_MBA_LOG_SIZE);
	device_trace_probe(mss->dev,"mss-mba-address");
	mss_rmb_write(mss,RMB_MBA_IMAGE_REG,(uint32_t)mss->mba_phys);
	if(mss->dp_size){
		if(unlikely(mss->mba_phys>UINT32_MAX-MSS_MBA_MAX_SIZE)){
			r=ERANGE;
			goto fail;
		}
		mss_rmb_write(mss,RMB_PMI_CODE_START_REG,(uint32_t)(mss->mba_phys+MSS_MBA_MAX_SIZE));
		mss_rmb_write(mss,RMB_PMI_CODE_LENGTH_REG,(uint32_t)mss->dp_size);
	}else{
		mss_rmb_write(mss,RMB_PMI_CODE_START_REG,0);
		mss_rmb_write(mss,RMB_PMI_CODE_LENGTH_REG,0);
	}
	mem_barrier();
	stage="QDSP6 boot FSM";
	device_trace_probe(mss->dev,stage);
	r=mss_boot_fsm(mss);
	if(r)goto fail;
	stage="MBA";
	device_trace_probe(mss->dev,stage);
	status=mss_rmb_wait(mss,0,MSS_MBA_TIMEOUT_MS);
	if(status==-ETIMEDOUT){
		r=ETIMEDOUT;
		goto fail;
	}
	if(status!=RMB_MBA_XPU_UNLOCKED&&status!=RMB_MBA_XPU_UNLOCKED_SCRIBBLED){
		r=EACCES;
		goto fail;
	}
	mss->mba_booted=true;
	stage="modem load";
	device_trace_probe(mss->dev,stage);
	if((r=mss_load_modem(mss))!=0)goto fail;
	stage="Q6 ready";
	device_trace_probe(mss->dev,stage);
	if((r=qcom_q6v5_wait_for_start(&mss->q6v5,MSS_START_TIMEOUT_MS))!=0)goto fail;
	stage="MBA ownership release";
	device_trace_probe(mss->dev,stage);
	if((r=mss_xfer_ownership(mss,&mss->mba_perm,true,false,mss->mba_phys,mss->mba_size))!=0)goto fail;
	return 0;
fail:
	dev_error(mss->dev,"MSS start failed in %s: %s",stage,strerror(r));
	cleanup=mss_shutdown(mss);
	if(cleanup)
		dev_error(
			mss->dev,
			"MSS start rollback failed after %s: %s",
			strerror(r),strerror(cleanup)
		);
	return r;
}

static int mss_stop(remoteproc*rproc){
	qcom_mss*mss=rproc?rproc->private:NULL;
	int first=0,r;
	if(unlikely(!mss))return EINVAL;
	if((mss->mba_booted||mss->modem_authenticated)&&!rproc->stop_crashed){
		r=qcom_q6v5_request_stop(&mss->q6v5,MSS_STOP_TIMEOUT_MS);
		if(r)first=r;
	}
	r=mss_shutdown(mss);
	return first?:r;
}

static void mss_unprepare(remoteproc*rproc){
	qcom_mss*mss=rproc?rproc->private:NULL;
	int r;
	if(!mss)return;
	if((r=mss_shutdown(mss))!=0)
		dev_error(mss->dev,"MSS unprepare cleanup failed: %s",strerror(r));
}

static bool mss_holds_resources(remoteproc*rproc){
	qcom_mss*mss=rproc?rproc->private:NULL;
	uint64_t hlos=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
	if(!mss)return false;
	if(mss->mba_loaded||mss->mba_booted||mss->modem_authenticated||
	   mss->reset_released||mss->ext_bhs_on||mss->q6v5.prepared||
	   mss->metadata_assigned_size||mss->metadata_dma_buffer||
	   mss->mba_perm!=hlos||mss->mpss_perm!=hlos||mss->metadata_perm!=hlos)
		return true;
	if(mss->proxy_pds_enabled||mss->proxy_clks_enabled||
	   mss->reset_clks_enabled||mss->active_clks_enabled)
		return true;
	for(unsigned index=0;index<mss->proxy_supply_count;index++)
		if(mss->proxy_supplies[index].enabled)return true;
	for(unsigned index=0;index<mss->fallback_supply_count;index++)
		if(mss->fallback_supplies[index].enabled)return true;
	for(unsigned index=0;index<mss->active_supply_count;index++)
		if(mss->active_supplies[index].enabled)return true;
	return false;
}

const remoteproc_ops mss_ops={
	.load=mss_load_mba,
	.start=mss_start,
	.stop=mss_stop,
	.unprepare=mss_unprepare,
	.holds_resources=mss_holds_resources,
	.dump_read=mss_dump_read,
	.coredump=mss_coredump,
};
