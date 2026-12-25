/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mtcodec-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/media/mtcodec.h>
#include<kernel/media/params.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task-api.h>
#include<kernel/task/exec.h>
#include<kernel/tests/selftest.h>
#include"../../media/core-internal.h"

extern void mtcodec_test_set_frame_hook(void(*hook)(void));

static unsigned passed,failed;
static uint8_t reply[2048];

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: mtcodec: %s",message);}
	return good;
}

typedef struct test_ring{
	media_session*session;
	file*ring;
	mm_struct*mm;
	uintn_t doorbell;
}test_ring;

static void build_config(ipcbus_writer*w,const char*direction,uint32_t width,
	uint32_t height,const char*fault){
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"codec");ipcbus_write_string(w,"fwht");
	ipcbus_write_key(w,"direction");ipcbus_write_string(w,direction);
	ipcbus_write_key(w,"width");ipcbus_write_int(w,width);
	ipcbus_write_key(w,"height");ipcbus_write_int(w,height);
	if(fault){
		ipcbus_write_key(w,"fault");ipcbus_write_string(w,fault);
	}
	ipcbus_write_map_end(w);
}

static int open_test_session(media_device*device,const char*direction,
	uint32_t width,uint32_t height,const char*fault,test_ring*out){
	static uintn_t user_ring=0x55000000;
	static ipcbus_writer writer;
	const void*data;
	size_t len=0;
	build_config(&writer,direction,width,height,fault);
	int r=ipcbus_writer_finish(&writer,&data,&len);
	if(r){ipcbus_writer_fini(&writer);return r;}
	mm_struct*mm=mm_new();
	if(!mm){ipcbus_writer_fini(&writer);return ENOMEM;}
	media_session*session=NULL;
	r=media_session_create(device,"fwht",direction,data,len,0,
		task_current()->pid,task_current()->tgid,mm,&session);
	ipcbus_writer_fini(&writer);
	if(r){mm_unref(mm);return r;}
	r=mm_map_area(mm,user_ring+session->ring_size+PAGE_SIZE,PAGE_SIZE,
		VM_READ|VM_WRITE,VM_SHARED,NULL,0);
	if(r){media_session_close(session);media_session_put(session);
		mm_unref(mm);return r;}
	*out=(test_ring){.session=session,.ring=session->ring,.mm=mm,
		.doorbell=user_ring+session->ring_size+PAGE_SIZE};
	user_ring+=0x4000000;
	return 0;
}

static int configure_session(media_session*session,uint32_t generation){
	static ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"generation");
	ipcbus_write_int(&writer,generation);
	ipcbus_write_map_end(&writer);
	const void*data;
	size_t len=0,out=0;
	int32_t status=0;
	int r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kconn_call(NULL,session->path,"Configure",data,len,reply,
		sizeof(reply),&out,&status,0);
	ipcbus_writer_fini(&writer);
	return r?:status;
}

static void close_test_session(test_ring*ring){
	media_session_close(ring->session);
	media_session_put(ring->session);
	mm_unref(ring->mm);
	*ring=(test_ring){0};
}

static int register_slot_flags(media_session*session,uint16_t index,
	media_slot_role role,size_t size,file_flag flags){
	file*file=NULL;
	int r=shmem_file_create("mtcodec-test-slot",size,flags,&file);
	if(r)return r;
	mutex_lock_uninterruptible(&session->lock);
	media_slot*slot=&session->slots[index];
	if(slot->registered)r=EEXIST;
	else *slot=(media_slot){.file=file,.size=size,.role=role,
		.registered=true};
	mutex_unlock(&session->lock);
	if(r)file_unref(file);
	return r;
}

static int register_slot(media_session*session,uint16_t index,
	media_slot_role role,size_t size){
	return register_slot_flags(session,index,role,size,
		FILE_READ|FILE_WRITE);
}

static int slot_copy_in(media_session*session,uint16_t index,
	const void*data,size_t offset,size_t size){
	shmem_kmapping*map=NULL;
	void*address=NULL;
	int r=shmem_kmap(session->slots[index].file,0,session->slots[index].size,
		true,&map,&address);
	if(!r)memcpy((uint8_t*)address+offset,data,size);
	if(map)shmem_kunmap(map);
	return r;
}

