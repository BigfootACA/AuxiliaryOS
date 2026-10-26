/* SPDX-License-Identifier: GPL-2.0-only */

#include"internal.h"

int mhi_free_firmware(mhi_controller*c){
	mhi_host*h=c->host;
	int first=0,r;
	bool retained=false;
	if((r=mhi_free_buf(c,&h->sbl)))first=r;
	if((r=mhi_free_buf(c,&h->vectors))&&!first)first=r;
	for(unsigned i=0;i<h->num_segments;i++)
		if((r=mhi_free_buf(c,&h->segments[i]))){retained=true;if(!first)first=r;}
	if(!retained){free(h->segments);h->segments=NULL;h->num_segments=0;}
	return first;
}

int mhi_fw_load_handler(mhi_controller*c){
	mhi_host*h=c->host;
	const firmware*fw=NULL;
	const uint8_t*data=c->fw_data;
	size_t size=c->fw_size;
	bhi_vec_entry*vectors;
	size_t sbl,segments;
	int r;
	if(!data){
		if(!c->fw_image)return ENOENT;
		if(c->firmware_directory)
			r=request_firmware_in(&fw,c->firmware_directory,c->fw_image,c->cntrl_dev);
		else r=request_firmware(&fw,c->fw_image,c->cntrl_dev);
		if(r)return r;
		data=fw->data,size=fw->size;
	}
	if(!size||!c->seg_len||c->sbl_size>UINT32_MAX){r=EINVAL;goto out;}
	sbl=size<c->sbl_size?size:c->sbl_size;
	if(!h->bhie&&sbl!=size){r=EFBIG;goto out;}
	if((r=mhi_alloc_buf(c,&h->sbl,sbl)))goto out;
	memcpy(h->sbl.buf,data,sbl);
	if(h->bhie){
		segments=(size-1)/c->seg_len+1;
		if(segments>UINT32_MAX/sizeof(*vectors)){r=EFBIG;goto out;}
		h->segments=calloc(segments,sizeof(*h->segments));
		if(!h->segments){r=ENOMEM;goto out;}
		h->num_segments=segments;
		if((r=mhi_alloc_buf(c,&h->vectors,segments*sizeof(*vectors))))goto out;
		vectors=h->vectors.buf;
		for(unsigned i=0;i<segments;i++){
			size_t offset=(size_t)i*c->seg_len;
			size_t length=size-offset;
			if(length>c->seg_len)length=c->seg_len;
			if((r=mhi_alloc_buf(c,&h->segments[i],length)))goto out;
			memcpy(h->segments[i].buf,data+offset,length);
			vectors[i].dma_addr=htole64(h->segments[i].dma);
			vectors[i].size=htole64(length);
		}
	}
	h->sequence=(h->sequence+1)&0x3fffffffU;
	if(!h->sequence)h->sequence=1;
	if((r=mhi_write_reg(c,h->bhi+BHI_STATUS,0))||
		(r=mhi_write_db(c,h->bhi+BHI_IMGADDR,h->sbl.dma))||
		(r=mhi_write_reg(c,h->bhi+BHI_IMGSIZE,h->sbl.len))||
		(r=mhi_write_reg(c,h->bhi+BHI_IMGTXDB,h->sequence)))goto out;
	h->phase=MHI_BOOT_BHI;
out:
	release_firmware(fw);
	return r;
}

