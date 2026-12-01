/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "rpmb"
#include<kernel/storage/rpmb.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/initdata.h>
#include<errno.h>
#include<string.h>

static spinlock devices_lock=spinlock_initiator;
static rpmb_device*devices;
static char query[8];

REGISTER_CMDLINE(rpmb_query){
	.key="rpmb.query=",
	.type=cmd_cb_str,
	.target.ptr=query,
	.val_len=sizeof(query),
};

static void rpmb_query_init(void){
	rpmb_device*dev;
	rpmb_info info;
	int r;
	if(!query[0])return;
	if(strcmp(query,"info")){log_error("unknown query; no request issued");return;}
	dev=rpmb_device_get();
	if(!dev){log_error("device query stopped: %s",strerror(errno));return;}
	r=rpmb_device_info(dev,&info);
	if(r)log_error("device info stopped: %s",strerror(r));
	else log_debug("UFS device info blocks_512=%u reliable_write_count=%u",info.blocks_512,info.reliable_write_count);
	rpmb_device_put(dev);
}

REGISTER_PROBE_INIT(rpmb_query_init);

int rpmb_device_register(rpmb_device*dev){
	int r=0;
	if(!dev||!dev->reader.submit||!dev->get_info)return EINVAL;
	spinlock_lock(&devices_lock);
	if(dev->registered||dev->users)r=EBUSY;
	else{dev->registered=true;dev->next=devices;devices=dev;}
	spinlock_unlock(&devices_lock);
	return r;
}

int rpmb_device_unregister(rpmb_device*dev){
	rpmb_device**at;
	int r=0;
	if(!dev)return EINVAL;
	spinlock_lock(&devices_lock);
	if(dev->users)r=EBUSY;
	else if(dev->registered){
		for(at=&devices;*at&&*at!=dev;at=&(*at)->next);
		if(!*at)r=EPROTO;
		else{*at=dev->next;dev->next=NULL;dev->registered=false;}
	}
	spinlock_unlock(&devices_lock);
	return r;
}

rpmb_device*rpmb_device_get(void){
	rpmb_device*dev;
	int r=0;
	spinlock_lock(&devices_lock);
	dev=devices;
	if(!dev)r=ENODEV;
	else if(dev->next)r=ENOTUNIQ;
	else if(dev->users==UINT_MAX)r=EOVERFLOW;
	else dev->users++;
	spinlock_unlock(&devices_lock);
	if(r){errno=r;return NULL;}
	return dev;
}

void rpmb_device_put(rpmb_device*dev){
	if(!dev)return;
	spinlock_lock(&devices_lock);
	if(dev->users)dev->users--;
	spinlock_unlock(&devices_lock);
}

int rpmb_device_info(rpmb_device*dev,rpmb_info*info){
	int r;
	if(!dev||!info||!dev->get_info)return EINVAL;
	memset(info,0,sizeof(*info));
	if((r=mutex_lock(&dev->reader.lock))!=0)return r;
	r=dev->get_info(dev->reader.data,info);
	mutex_unlock(&dev->reader.lock);
	if(r)memset(info,0,sizeof(*info));
	return r;
}

static unsigned read16(const uint8_t*p){
	return (unsigned)p[0]<<8|p[1];
}

int rpmb_ufs_readonly_validate(const uint8_t*cdb,unsigned cdb_size,bool send,const void*data,size_t size){
	const uint8_t*p=data;
	uint32_t bytes;
	if(!cdb||cdb_size!=12||!p||!size||size%RPMB_FRAME_SIZE||size/RPMB_FRAME_SIZE>RPMB_MAX_FRAMES)return EINVAL;
	bytes=(uint32_t)cdb[6]<<24|(uint32_t)cdb[7]<<16|(uint32_t)cdb[8]<<8|cdb[9];
	if(cdb[0]!=(send?0xb5:0xa2)||cdb[1]!=0xec||cdb[2]||cdb[3]!=1||
		cdb[4]||cdb[5]||cdb[10]||cdb[11]||bytes!=size)return EINVAL;
	if(!send)return 0;
	if(size!=RPMB_FRAME_SIZE)return EINVAL;
	return rpmb_readonly_validate(p,size,read16(p+510)==RPMB_REQ_READ?
		(size_t)read16(p+506)*RPMB_FRAME_SIZE:RPMB_FRAME_SIZE);
}

int rpmb_reader_init(rpmb_reader*reader,int(*submit)(void*,bool,void*,size_t),void*data){
	if(!reader||!submit)return EINVAL;
	*reader=(rpmb_reader){.submit=submit,.data=data};
	mutex_init(&reader->lock,"rpmb-reader");
	return 0;
}

int rpmb_readonly_validate(const void*request,size_t request_size,size_t response_size){
	const uint8_t*p=request;
	unsigned type,blocks,address;
	if(!p||request_size!=RPMB_FRAME_SIZE||!response_size||
		response_size%RPMB_FRAME_SIZE||response_size/RPMB_FRAME_SIZE>RPMB_MAX_FRAMES)return EINVAL;
	type=read16(p+510),blocks=read16(p+506),address=read16(p+504);
	if(type!=RPMB_REQ_COUNTER&&type!=RPMB_REQ_READ)return EROFS;
	if(type==RPMB_REQ_COUNTER&&(response_size!=RPMB_FRAME_SIZE||blocks||address))return EINVAL;
	if(type==RPMB_REQ_READ&&(!blocks||blocks!=response_size/RPMB_FRAME_SIZE||blocks>65536U-address))return EINVAL;
	for(unsigned i=0;i<510;i++){
		if(i>=484&&i<500)continue;
		if(type==RPMB_REQ_READ&&i>=504&&i<508)continue;
		if(p[i])return EINVAL;
	}
	return 0;
}

int rpmb_readonly_route(rpmb_reader*reader,const void*request,size_t request_size,void*response,size_t response_size){
	uint8_t frame[RPMB_FRAME_SIZE];
	const uint8_t*p=request;
	int r;
	if(!reader||!reader->submit||!response)return EINVAL;
	if(!response_size||response_size%RPMB_FRAME_SIZE||response_size/RPMB_FRAME_SIZE>RPMB_MAX_FRAMES)return EINVAL;
	if(p&&request_size==sizeof(frame)){
		memcpy(frame,p,sizeof(frame));
		p=frame;
	}
	r=rpmb_readonly_validate(p,request_size,response_size);
	if(p&&request_size>=RPMB_FRAME_SIZE&&request_size/RPMB_FRAME_SIZE<=RPMB_MAX_FRAMES){
		for(size_t i=0;i<request_size/RPMB_FRAME_SIZE;i++)
			log_debug("request frame=%zu type=%#x allowed=%u",i,read16(p+i*RPMB_FRAME_SIZE+510),!r);
	}else log_warn("refused malformed request bytes=%zu",request_size);
	memset(response,0,response_size);
	if(r){memset(frame,0,sizeof(frame));return r;}
	r=mutex_lock(&reader->lock);
	if(!r){
		r=reader->submit(reader->data,true,frame,sizeof(frame));
		if(!r)r=reader->submit(reader->data,false,response,response_size);
		mutex_unlock(&reader->lock);
	}
	memset(frame,0,sizeof(frame));
	if(r)memset(response,0,response_size);
	return r;
}