static int slot_copy_out(media_session*session,uint16_t index,void*data,
	size_t offset,size_t size){
	shmem_kmapping*map=NULL;
	void*address=NULL;
	int r=shmem_kmap(session->slots[index].file,0,session->slots[index].size,
		false,&map,&address);
	if(!r)memcpy(data,(uint8_t*)address+offset,size);
	if(map)shmem_kunmap(map);
	return r;
}

static int submit(media_session*session,file*ring,mm_struct*mm,
	uintn_t doorbell,const aux_media_sqe*sqe){
	uint32_t tail=__atomic_load_n(&session->hdr->sq_tail,__ATOMIC_ACQUIRE);
	memcpy((uint8_t*)session->sq+(uint64_t)(tail&(session->hdr->sq_entries-1))*
		AUX_MEDIA_SQE_SIZE,sqe,sizeof(*sqe));
	__atomic_store_n(&session->hdr->sq_tail,tail+1,__ATOMIC_RELEASE);
	uint32_t count=1;
	if(mm_copy_to_user(mm,doorbell,&count,sizeof(count)))return EFAULT;
	size_t writes=0;
	return file_write_user(ring,mm,doorbell,sizeof(count),&writes);
}

static bool pop_cqe(media_session*session,aux_media_cqe*out){
	uint32_t head=__atomic_load_n(&session->hdr->cq_head,__ATOMIC_ACQUIRE);
	uint32_t tail=__atomic_load_n(&session->hdr->cq_tail,__ATOMIC_ACQUIRE);
	if(head==tail)return false;
	*out=*(aux_media_cqe*)((uint8_t*)session->cq+(uint64_t)(head&
		(session->hdr->cq_entries-1))*AUX_MEDIA_CQE_SIZE);
	__atomic_store_n(&session->hdr->cq_head,head+1,__ATOMIC_RELEASE);
	return true;
}

static int submit_wait(media_session*session,file*ring,mm_struct*mm,
	uintn_t doorbell,const aux_media_sqe*sqe,aux_media_cqe*out){
	int r=submit(session,ring,mm,doorbell,sqe);
	if(r)return r;
	for(unsigned i=0;i<2048;i++){
		if(pop_cqe(session,out))return 0;
		task_msleep(1);
	}
	return ETIMEDOUT;
}

static void fill_pattern(uint8_t*raw,uint32_t width,uint32_t height,
	uint32_t seed){
	for(uint32_t y=0;y<height;y++)
		for(uint32_t x=0;x<width;x++)
			raw[(size_t)y*width+x]=(uint8_t)((x*3+y*5+seed)&0xff);
}

static bool image_psnr_threshold(const uint8_t*expected,
	const uint8_t*actual,size_t size){
	uint64_t mse=0;
	for(size_t i=0;i<size;i++){
		int difference=(int)expected[i]-(int)actual[i];
		mse+=(uint64_t)(difference*difference);
	}
	/* 10*log10(255^2/mse) >= 35 is mse <= 20.6. */
	return mse<=(uint64_t)size*20;
}

static int encode_one(media_device*device,uint32_t width,uint32_t height,
	uint32_t seed,uint8_t*encoded,size_t*encoded_size,uint8_t*raw_out){
	test_ring ring={0};
	int r=open_test_session(device,"encode",width,height,NULL,&ring);
	if(r)return r;
	r=configure_session(ring.session,1);
	size_t raw_size=(size_t)width*height;
	size_t bitstream_size=MTCODEC_HEADER_SIZE+raw_size*sizeof(int16_t);
	if(!r)r=register_slot(ring.session,64,MEDIA_SLOT_FRAME,raw_size);
	if(!r)r=register_slot(ring.session,0,MEDIA_SLOT_BITSTREAM,bitstream_size);
	uint8_t*raw=raw_out?:malloc(raw_size);
	if(!raw)r=ENOMEM;
	fill_pattern(raw,width,height,seed);
	if(!r)r=slot_copy_in(ring.session,64,raw,0,raw_size);
	aux_media_sqe sqe={.opcode=AUX_MEDIA_OP_ENCODE,.generation=1,
		.nr_slots=2,.slots={64,0},.user_data=0x7000000};
	aux_media_cqe cqe;
	if(!r)r=submit_wait(ring.session,ring.ring,ring.mm,ring.doorbell,&sqe,
		&cqe);
	if(!r&&(cqe.result||!cqe.aux32))r=EIO;
	if(!r)*encoded_size=cqe.aux32;
	if(!r)r=slot_copy_out(ring.session,0,encoded,0,*encoded_size);
	close_test_session(&ring);
	if(!raw_out)free(raw);
	return r;
}

