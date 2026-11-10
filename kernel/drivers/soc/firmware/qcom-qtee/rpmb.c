/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-qtee-rpmb"
#include"qcom-qtee.h"
#include"qcom-qtee-rpmb.h"
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static unsigned frame16(const uint8_t*p){
	return (unsigned)p[0]<<8|p[1];
}

int qcom_qtee_rpmb_init(qcom_qtee_rpmb*rpmb,rpmb_device*device){
	int r;
	if(!rpmb||!device)return EINVAL;
	*rpmb=(qcom_qtee_rpmb){.device=device};
	r=rpmb_device_info(device,&rpmb->info);
	if(!r&&(!rpmb->info.blocks_512||!rpmb->info.reliable_write_count))r=EPROTO;
	if(r)rpmb->stopped=true;
	return r;
}

static int read_validate(qcom_qtee_rpmb*rpmb,const uint8_t*p,size_t size,unsigned*frames){
	unsigned total=qcom_qtee_read32(p+4),offset=qcom_qtee_read32(p+12);
	unsigned address,blocks;
	const uint8_t*f;
	int r=0;
	if(!total||total>RPMB_MAX_FRAMES||total>(size-20)/RPMB_FRAME_SIZE||
		offset<20||offset>size||(offset&3U)||total>(size-offset)/RPMB_FRAME_SIZE)return EINVAL;
	f=p+offset;
	address=frame16(f+504),blocks=frame16(f+506);
	if(frame16(f+510)!=RPMB_REQ_READ)r=EROFS;
	else r=rpmb_readonly_validate(f,RPMB_FRAME_SIZE,(size_t)total*RPMB_FRAME_SIZE);
	if((uint64_t)address+blocks>(uint64_t)rpmb->info.blocks_512*2U&&!r)r=ERANGE;
	log_debug("frame=0 type=%#x allowed=%u",frame16(f+510),!r);
	for(unsigned i=1;i<total;i++){
		bool empty=true;
		f=p+offset+i*RPMB_FRAME_SIZE;
		for(unsigned j=0;j<RPMB_FRAME_SIZE;j++)if(f[j]){empty=false;break;}
		log_debug("frame=%u type=%#x empty=%u allowed=%u",i,frame16(f+510),empty,empty);
		if(!empty&&!r)r=EROFS;
	}
	*frames=total;
	return r;
}

static void log_refused_frames(const uint8_t*p,size_t size){
	unsigned offset=qcom_qtee_read32(p+12),count=qcom_qtee_read32(p+4);
	if(offset<20||offset>size)return;
	if(count>(size-offset)/RPMB_FRAME_SIZE)count=(size-offset)/RPMB_FRAME_SIZE;
	for(unsigned i=0;i<count;i++){
		const uint8_t*f=p+offset+i*RPMB_FRAME_SIZE;
		uint32_t counter=(uint32_t)frame16(f+500)<<16|frame16(f+502);
		log_debug("frame=%u type=%#x address=%u block_count=%u counter=%u allowed=0",
			i,frame16(f+510),frame16(f+504),frame16(f+506),counter);
	}
}

int qcom_qtee_rpmb_dispatch(qcom_qtee_rpmb*rpmb,void*buffer,size_t size){
	uint8_t*p,*out;
	unsigned command,version,frames=0;
	size_t used=20;
	int r=0;
	if(!rpmb||!rpmb->device||!buffer||size<40||size>QCOM_QTEE_RPMB_SIZE)return EINVAL;
	if(!rpmb->info.blocks_512){rpmb->stopped=true;return EINVAL;}
	p=malloc(size*2U);
	if(!p){memset(buffer,0,size);rpmb->stopped=true;return ENOMEM;}
	out=p+size;
	memcpy(p,buffer,size);
	command=qcom_qtee_read32(p),version=qcom_qtee_read32(p+4);
	rpmb->requests++;
	log_debug("request=%u command=%#x count_or_version=%u offset=%u bytes=%zu stopped=%u",
		rpmb->requests,command,version,qcom_qtee_read32(p+12),size,rpmb->stopped);
	if(command==0x103){
		unsigned offset=qcom_qtee_read32(p+12);
		bool valid=offset>=24&&offset<=size;
		log_debug("wrapper word8=%u word16=%u write_size_valid=%u write_size=%u",
			qcom_qtee_read32(p+8),qcom_qtee_read32(p+16),valid,valid?qcom_qtee_read32(p+20):0);
	}
	memset(out,0,size);
	qcom_qtee_write32(out,command);
	if(rpmb->stopped)r=EROFS;
	else if(command==0x102){
		r=read_validate(rpmb,p,size,&frames);
		/* Only the first frame reaches storage, after checking the whole tail. */
		if(!r){
			const uint8_t*f=p+qcom_qtee_read32(p+12);
			unsigned address=frame16(f+504);
			size_t bytes=(size_t)frames*RPMB_FRAME_SIZE;
			log_debug("read start=%u blocks=%u end=%u",address,frames,address+frames);
			r=rpmb_readonly_route(&rpmb->device->reader,f,RPMB_FRAME_SIZE,out+used,bytes);
			if(!r){
				used+=bytes,rpmb->reads++;
				log_debug("read response_bytes=%zu data_bytes=%u MAC_logged=0",bytes,frames*256U);
			}
		}
	}else r=EROFS;
	if(r)log_refused_frames(p,size);
	if(r){memset(out+20,0,size-20);used=20;}
	qcom_qtee_write32(out+4,(uint32_t)-r);
	qcom_qtee_write32(out+8,(uint32_t)(used-20));
	qcom_qtee_write32(out+12,20);
	if(r){rpmb->stopped=true;log_warn("refused command=%#x error=%d; session stopped",command,r);}
	memcpy(buffer,out,size);
	crypto_memzero(p,size*2U);
	free(p);
	return r;
}
