/* SPDX-License-Identifier: GPL-2.0-only */

#include"internal.h"
#include<kernel/fs/filesystem.h>
#include<stdio.h>
#include<stdc/crc.h>
#include<elf.h>

void mhi_rddm_free(mhi_controller*c){
	mhi_host*h=c->host;
	if(!h||!h->rddm)return;
	for(unsigned i=0;i<h->rddm_entries;i++)(void)mhi_free_buf(c,&h->rddm[i]);
	free(h->rddm);
	h->rddm=NULL,h->rddm_entries=0,h->rddm_ready=h->rddm_done=false;
}

int mhi_rddm_alloc(mhi_controller*c){
	mhi_host*h=c->host;
	bhi_vec_entry*vectors;
	size_t remaining;
	unsigned count;
	int r;
	if(!h||!c->rddm_size||h->rddm)return h&&c->rddm_size?0:EINVAL;
	count=(c->rddm_size-1)/c->seg_len+2;
	h->rddm=calloc(count,sizeof(*h->rddm));
	if(!h->rddm)return ENOMEM;
	h->rddm_entries=count;
	remaining=c->rddm_size;
	for(unsigned i=0;i<count-1;i++){
		size_t length=remaining>c->seg_len?c->seg_len:remaining;
		if((r=mhi_alloc_buf(c,&h->rddm[i],length)))goto fail;
		remaining-=length;
	}
	if((r=mhi_alloc_buf(c,&h->rddm[count-1],(count-1)*sizeof(*vectors))))goto fail;
	vectors=h->rddm[count-1].buf;
	for(unsigned i=0;i<count-1;i++){
		vectors[i].dma_addr=htole64(h->rddm[i].dma);
		vectors[i].size=htole64(h->rddm[i].len);
	}
	return 0;
fail:
	mhi_rddm_free(c);
	return r;
}

int mhi_rddm_program(mhi_controller*c){
	mhi_host*h=c->host;
	mhi_buf*table;
	int r;
	if(!h||!h->rddm)return c&&c->rddm_size?ENOMEM:0;
	table=&h->rddm[h->rddm_entries-1];
	h->rddm_sequence=(h->rddm_sequence+1)&0x3fffffffU;
	if(!h->rddm_sequence)h->rddm_sequence=1;
	for(uint32_t off=BHIE_RXVECADDR;off<=BHIE_RXVECSTATUS;off+=4)
		if((r=mhi_write_reg(c,h->bhie+off,0)))return r;
	if((r=mhi_write_db(c,h->bhie+BHIE_RXVECADDR,table->dma))||
		(r=mhi_write_reg(c,h->bhie+BHIE_RXVECSIZE,table->len))||
		(r=mhi_write_reg(c,h->bhie+BHIE_RXVECDB,h->rddm_sequence)))return r;
	h->rddm_ready=true;
	return 0;
}

static int mhi_rddm_read(mhi_host*h,uint64_t offset,void*data,size_t length){
	if(!h||!h->rddm||h->rddm_entries<2)return EINVAL;
	for(unsigned i=0;i<h->rddm_entries-1&&length;i++){
		mhi_buf*b=&h->rddm[i];
		if(offset>=b->len){offset-=b->len;continue;}
		size_t chunk=MIN(length,b->len-(size_t)offset);
		if(!b->buf)return EBADMSG;
		memcpy(data,(uint8_t*)b->buf+offset,chunk);
		data=(uint8_t*)data+chunk,length-=chunk,offset=0;
	}
	return length?EBADMSG:0;
}

int mhi_rddm_sfr(mhi_host*h,char*text,size_t capacity){
	uint32_t header[2];
	uint8_t entry[64];
	uint64_t payload;
	int r;
	if(!text||capacity<2)return EINVAL;
	text[0]=0;
	if((r=mhi_rddm_read(h,0,header,sizeof(header))))return r;
	unsigned size=le32toh(header[1]);
	if(le32toh(header[0])!=1||size<72||size>4096||(size-8)%64)return EBADMSG;
	payload=size;
	for(unsigned offset=8;offset<size;offset+=64){
		uint64_t length;
		if((r=mhi_rddm_read(h,offset,entry,sizeof(entry))))return r;
		memcpy(&length,entry+16,sizeof(length));length=le64toh(length);
		if(length>UINT64_MAX-payload)return EBADMSG;
		if(!memcmp(entry+24,"Q6-SFR\0",7)){
			size_t count=MIN(length,capacity-1);
			if(!count)return EBADMSG;
			if((r=mhi_rddm_read(h,payload,text,count)))return r;
			text[count]=0;
			for(size_t i=0;text[i];i++)if((uint8_t)text[i]<32||(uint8_t)text[i]>126)text[i]=' ';
			return 0;
		}
		payload+=length;
	}
	return ENOENT;
}