static int decode_full(const uint8_t*encoded,size_t encoded_size,
	uint32_t width,uint32_t height,uint8_t*raw_out,bool split){
	media_device*device=media_device_find("mtcodec-stateful0");
	if(!device)return ENODEV;
	test_ring ring={0};
	int r=open_test_session(device,"decode",width,height,NULL,&ring);
	if(r)return r;
	r=configure_session(ring.session,1);
	size_t raw_size=(size_t)width*height;
	if(!r)r=register_slot(ring.session,0,MEDIA_SLOT_BITSTREAM,encoded_size);
	if(!r)r=register_slot(ring.session,64,MEDIA_SLOT_FRAME,raw_size);
	if(!r)r=slot_copy_in(ring.session,0,encoded,0,encoded_size);
	aux_media_cqe cqe;
	aux_media_sqe give={.opcode=AUX_MEDIA_OP_GIVE_FRAME,.generation=1,
		.nr_slots=1,.slots={64},.user_data=0x7100000};
	if(!r)r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&give);
	if(!r&&!split){
		aux_media_sqe decode={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
			.nr_slots=1,.slots={0},.bytes=encoded_size,
			.user_data=0x7100001};
		r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&decode);
	}
	bool split_frame=false;
	aux_media_cqe split_cqe={0};
	if(!r&&split){
		size_t at=0;
		static const size_t pieces[]={1,3,7,13,31,67,127};
		unsigned piece=0;
		while(at<encoded_size){
			size_t size=pieces[piece++%ARRAY_SIZE(pieces)];
			if(size>encoded_size-at)size=encoded_size-at;
			aux_media_sqe decode={.opcode=AUX_MEDIA_OP_DECODE,
				.generation=1,.nr_slots=1,.slots={0},
				.bytes=size,.user_data=0x7100002+piece};
			r=slot_copy_in(ring.session,0,encoded+at,0,size);
			if(!r)r=submit(ring.session,ring.ring,ring.mm,
				ring.doorbell,&decode);
			if(r)break;
			bool decoded=false;
			for(unsigned i=0;i<2048;i++){
				aux_media_cqe chunk_cqe;
				if(!pop_cqe(ring.session,&chunk_cqe)){
					task_msleep(1);
					continue;
				}
				if(chunk_cqe.flags&AUX_CQE_FRAME){
					split_frame=true;
					split_cqe=chunk_cqe;
				}
				if(chunk_cqe.user_data==decode.user_data){
					if(chunk_cqe.result<0)r=-chunk_cqe.result;
					decoded=true;
					break;
				}
			}
			if(!r&&!decoded)r=ETIMEDOUT;
			if(r)break;
			at+=size;
		}
	}
	bool frame=false;
	if(!r&&split&&split_frame){
		frame=true;
		cqe=split_cqe;
	}else if(!r)for(unsigned i=0;i<4096;i++){
		if(!pop_cqe(ring.session,&cqe)){task_msleep(1);continue;}
		if(cqe.flags&AUX_CQE_FRAME&&cqe.result==0){frame=true;break;}
		if(cqe.result<0){r=-cqe.result;break;}
	}
	if(!r&&!frame)r=EIO;
	if(!r)r=slot_copy_out(ring.session,64,raw_out,0,raw_size);
	close_test_session(&ring);
	return r;
}