int mhi_async_power_up(mhi_controller*c){
	mhi_host*h=c?c->host:NULL;
	uint32_t ee;
	int r;
	if(!h||!h->prepared)return EINVAL;
	if(h->phase!=MHI_BOOT_OFF||h->started)return EBUSY;
	if((r=mhi_read_reg(c,BHIOFF,&h->bhi))||
		(r=mhi_read_reg(c,BHIEOFF,&h->bhie)))return r;
	if(!h->bhi||(h->bhi&3)||h->bhi>c->reg_len-0x30||
		(h->bhie&&((h->bhie&3)||h->bhie>c->reg_len-0x48)))return ERANGE;
	if((r=mhi_read_reg(c,h->bhi+BHI_EXECENV,&ee)))return r;
	if(ee!=MHI_EE_PBL&&ee!=MHI_EE_AMSS&&ee!=MHI_EE_WFW)return ENOTSUP;
	if((r=mhi_write_reg(c,h->bhi+BHI_INTVEC,0)))return r;
	h->started=true;
	h->ee=ee;
	h->deadline=timer_read_milliseconds()+c->timeout_ms;
	if(ee==MHI_EE_PBL){
		if((r=mhi_fw_load_handler(c)))return mhi_fail(h,r);
	}else h->phase=MHI_BOOT_READY;
	return 0;
}

int mhi_boot_step(mhi_controller*c,uint64_t now){
	mhi_host*h=c->host;
	uint32_t status,ee,ctrl;
	int r;
	if(h->phase==MHI_BOOT_ERROR)return h->error;
	if(h->phase==MHI_BOOT_OFF)return ENOTCONN;
	if((r=mhi_read_reg(c,h->bhi+BHI_EXECENV,&ee))||
		(r=mhi_read_reg(c,MHISTATUS,&status)))return mhi_fail(h,r);
	if(ee>MHI_EE_FP||ee==MHI_EE_RDDM||(status&4))return mhi_fail(h,EIO);
	h->ee=ee;
	h->state=(status>>8)&0xff;
	if(h->state==MHI_STATE_SYS_ERR)return mhi_fail(h,EIO);
	if(h->phase==MHI_BOOT_RUNNING)return 0;
	if(now>=h->deadline)return mhi_fail(h,ETIMEDOUT);
	switch(h->phase){
		case MHI_BOOT_BHI:
			if((r=mhi_read_reg(c,h->bhi+BHI_STATUS,&status)))return mhi_fail(h,r);
			if((status>>30)==3)return mhi_fail(h,EIO);
			if((status>>30)!=2)break;
			h->phase=MHI_BOOT_READY;
			h->deadline=now+c->timeout_ms;
			break;
		case MHI_BOOT_READY:
			if((r=mhi_read_reg(c,MHICTRL,&ctrl)))return mhi_fail(h,r);
			if(ctrl&2||!(status&1))break;
			if((r=mhi_init_mmio(c)))return mhi_fail(h,r);
			h->phase=h->vectors.buf?MHI_BOOT_SBL:MHI_BOOT_MISSION;
			h->deadline=now+c->timeout_ms;
			break;
		case MHI_BOOT_SBL:
			if(h->ee!=MHI_EE_SBL)break;
			h->sequence=(h->sequence+1)&0x3fffffffU;
			if(!h->sequence)h->sequence=1;
			if((r=mhi_write_db(c,h->bhie+BHIE_TXVECADDR,h->vectors.dma))||
				(r=mhi_write_reg(c,h->bhie+BHIE_TXVECSIZE,h->vectors.len))||
				(r=mhi_write_reg(c,h->bhie+BHIE_TXVECDB,h->sequence)))return mhi_fail(h,r);
			h->phase=MHI_BOOT_BHIE;
			h->deadline=now+c->timeout_ms;
			break;
		case MHI_BOOT_BHIE:
			if((r=mhi_read_reg(c,h->bhie+BHIE_TXVECSTATUS,&status)))return mhi_fail(h,r);
			if((status>>30)==3)return mhi_fail(h,EIO);
			if((status>>30)!=2||(status&0x3fffffffU)!=h->sequence)break;
			h->phase=MHI_BOOT_MISSION;
			h->deadline=now+c->timeout_ms;
			break;
		case MHI_BOOT_MISSION:
			if((h->ee==MHI_EE_AMSS||h->ee==MHI_EE_WFW)&&h->state==MHI_STATE_M0)
				h->phase=MHI_BOOT_RUNNING;
			break;
		default:break;
	}
	return 0;
}