/* A bounded identity and CRC are useful even if no filesystem is writable. */
static void mhi_rddm_report(mhi_controller*c,uint32_t status,const char*name){
	mhi_host*h=c->host;
	uint32_t checksum=0;
	file*fo=NULL;
	size_t total=0,written;
	int open_error=0;
	const char*path=c->rddm_path?:"/var/log/ath12k-rddm.bin";
	char reason[512];
	if(!mhi_rddm_sfr(h,reason,sizeof(reason)))dev_warn(c->cntrl_dev,"MHI RDDM SFR: %s",reason);
	for(unsigned i=0;i<h->rddm_entries-1;i++){
		checksum=crc32_update(checksum,h->rddm[i].buf,h->rddm[i].len);
		total+=h->rddm[i].len;
	}
	if(file_open(NULL,&fo,path,FILE_CREATE|FILE_RW)){
		open_error=errno,path="/ath12k-rddm.bin";
		if(file_open(NULL,&fo,path,FILE_CREATE|FILE_RW))open_error=errno,fo=NULL;
		else open_error=0;
	}
	if(fo){
		if(file_truncate(fo,0))open_error=errno;
		for(unsigned i=0;!open_error&&i<h->rddm_entries-1;i++){
			size_t offset=0;
			while(offset<h->rddm[i].len){
				size_t chunk=h->rddm[i].len-offset;
				if(chunk>64*1024)chunk=64*1024;
				if(file_write(fo,(uint8_t*)h->rddm[i].buf+offset,chunk,&written)||
					written!=chunk){open_error=EIO;break;}
				offset+=written;
			}
		}
		if(!open_error&&file_sync(fo))open_error=errno;
		file_unref(fo);
	}
	dev_debug(c->cntrl_dev,"MHI RDDM %s: status 0x%08x, %zu bytes, crc32 0x%08x, %s%s%s",
		name,status,total,checksum,open_error?"write failed: ":"saved to ",
		open_error?strerror(open_error):path,open_error?"":"");
	h->rddm_done=true;
}

static int mhi_rddm_collect(mhi_controller*c){
	mhi_host*h=c->host;
	uint32_t status;
	int r;
	if(h->rddm_done)return EIO;
	if((r=mhi_read_reg(c,h->bhie+BHIE_RXVECSTATUS,&status)))return mhi_fail(h,r);
	if((status>>30)==0)return 0;
	mhi_rddm_report(c,status,(status>>30)==2?"complete":"incomplete");
	return mhi_fail(h,EIO);
}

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
		/* Combined images keep the WLAN ELF after the SBL prefix. */
		if(size-sbl>=SELFMAG&&!memcmp(data+sbl,ELFMAG,SELFMAG))
			data+=sbl,size-=sbl;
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
	if(h->rddm&&(r=mhi_rddm_program(c)))return r;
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
	if(ee==MHI_EE_RDDM&&h->rddm_ready){
		if(h->phase!=MHI_BOOT_RDDM){
			h->phase=MHI_BOOT_RDDM;
			h->deadline=now+c->timeout_ms;
			dev_warn(c->cntrl_dev,"MHI RDDM started");
		}
		if(now>=h->deadline){
			mhi_rddm_report(c,0,"timed out");
			return mhi_fail(h,ETIMEDOUT);
		}
		return mhi_rddm_collect(c);
	}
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
			if((h->ee!=MHI_EE_AMSS&&h->ee!=MHI_EE_WFW)||h->state!=MHI_STATE_M0)
				break;
			/* As Linux on M0 in mission mode: the new image learns the free event slots. */
			for(unsigned i=0;i<h->num_events;i++){
				mhi_ring*ring=&h->events[i].ring;
				r=mhi_write_db(c,h->erdb+i*8,mhi_ring_ptr(ring,ring->wp));
				if(r)
					return mhi_fail(h,r);
			}
			r=mhi_write_db(c,h->chdb+MHI_DEV_WAKE_DB*8,1);
			if(r)
				return mhi_fail(h,r);
			h->phase=MHI_BOOT_RUNNING;
			break;
		default:break;
	}
	return 0;
}