static int source_change_test(void){
	media_device*device=media_device_find("mtcodec-stateful0");
	if(!device)return ENODEV;
	uint8_t*encoded1=malloc(MTCODEC_HEADER_SIZE+64*64*2);
	uint8_t*encoded2=malloc(MTCODEC_HEADER_SIZE+128*128*2);
	uint8_t*raw1=malloc(64*64),*raw2=malloc(128*128);
	uint8_t*decoded=malloc(128*128);
	size_t size1=0,size2=0;
	int r=ENOMEM;
	if(!encoded1||!encoded2||!raw1||!raw2||!decoded)goto out;
	r=encode_one(device,64,64,11,encoded1,&size1,raw1);
	if(!r)r=encode_one(device,128,128,22,encoded2,&size2,raw2);
	if(r)goto out;
	test_ring ring={0};
	r=open_test_session(device,"decode",64,64,NULL,&ring);
	if(r)goto out;
	r=configure_session(ring.session,1);
	if(!r)r=register_slot(ring.session,0,MEDIA_SLOT_BITSTREAM,
		size1>size2?size1:size2);
	if(!r)r=register_slot(ring.session,64,MEDIA_SLOT_FRAME,128*128);
	if(!r)r=slot_copy_in(ring.session,0,encoded1,0,size1);
	aux_media_sqe give={.opcode=AUX_MEDIA_OP_GIVE_FRAME,.generation=1,
		.nr_slots=1,.slots={64},.user_data=0x7200000};
	aux_media_sqe decode={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
		.nr_slots=1,.slots={0},.bytes=size1,.user_data=0x7200001};
	if(!r)r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&give);
	if(!r)r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&decode);
	aux_media_cqe cqe;
	if(!r)for(unsigned i=0;i<2048;i++){
		if(pop_cqe(ring.session,&cqe)&&cqe.flags&AUX_CQE_FRAME)break;
		task_msleep(1);
	}
	slot_copy_in(ring.session,0,encoded2,0,size2);
	give.generation=1;give.user_data=0x7200002;
	decode.generation=1;decode.bytes=size2;decode.user_data=0x7200003;
	if(!r)r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&give);
	if(!r)r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&decode);
	bool source_change=false,estale=false;
	if(!r)for(unsigned i=0;i<2048;i++){
		if(!pop_cqe(ring.session,&cqe)){task_msleep(1);continue;}
		if((cqe.flags&AUX_CQE_EVENT)&&
		   AUX_MEDIA_EVENT_CODE(cqe.pts_or_event)==
		   AUX_MEDIA_EVENT_SOURCE_CHANGE)source_change=true;
		if(cqe.result==-ESTALE)estale=true;
		if(source_change)break;
	}
	check(source_change&&estale,
		"a resolution change emits SOURCE_CHANGE and ESTALEs old work");
	aux_media_sqe stale={.opcode=AUX_MEDIA_OP_NOP,.generation=1,
		.user_data=0x7200004};
	if(!r)r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&stale);
	if(!r)for(unsigned i=0;i<2048;i++){
		if(!pop_cqe(ring.session,&cqe)){task_msleep(1);continue;}
		if(cqe.user_data==0x7200004)break;
	}
	check(cqe.result==-ESTALE,"generation 1 is stale after SOURCE_CHANGE");
	if(!r)r=configure_session(ring.session,2);
	give.generation=2;give.user_data=0x7200005;
	if(!r)r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&give);
	bool output=false;
	if(!r)for(unsigned i=0;i<2048;i++){
		if(!pop_cqe(ring.session,&cqe)){task_msleep(1);continue;}
		if((cqe.flags&AUX_CQE_FRAME)&&cqe.result==0){output=true;break;}
	}
	if(!r&&output)r=slot_copy_out(ring.session,64,decoded,0,128*128);
	check(!r&&output&&image_psnr_threshold(raw2,decoded,128*128),
		"configured generation 2 decodes the new resolution");
	close_test_session(&ring);
out:
	free(encoded1);free(encoded2);free(raw1);free(raw2);free(decoded);
	return r;
}

