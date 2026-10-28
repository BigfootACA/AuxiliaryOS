/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-qtee-rpmb"
#include"qcom-qtee.h"
#include"qcom-qtee-rpmb.h"
#include<kernel/core/log.h>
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
	unsigned total=qcom_qtee_read32(p+4),offset=qcom_qtee_read32(p+12),sum=0;
	unsigned count,kind=0;
	int r=0;
	if(!total||total>RPMB_MAX_FRAMES||total>(size-20)/RPMB_FRAME_SIZE||offset<20||offset>size)return EINVAL;
	count=(total-1U)/rpmb->info.reliable_write_count+1U;
	if(count>(size-offset)/RPMB_FRAME_SIZE)return EINVAL;
	for(unsigned i=0;i<count;i++){
		const uint8_t*f=p+offset+i*RPMB_FRAME_SIZE;
		unsigned type=frame16(f+510),blocks=type==RPMB_REQ_COUNTER?1U:frame16(f+506);
		int error=rpmb_readonly_validate(f,RPMB_FRAME_SIZE,(size_t)blocks*RPMB_FRAME_SIZE);
		log_info("frame=%u type=%#x allowed=%u",i,type,!error);
		if(error&&!r)r=error;
		if(i&&kind!=type&&!r)r=EINVAL;
		kind=type;
		if(blocks>rpmb->info.reliable_write_count||blocks>total-sum){if(!r)r=EINVAL;}else sum+=blocks;
	}
	if(sum!=total&&!r)r=EINVAL;
	*frames=count;
	return r;
}

static void log_refused_frames(const uint8_t*p,size_t size){
	unsigned offset=qcom_qtee_read32(p+12),count=qcom_qtee_read32(p+4);
	if(offset<20||offset>size)return;
	if(count>(size-offset)/RPMB_FRAME_SIZE)count=(size-offset)/RPMB_FRAME_SIZE;
	for(unsigned i=0;i<count;i++)
		log_warn("frame=%u type=%#x allowed=0",i,frame16(p+offset+i*RPMB_FRAME_SIZE+510));
}

int qcom_qtee_rpmb_dispatch(qcom_qtee_rpmb*rpmb,void*buffer,size_t size){
	uint8_t*p,*out;
	unsigned command,version,frames=0;
	size_t used=20;
	int r=0;
	if(!rpmb||!rpmb->device||!buffer||size<40||size>QCOM_QTEE_RPMB_SIZE)return EINVAL;
	if(!rpmb->info.reliable_write_count){rpmb->stopped=true;return EINVAL;}
	p=malloc(size*2U);
	if(!p){memset(buffer,0,size);rpmb->stopped=true;return ENOMEM;}
	out=p+size;
	memcpy(p,buffer,size);
	command=qcom_qtee_read32(p),version=qcom_qtee_read32(p+4);
	log_info("request=%u command=%#x count_or_version=%u offset=%u bytes=%zu stopped=%u",
		++rpmb->requests,command,version,qcom_qtee_read32(p+12),size,rpmb->stopped);
	memset(out,0,size);
	qcom_qtee_write32(out,command);
	if(rpmb->stopped)r=EROFS;
	else if(command==0x101){
		if(version!=1&&version!=2)r=ENOTSUP;
		else{
			qcom_qtee_write32(out+4,version);
			qcom_qtee_write32(out+12,rpmb->info.blocks_512);
			qcom_qtee_write32(out+16,rpmb->info.reliable_write_count);
			if(version==2)qcom_qtee_write32(out+20,9);
		}
	}else if(command==0x103){
		r=read_validate(rpmb,p,size,&frames);
		/* Validate the complete private batch before the first transfer. */
		for(unsigned i=0;!r&&i<frames;i++){
			const uint8_t*f=p+qcom_qtee_read32(p+12)+i*RPMB_FRAME_SIZE;
			unsigned blocks=frame16(f+510)==RPMB_REQ_COUNTER?1U:frame16(f+506);
			size_t bytes=(size_t)blocks*RPMB_FRAME_SIZE;
			r=rpmb_readonly_route(&rpmb->device->reader,f,RPMB_FRAME_SIZE,out+used,bytes);
			if(!r){used+=bytes;rpmb->reads++;}
		}
	}else r=EROFS;
	if(command!=0x101){
		if(command!=0x103||rpmb->stopped)log_refused_frames(p,size);
		if(r){memset(out+20,0,size-20);used=20;}
		qcom_qtee_write32(out+4,(uint32_t)-r);
		qcom_qtee_write32(out+8,(uint32_t)(used-20));
		qcom_qtee_write32(out+12,20);
	}else if(r)qcom_qtee_write32(out+8,(uint32_t)-r);
	if(r){rpmb->stopped=true;log_warn("refused command=%#x error=%d; session stopped",command,r);}
	memcpy(buffer,out,size);
	memset(p,0,size*2U);
	free(p);
	return r;
}
