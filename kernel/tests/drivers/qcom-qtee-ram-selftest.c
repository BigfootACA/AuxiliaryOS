/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/soc/firmware/qcom-qtee/qcom-qtee-ram.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

typedef struct ram_mock{
	unsigned allocations,frees,free_calls;
	bool fail_alloc,fail_free,invalid;
	qcom_qtee_buffer last;
}ram_mock;

static int ram_alloc(void*data,size_t size,qcom_qtee_buffer*b){
	ram_mock*m=data;
	m->allocations++;
	if(m->fail_alloc)return ENOMEM;
	b->size=round_up(size,PAGE_SIZE);
	b->data=malloc(b->size);
	if(!b->data)return ENOMEM;
	memset(b->data,0xa5,b->size);
	b->address=0x10000000U+(uint64_t)m->allocations*0x10000U;
	if(m->invalid)b->address++;
	m->last=*b;
	return 0;
}

static int ram_free(void*data,qcom_qtee_buffer*b){
	ram_mock*m=data;
	m->free_calls++;
	if(m->fail_free)return EIO;
	m->frees++;
	free(b->data);
	*b=(qcom_qtee_buffer){0};
	return 0;
}

static const qcom_qtee_ram_ops ram_ops={.alloc=ram_alloc,.free=ram_free};

static void map_request(uint8_t*m,uint32_t id){
	memset(m,0,128);
	qcom_qtee_write32(m+4,QCOM_QTEE_NS_BIT);
	qcom_qtee_write32(m+12,0x1110);
	qcom_qtee_write32(m+16,40);
	qcom_qtee_write32(m+20,24);
	qcom_qtee_write32(m+24,id);
}

static void async_request(uint8_t*m,const uint32_t*ids,unsigned count){
	memset(m,0,128);
	qcom_qtee_write32(m,1U<<16);
	qcom_qtee_write32(m+4,0xffff);
	qcom_qtee_write32(m+8,count);
	for(unsigned i=0;i<count;i++)qcom_qtee_write32(m+12+4U*i,ids[i]);
}

static bool zeros(const void*data,size_t size){
	const uint8_t*p=data;
	for(size_t i=0;i<size;i++)if(p[i])return false;
	return true;
}

typedef struct listener_call{
	unsigned calls;
	size_t size;
}listener_call;

static int listener_dispatch(void*data,void*buffer,size_t size){
	listener_call*call=data;
	call->calls++,call->size=size;
	memset(buffer,0x33,size);
	return 0;
}

static void listener_request(uint8_t*wire,uint32_t id){
	memset(wire,0,128);
	qcom_qtee_write32(wire+4,id);
	qcom_qtee_write32(wire+12,0x4020);
	qcom_qtee_write32(wire+16,64);qcom_qtee_write32(wire+20,16);
	qcom_qtee_write32(wire+24,80);qcom_qtee_write32(wire+28,4);
}