static int stateless_bad_param(void){
	media_device*device=media_device_find("mtcodec-stateless0");
	if(!device)return ENODEV;
	test_ring ring={0};
	int r=open_test_session(device,"decode",64,64,NULL,&ring);
	if(r)return r;
	r=configure_session(ring.session,1);
	size_t payload=64*64*sizeof(int16_t);
	uint8_t*payload_data=malloc(payload);
	if(!payload_data){close_test_session(&ring);return ENOMEM;}
	for(size_t i=0;i<payload;i++)payload_data[i]=(uint8_t)(i*13U);
	if(!r)r=register_slot(ring.session,0,MEDIA_SLOT_BITSTREAM,payload);
	if(!r)r=register_slot(ring.session,64,MEDIA_SLOT_FRAME,64*64);
	if(!r)r=slot_copy_in(ring.session,0,payload_data,0,payload);
	mtcodec_frame_params params={.magic=MTCODEC_PARAM_MAGIC,
		.type=MTCODEC_PARAM_FRAME,.size=sizeof(params),
		.version=MTCODEC_PARAM_VERSION,.width=64,.height=64,
		.payload_size=payload,.checksum=0,.frame_id=1,
		.destination_slot=64,.reference_slot=AUX_MEDIA_SLOT_NONE};
	memcpy(ring.session->param,&params,sizeof(params));
	aux_media_sqe sqe={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
		.nr_slots=2,.slots={0,64},.param_size=sizeof(params),
		.bytes=payload,.user_data=0x7300000};
	aux_media_cqe cqe;
	r=submit_wait(ring.session,ring.ring,ring.mm,ring.doorbell,&sqe,&cqe);
	check(!r&&cqe.result==-EBADMSG,"a bad stateless checksum is rejected");
	params.size=sizeof(params)-1;
	memcpy(ring.session->param,&params,sizeof(params));
	sqe.user_data=0x7300001;
	r=submit_wait(ring.session,ring.ring,ring.mm,ring.doorbell,&sqe,&cqe);
	check(!r&&cqe.result==-EINVAL,"a short stateless parameter block is rejected");
	params.size=sizeof(params);
	params.payload_size=payload+1;
	memcpy(ring.session->param,&params,sizeof(params));
	sqe.user_data=0x7300002;
	r=submit_wait(ring.session,ring.ring,ring.mm,ring.doorbell,&sqe,&cqe);
	check(!r&&cqe.result==-EINVAL,"an out-of-range stateless payload is rejected");
	params.payload_size=payload;
	params.reference_slot=64;
	memcpy(ring.session->param,&params,sizeof(params));
	sqe.nr_slots=3;sqe.slots[2]=64;sqe.user_data=0x7300003;
	r=submit_wait(ring.session,ring.ring,ring.mm,ring.doorbell,&sqe,&cqe);
	check(!r&&cqe.result==-EINVAL,
		"a stateless destination used as reference is rejected");
	params.reference_slot=AUX_MEDIA_SLOT_NONE;
	params.destination_slot=65;
	params.checksum=mtcodec_checksum(payload_data,payload);
	if(!register_slot(ring.session,65,MEDIA_SLOT_FRAME,64*64-1)){
		memcpy(ring.session->param,&params,sizeof(params));
		sqe.nr_slots=2;sqe.slots[1]=65;sqe.user_data=0x7300004;
		r=submit_wait(ring.session,ring.ring,ring.mm,ring.doorbell,&sqe,
			&cqe);
		check(!r&&cqe.result==-ENOSPC,
			"a destination smaller than the decoded frame is rejected");
	}
	params.payload_size=16*1024*1024+1;
	params.destination_slot=64;
	memcpy(ring.session->param,&params,sizeof(params));
	sqe.nr_slots=2;sqe.slots[1]=64;sqe.user_data=0x7300005;
	r=submit_wait(ring.session,ring.ring,ring.mm,ring.doorbell,&sqe,&cqe);
	check(!r&&cqe.result==-EINVAL,
		"an oversized stateless payload is rejected");
	free(payload_data);
	close_test_session(&ring);
	return 0;
}

static int fault_test(void){
	media_device*device=media_device_find("mtcodec-stateful0");
	if(!device)return ENODEV;
	test_ring ring={0};
	int r=open_test_session(device,"decode",64,64,"firmware-crash",&ring);
	if(r)return r;
	r=configure_session(ring.session,1);
	size_t raw_size=64*64;
	if(!r)r=register_slot(ring.session,64,MEDIA_SLOT_FRAME,raw_size);
	aux_media_sqe give={.opcode=AUX_MEDIA_OP_GIVE_FRAME,.generation=1,
		.nr_slots=1,.slots={64},.user_data=0x7400000};
	aux_media_cqe cqe;
	r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&give);
	bool failed_job=false,error_event=false;
	if(!r)for(unsigned i=0;i<2048;i++){
		if(!pop_cqe(ring.session,&cqe)){task_msleep(1);continue;}
		if(cqe.user_data==0x7400000&&cqe.result==-ESHUTDOWN)
			failed_job=true;
		if((cqe.flags&AUX_CQE_EVENT)&&
		   AUX_MEDIA_EVENT_CODE(cqe.pts_or_event)==AUX_MEDIA_EVENT_ERROR)
			error_event=true;
		if(failed_job&&error_event)break;
	}
	check(!r&&failed_job&&error_event&&
		ring.session->state==MEDIA_SESSION_FAILED&&
		(ring.session->hdr->flags&AUX_RING_FAILED),
		"firmware crash fails the session with ESHUTDOWN");
	r=configure_session(ring.session,1);
	check(!r&&ring.session->state==MEDIA_SESSION_RUNNING&&
		!(ring.session->hdr->flags&AUX_RING_FAILED),
		"Configure recovers a failed mtcodec session");
	close_test_session(&ring);
	return 0;
}

static int session_flush(media_session*session){
	static uint8_t answer[128];
	static ipcbus_writer writer;
	const void*data;
	size_t len=0;
	int32_t status=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	int r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kconn_call(NULL,session->path,"Flush",data,len,answer,
		sizeof(answer),&len,&status,0);
	ipcbus_writer_fini(&writer);
	return r?:status;
}

static int wait_user_cqe(media_session*session,uint64_t user_data,
	aux_media_cqe*out){
	for(unsigned i=0;i<2048;i++){
		aux_media_cqe cqe;
		if(!pop_cqe(session,&cqe)){task_msleep(1);continue;}
		if(cqe.user_data!=user_data)continue;
		*out=cqe;
		return 0;
	}
	return ETIMEDOUT;
}

static unsigned count_user_cqes(media_session*session,uint64_t user_data,
	int*result){
	unsigned count=0;
	aux_media_cqe cqe;
	while(pop_cqe(session,&cqe))
		if(cqe.user_data==user_data){count++;*result=cqe.result;}
	return count;
}

static int readonly_frame_test(const uint8_t*encoded,size_t encoded_size){
	media_device*device=media_device_find("mtcodec-stateful0");
	if(!device)return ENODEV;
	test_ring ring={0};
	int r=open_test_session(device,"decode",64,64,NULL,&ring);
	if(r)return r;
	r=configure_session(ring.session,1);
	if(!r)r=register_slot(ring.session,0,MEDIA_SLOT_BITSTREAM,
		encoded_size);
	if(!r)r=register_slot_flags(ring.session,64,MEDIA_SLOT_FRAME,64*64,
		FILE_READ);
	if(!r)r=slot_copy_in(ring.session,0,encoded,0,encoded_size);
	aux_media_sqe decode={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
		.nr_slots=1,.slots={0},.bytes=(uint32_t)encoded_size,
		.user_data=0x7500000};
	aux_media_cqe cqe;
	if(!r)r=submit_wait(ring.session,ring.ring,ring.mm,ring.doorbell,
		&decode,&cqe);
	if(!r&&cqe.result)r=-cqe.result;
	aux_media_sqe give={.opcode=AUX_MEDIA_OP_GIVE_FRAME,.generation=1,
		.nr_slots=1,.slots={64},.user_data=0x7500001};
	if(!r)r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&give);
	for(unsigned i=0;i<2000&&!r;i++){
		int result=0;
		unsigned count=count_user_cqes(ring.session,0x7500001,&result);
		if(count)r=count==1&&result==-EACCES?0:EIO;
		else task_msleep(1);
	}
	check(!r,"a read-only frame slot completes its job exactly once");
	close_test_session(&ring);
	return 0;
}