static int qcom_qtee_ram_selftest(void){
	qcom_qtee_pool*p=NULL,*other=NULL;
	ram_mock mock={0};
	uint8_t wire[128],saved[128],image[7]={1,2,3,4,5,6,7};
	uint32_t ram=0,map=0,ids[QCOM_QTEE_OBJECT_LIMIT];
	unsigned passed=0,failed=0;
	#define check(c,w) do{if(c){passed++;}else{failed++;log_error("FAIL: %s",w);}}while(0)
	check(!qcom_qtee_pool_create(&p,&ram_ops,&mock)&&!qcom_qtee_pool_create(&other,&ram_ops,&mock),"create separate owned-memory pools");
	if(!p||!other)return ENOMEM;
	check(!qcom_qtee_ram_create(p,image,sizeof(image),&ram)&&ram,"create immutable image object");
	if(!ram)return ENOMEM;
	qcom_qtee_pool*invalid=p;
	check(qcom_qtee_pool_create(&invalid,NULL,&mock)==EINVAL&&!invalid,"invalid pool creation clears output handle");
	map=ram;
	check(qcom_qtee_ram_create(p,image,0,&map)==EINVAL&&!map&&
		!qcom_qtee_object_retain(p,ram)&&!qcom_qtee_object_release(p,ram),"invalid image clears output without consuming existing object");
	map=ram;
	check(qcom_qtee_listener_create(p,QCOM_QTEE_LISTENER_COUNT,&map)==EINVAL&&!map,"invalid listener clears output handle");
	check(!memcmp(mock.last.data,image,sizeof(image))&&zeros(mock.last.data+sizeof(image),mock.last.size-sizeof(image)),"owned allocation zero padded before sharing");
	image[0]=99;
	check(*(uint8_t*)mock.last.data==1,"RAM image copies caller bytes");
	check(qcom_qtee_pool_destroy(p)==EBUSY,"live object prevents pool destruction");
	map_request(wire,ram);
	check(!qcom_qtee_pool_callback(other,wire,sizeof(wire))&&(int32_t)qcom_qtee_read32(wire)==-92&&
		!qcom_qtee_read32(wire+32)&&zeros(wire+40,24),"foreign pool cannot map object");
	map_request(wire,ram);
	check(!qcom_qtee_pool_callback(p,wire,sizeof(wire))&&!qcom_qtee_read32(wire)&&
		qcom_qtee_read32(wire+40)==mock.last.address&&qcom_qtee_read32(wire+48)==mock.last.size&&
		qcom_qtee_read32(wire+56)==QCOM_SCM_PERM_READ&&qcom_qtee_read32(wire+20)==20,"MAP_REGION returns only owned pages with read permission");
	map=qcom_qtee_read32(wire+32);
	check(map&&map!=ram&&!qcom_qtee_object_retain(p,map)&&!qcom_qtee_object_release(p,map),"mapping supports balanced retain and release");
	check(!qcom_qtee_object_release(p,ram)&&!mock.frees,"mapping pins parent after external reference drops");
	check(qcom_qtee_object_release(p,ram)==EBADF&&qcom_qtee_object_retain(p,ram)==EBADF,"pinned parent cannot be externally revived or overreleased");
	map_request(wire,ram);
	check(!qcom_qtee_pool_callback(p,wire,sizeof(wire))&&(int32_t)qcom_qtee_read32(wire)==-92,"released parent cannot create another mapping");
	mock.fail_free=true;
	check(qcom_qtee_object_release(p,map)==EIO&&!mock.frees,"failed backend cleanup retains mapping and parent");
	mock.fail_free=false;
	check(!qcom_qtee_object_release(p,map)&&mock.frees==1&&qcom_qtee_object_release(p,map)==EBADF,"mapping cleanup retry releases memory once");
	map_request(wire,ram);
	check(!qcom_qtee_pool_callback(p,wire,sizeof(wire))&&(int32_t)qcom_qtee_read32(wire)==-92,"stale parent ID cannot map freed pages");
	mock.fail_alloc=true;
	check(qcom_qtee_ram_create(p,image,sizeof(image),&ram)==ENOMEM&&!ram,"allocator failure exposes no handle");
	mock.fail_alloc=false,mock.invalid=true,mock.fail_free=true;
	check(qcom_qtee_ram_create(p,image,sizeof(image),&ram)==EIO&&ram,"failed invalid-allocation cleanup returns retained handle");
	map_request(wire,ram);
	check(!qcom_qtee_pool_callback(p,wire,sizeof(wire))&&(int32_t)qcom_qtee_read32(wire)==-92&&
		qcom_qtee_object_retain(p,ram)==EBADF,"invalid retained allocation cannot map or retain");
	mock.fail_free=false,mock.invalid=false;
	check(!qcom_qtee_object_release(p,ram),"retry invalid allocation cleanup");
	check(qcom_qtee_ram_create(p,image,0,&ram)==EINVAL&&
		qcom_qtee_ram_create(p,image,QCOM_QTEE_RAM_LIMIT+1U,&ram)==EINVAL,"image size bounded before allocator");
	check(!qcom_qtee_ram_create(p,image,sizeof(image),&ram),"create slot exhaustion image");
	for(unsigned i=0;i<QCOM_QTEE_OBJECT_LIMIT-1U;i++){
		map_request(wire,ram);
		check(!qcom_qtee_pool_callback(p,wire,sizeof(wire))&&!qcom_qtee_read32(wire),"create bounded mapping registry entry");
		ids[i]=qcom_qtee_read32(wire+32);
	}
	map_request(wire,ram);
	check(!qcom_qtee_pool_callback(p,wire,sizeof(wire))&&(int32_t)qcom_qtee_read32(wire)==-93&&!qcom_qtee_read32(wire+32),"registry exhaustion creates no mapping");
	check(!qcom_qtee_object_release(p,ram),"drop exhausted registry parent reference");
	for(unsigned i=0;i<QCOM_QTEE_OBJECT_LIMIT-1U;i++)check(!qcom_qtee_object_release(p,ids[i]),"release every mapping pin");
	for(unsigned service=0;service<QCOM_QTEE_LISTENER_COUNT;service++){
		check(!qcom_qtee_listener_create(p,service,&ram),"create typed denial listener");
		map_request(wire,ram);
		check(!qcom_qtee_pool_callback(p,wire,sizeof(wire))&&(int32_t)qcom_qtee_read32(wire)==-92,"listener cannot act as RAM region");
		for(unsigned method=0;method<8;method++)for(unsigned shape=0;shape<4;shape++){
			static const uint32_t methods[]={0,1,2,3,4,5,0x7fff,0xfffd};
			unsigned allocations=mock.allocations,frees=mock.free_calls;
			memset(wire,0,sizeof(wire));
			qcom_qtee_write32(wire+4,ram);
			qcom_qtee_write32(wire+8,methods[method]);
			qcom_qtee_write32(wire+12,0x1111);
			qcom_qtee_write32(wire+16,48);qcom_qtee_write32(wire+20,16);
			qcom_qtee_write32(wire+24,shape==1?120:shape==2?16:shape==3?81:80);
			qcom_qtee_write32(wire+28,16);
			qcom_qtee_write32(wire+32,0x12345678);
			qcom_qtee_write32(wire+40,0x12345678);
			memset(wire+48,method&1?0xff:0x5a,16);
			memset(wire+80,0xa5,16);
			memcpy(saved,wire,sizeof(wire));
			int r=qcom_qtee_pool_callback(p,wire,sizeof(wire));
			check(shape?(r==EPROTO&&!memcmp(wire,saved,sizeof(wire))):
				(!r&&(int32_t)qcom_qtee_read32(wire)==-96&&zeros(wire+80,16)&&
				zeros(wire+40,8)&&!qcom_qtee_read32(wire+28)&&!memcmp(wire+48,saved+48,16)),
				"RPMB GPT file time deny every opaque method and malformed output");
			check(mock.allocations==allocations&&mock.free_calls==frees,"listener denial dispatches no allocator or backend operation");
		}
		memset(wire,0,sizeof(wire));
		qcom_qtee_write32(wire+4,ram);qcom_qtee_write32(wire+8,0xfffe);
		check(!qcom_qtee_pool_callback(p,wire,sizeof(wire))&&!qcom_qtee_read32(wire),"universal callback retain");
		qcom_qtee_write32(wire+8,0xffff);
		check(!qcom_qtee_pool_callback(p,wire,sizeof(wire))&&!qcom_qtee_read32(wire)&&
			!qcom_qtee_object_release(p,ram),"universal callback release balances listener references");
	}
	check(!qcom_qtee_listener_create(p,QCOM_QTEE_LISTENER_FILE,&ids[0])&&
		!qcom_qtee_listener_create(p,QCOM_QTEE_LISTENER_TIME,&ids[1])&&
		!qcom_qtee_object_retain(p,ids[0]),"prepare multi-message async references");
	async_request(wire,ids,1);
	qcom_qtee_write32(wire+16,0x10002);qcom_qtee_write32(wire+20,0xffff);
	qcom_qtee_write32(wire+24,2);qcom_qtee_write32(wire+28,ids[0]);qcom_qtee_write32(wire+32,ids[1]);
	check(!qcom_qtee_pool_async(p,wire,sizeof(wire))&&zeros(wire,sizeof(wire))&&
		qcom_qtee_object_release(p,ids[0])==EBADF&&qcom_qtee_object_release(p,ids[1])==EBADF,"aligned async stream releases full batch");
	check(!qcom_qtee_listener_create(p,QCOM_QTEE_LISTENER_GPT,&ids[0]),"prepare async validation reference");
	for(unsigned bad=0;bad<7;bad++){
		ids[1]=ids[0];
		async_request(wire,ids,bad==0?2:1);
		size_t size=sizeof(wire);
		switch(bad){
			case 1:qcom_qtee_write32(wire,0x20000);break;
			case 2:qcom_qtee_write32(wire+4,1);break;
			case 3:qcom_qtee_write32(wire+8,UINT32_MAX);break;
			case 4:size=15;break;
			case 5:qcom_qtee_write32(wire+12,0x8fffffff);break;
			case 6:wire[127]=1;break;
		}
		memcpy(saved,wire,sizeof(wire));
		check(qcom_qtee_pool_async(p,wire,size)!=0&&!memcmp(wire,saved,sizeof(wire)),"malformed async batch is atomic and preserves retry input");
	}
	check(!qcom_qtee_object_release(p,ids[0]),"invalid async batches consumed no references");
	check(!qcom_qtee_listener_create(p,QCOM_QTEE_LISTENER_FILE,&ids[0])&&
		!qcom_qtee_ram_create(p,image,sizeof(image),&ids[1])&&
		!qcom_qtee_listener_create(p,QCOM_QTEE_LISTENER_TIME,&ids[2]),"prepare async cleanup failure batch");
	async_request(wire,ids,3);
	mock.fail_free=true;
	check(qcom_qtee_pool_async(p,wire,sizeof(wire))==EIO&&!qcom_qtee_read32(wire+12)&&
		qcom_qtee_read32(wire+16)==ids[1]&&qcom_qtee_read32(wire+20)==ids[2],"async cleanup failure records only consumed IDs");
	mock.fail_free=false;
	check(!qcom_qtee_pool_async(p,wire,sizeof(wire))&&zeros(wire,sizeof(wire)),"async retry never releases consumed IDs twice");
	listener_call call={0};
	check(!qcom_qtee_ram_create_shared(p,100,&ram)&&!qcom_qtee_listener_create(p,QCOM_QTEE_LISTENER_RPMB,&map)&&
		!qcom_qtee_listener_bind(p,map,ram,listener_dispatch,&call),"bind only owned writable memory to RPMB callback");
	check(qcom_qtee_listener_bind(other,map,ram,listener_dispatch,&call)==EINVAL&&
		qcom_qtee_listener_bind(p,map,ram,listener_dispatch,&call)==EINVAL,"foreign and repeated listener binding rejected");
	map_request(wire,ram);
	check(!qcom_qtee_pool_callback(p,wire,sizeof(wire))&&!qcom_qtee_read32(wire)&&
		qcom_qtee_read32(wire+56)==(QCOM_SCM_PERM_READ|QCOM_SCM_PERM_WRITE),"explicit shared memory mapping grants read and write");
	ids[0]=qcom_qtee_read32(wire+32);
	check(!qcom_qtee_object_release(p,ids[0]),"release shared memory mapping");
	qcom_qtee_arg args[2]={{.object=map},{.object=ram}};
	check(qcom_qtee_encode(wire,sizeof(wire),9,0,args,0x200)==EINVAL,"default encoder still rejects NS object exports");
	check(qcom_qtee_pool_encode(other,wire,sizeof(wire),9,0,args,0x200)==EBADF,"foreign pool cannot export NS objects");
	args[1].object=0x8fffffff;
	check(qcom_qtee_pool_encode(p,wire,sizeof(wire),9,0,args,0x200)==EBADF,"late invalid object prevents every export reference");
	args[1].object=ram;
	check(!qcom_qtee_pool_encode(p,wire,sizeof(wire),9,0,args,0x200)&&
		!qcom_qtee_decode(wire,sizeof(wire),9,0,args,0x200),"owned NS input objects encode and decode without accepting NS outputs");
	ids[0]=map,ids[1]=ram;
	async_request(wire,ids,2);
	check(!qcom_qtee_pool_receive(p,wire,sizeof(wire),false),"async release consumes exported references");
	listener_request(wire,map);
	qcom_qtee_write32(wire+24,72);
	check(qcom_qtee_pool_receive(p,wire,sizeof(wire),true)==EPROTO&&!call.calls,"overlapping callback buffers cannot hide async tail");
	listener_request(wire,map);
	check(!qcom_qtee_pool_receive(p,wire,sizeof(wire),true)&&!qcom_qtee_pool_callback(p,wire,sizeof(wire))&&
		!qcom_qtee_read32(wire)&&call.calls==1&&call.size==100&&zeros(wire+32,32)&&
		!qcom_qtee_read32(wire+20)&&qcom_qtee_read32(wire+28)==4&&zeros(wire+64,20),
		"listener dispatch returns zero embedded offsets, is64 and object outputs");
	unsigned frees=mock.frees;
	check(!qcom_qtee_object_release(p,ram)&&mock.frees==frees,"bound listener holds shared memory after caller drops reference");
	check(!qcom_qtee_object_release(p,map)&&mock.frees==frees+1,"listener release drops final memory reference");
	check(!qcom_qtee_pool_destroy(p)&&!qcom_qtee_pool_destroy(other)&&mock.frees+1==mock.allocations,"all owned allocations and pool objects released");
	log_info("=== Qualcomm QTEE RAM self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_qtee_ram,"qcom-qtee-ram","Qualcomm owned RAM and refusal self test",qcom_qtee_ram_selftest,SELFTEST_DEFAULT);