static int second_source_change_test(const uint8_t*encoded,
	size_t encoded_size){
	media_device*device=media_device_find("mtcodec-stateful0");
	if(!device)return ENODEV;
	test_ring ring={0};
	int r=open_test_session(device,"decode",128,128,NULL,&ring);
	if(r)return r;
	r=configure_session(ring.session,1);
	if(!r)r=register_slot(ring.session,0,MEDIA_SLOT_BITSTREAM,
		encoded_size);
	if(!r)r=register_slot(ring.session,64,MEDIA_SLOT_FRAME,128*128);
	if(!r)r=slot_copy_in(ring.session,0,encoded,0,encoded_size);
	aux_media_sqe decode={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
		.nr_slots=1,.slots={0},.bytes=(uint32_t)encoded_size,
		.user_data=0x7510000};
	aux_media_cqe cqe;
	if(!r)r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&decode);
	if(!r)r=wait_user_cqe(ring.session,0x7510000,&cqe);
	if(!r&&cqe.result)r=-cqe.result;
	mutex_lock_uninterruptible(&ring.session->lock);
	ring.session->state=MEDIA_SESSION_DRAINING;
	mutex_unlock(&ring.session->lock);
	aux_media_sqe give={.opcode=AUX_MEDIA_OP_GIVE_FRAME,.generation=2,
		.nr_slots=1,.slots={64},.user_data=0x7510001};
	if(!r)r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&give);
	for(unsigned i=0;i<2000&&!r;i++){
		int result=0;
		unsigned count=count_user_cqes(ring.session,0x7510001,&result);
		if(count)r=count==1&&result==-ESTALE?0:EIO;
		else task_msleep(1);
	}
	check(!r,"a failed second SOURCE_CHANGE completes its job exactly once");
	close_test_session(&ring);
	return 0;
}

static volatile bool frame_hook_entered,frame_hook_release;
static void frame_hook(void){
	__atomic_store_n(&frame_hook_entered,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&frame_hook_release,__ATOMIC_ACQUIRE))
		task_msleep(1);
}

static int flush_race_test(const uint8_t*encoded,size_t encoded_size){
	media_device*device=media_device_find("mtcodec-stateful0");
	if(!device)return ENODEV;
	test_ring ring={0};
	int r=open_test_session(device,"decode",64,64,NULL,&ring);
	if(r)return r;
	r=configure_session(ring.session,1);
	if(!r)r=register_slot(ring.session,0,MEDIA_SLOT_BITSTREAM,
		encoded_size);
	if(!r)r=register_slot(ring.session,64,MEDIA_SLOT_FRAME,64*64);
	if(!r)r=slot_copy_in(ring.session,0,encoded,0,encoded_size);
	aux_media_sqe decode={.opcode=AUX_MEDIA_OP_DECODE,.generation=1,
		.nr_slots=1,.slots={0},.bytes=(uint32_t)encoded_size,
		.user_data=0x7520000};
	aux_media_cqe cqe;
	if(!r)r=submit_wait(ring.session,ring.ring,ring.mm,ring.doorbell,
		&decode,&cqe);
	if(!r&&cqe.result)r=-cqe.result;
	__atomic_store_n(&frame_hook_entered,false,__ATOMIC_RELEASE);
	__atomic_store_n(&frame_hook_release,false,__ATOMIC_RELEASE);
	mtcodec_test_set_frame_hook(frame_hook);
	aux_media_sqe give={.opcode=AUX_MEDIA_OP_GIVE_FRAME,.generation=1,
		.nr_slots=1,.slots={64},.user_data=0x7520001};
	if(!r)r=submit(ring.session,ring.ring,ring.mm,ring.doorbell,&give);
	for(unsigned i=0;i<2000&&!__atomic_load_n(&frame_hook_entered,
		__ATOMIC_ACQUIRE);i++)task_msleep(1);
	if(!r&&!__atomic_load_n(&frame_hook_entered,__ATOMIC_ACQUIRE))r=ETIMEDOUT;
	if(!r)r=session_flush(ring.session);
	__atomic_store_n(&frame_hook_release,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<2000&&!r;i++){
		int result=0;
		unsigned count=count_user_cqes(ring.session,0x7520001,&result);
		if(count)r=count==1&&!result?0:EIO;
		else task_msleep(1);
	}
	mtcodec_test_set_frame_hook(NULL);
	check(!r,"Flush and the worker complete a frame job exactly once");
	close_test_session(&ring);
	return 0;
}

static int mediactl_test(const uint8_t*encoded,size_t encoded_size,
	const uint8_t*raw,uint32_t width,uint32_t height){
	file*input=NULL,*console=NULL,*null=NULL;
	task*child=NULL;
	int code=-1,r=0;
	const char*path="/tmp/mediactl-selftest.fwht";
	if(file_open(NULL,&input,path,FILE_CREATE|FILE_RW))return errno;
	if((r=file_truncate(input,0)))goto out;
	size_t written=0;
	if((r=file_write(input,encoded,encoded_size,&written))||
	   written!=encoded_size){r=r?:EIO;goto out;}
	file_unref(input),input=NULL;
	if((r=file_open_retry(NULL,&console,"/dev/console",FILE_WRITE)))goto out;
	if((r=file_open_retry(NULL,&null,"/dev/null",FILE_READ)))goto out;
	char expected[16];
	snprintf(expected,sizeof(expected),"%08x",
		mtcodec_checksum(raw,(size_t)width*height));
	char*argv[]={"/bin/mediactl","decode",(char*)path,expected,NULL};
	child=user_task_create_format_args("mediactl",argv[0],argv,NULL,"elf",
		NULL,NULL);
	if(!child){r=errno?:ENOMEM;goto out;}
	if((r=user_task_set_stdio(child,null,console,console)))goto out;
	if((r=task_start(child)))goto out;
	r=selftest_task_join(child,&code);
	child=NULL;
	if(!r&&code)r=EIO;
out:
	if(child)user_task_discard(child);
	file_unref(input);
	file_unref(console);
	file_unref(null);
	return r;
}

static int mtcodec_selftest(void){
	passed=failed=0;
	int r=mtcodec_media_init();
	if(r){failed++;log_error("FAIL: mtcodec init: %d",r);return r;}
	media_device*device=media_device_find("mtcodec-stateful0");
	size_t encoded_cap=MTCODEC_HEADER_SIZE+64*64*2;
	uint8_t*encoded=malloc(encoded_cap);
	uint8_t*raw=malloc(64*64);
	uint8_t*decoded=malloc(64*64);
	size_t encoded_size=0;
	if(!encoded||!raw||!decoded){free(encoded);free(raw);free(decoded);
		return ENOMEM;}
	r=encode_one(device,64,64,7,encoded,&encoded_size,raw);
	check(!r&&encoded_size>MTCODEC_HEADER_SIZE,
		"stateful encode emits a complete FWHT frame");
	if(!r)r=decode_full(encoded,encoded_size,64,64,decoded,false);
	check(!r&&image_psnr_threshold(raw,decoded,64*64),
		"stateful encode/decode round trip reaches the PSNR threshold");
	r=mediactl_test(encoded,encoded_size,raw,64,64);
	check(!r,"mediactl decodes the encoded file through libauxmedia");
	memset(decoded,0,64*64);
	r=decode_full(encoded,encoded_size,64,64,decoded,true);
	check(!r&&image_psnr_threshold(raw,decoded,64*64),
		"arbitrarily split stateful bitstream decodes identically");
	r=source_change_test();
	check(!r,"resolution change flow completes");
	r=stateless_bad_param();
	check(!r,"stateless validation table completes");
	r=fault_test();
	check(!r,"fault recovery flow completes");
	r=readonly_frame_test(encoded,encoded_size);
	check(!r,"read-only frame failure is single-completion");
	r=second_source_change_test(encoded,encoded_size);
	check(!r,"second source-change failure is single-completion");
	r=flush_race_test(encoded,encoded_size);
	check(!r,"Flush and worker are serialized");
	check((uint64_t)mtcodec_payload_size(4096,4096)==(uint64_t)4096*4096*2,
		"maximum-dimension payload arithmetic stays exact");
	check(sizeof(aux_media_h264_sps)==1048&&
		sizeof(aux_media_hevc_sps)==40&&
		sizeof(aux_media_vp9_frame)==168&&
		sizeof(aux_media_av1_frame)==1784,
		"codec parameter headers match Linux V4L2 control sizes");
	free(encoded);free(raw);free(decoded);
	log_info("mtcodec self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mtcodec,"mtcodec",
	"FWHT stateful/stateless codec and fault recovery",mtcodec_selftest,
	SELFTEST_DEFAULT);
