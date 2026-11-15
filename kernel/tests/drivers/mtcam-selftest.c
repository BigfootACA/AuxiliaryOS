/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mtcam-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/media/mtcam.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include"../../media/core-internal.h"

static unsigned passed,failed;
static uint8_t property_value[16384];
static uint8_t reply[1024];

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: mtcam: %s",message);}
	return good;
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

static int register_slot(media_session*session,uint16_t index,
	media_slot_role role,size_t size){
	file*file=NULL;
	int r=shmem_file_create("mtcam-test-slot",size,FILE_READ|FILE_WRITE,
		&file);
	if(r)return r;
	mutex_lock_uninterruptible(&session->lock);
	if(session->slots[index].registered)r=EEXIST;
	else session->slots[index]=(media_slot){.file=file,.size=size,
		.role=role,.width=64,.height=64,.stride=64,.registered=true};
	mutex_unlock(&session->lock);
	if(r)file_unref(file);
	return r;
}

int mtcam_media_init(void);

static int mtcam_selftest(void){
	int r=mtcam_media_init();
	if(!check(!r,"register the virtual camera"))goto out;
	size_t length=0;
	r=ipcbus_kproperty_get("/kernel/camera/mtcam0","Graph",property_value,
		sizeof(property_value),&length,NULL);
	ipcbus_view graph=ipcbus_view_root(property_value,length,NULL);
	ipcbus_view entities=ipcbus_view_get(graph,"entities");
	ipcbus_view links=ipcbus_view_get(graph,"links");
	check(!r&&ipcbus_view_type(graph)==IPCBUS_TYPE_MAP&&
		ipcbus_view_count(entities)>=5&&ipcbus_view_count(links)>=4,
		"the camera graph describes a sensor pipeline");
	media_device*device=media_device_find("mtcam0");
	if(!check(device!=NULL,"find the camera media device"))goto out;
	static ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"codec");ipcbus_write_string(&writer,"camera");
	ipcbus_write_key(&writer,"direction");
	ipcbus_write_string(&writer,"capture");
	ipcbus_write_key(&writer,"width");ipcbus_write_int(&writer,64);
	ipcbus_write_key(&writer,"height");ipcbus_write_int(&writer,64);
	ipcbus_write_map_end(&writer);
	const void*config;
	size_t config_len=0;
	r=ipcbus_writer_finish(&writer,&config,&config_len);
	mm_struct*mm=mm_new();
	media_session*session=NULL;
	if(!r)r=mm?0:ENOMEM;
	if(!r)r=media_session_create(device,"camera","capture",config,config_len,
		0,task_current()->pid,task_current()->tgid,mm,&session);
	ipcbus_writer_fini(&writer);
	if(!check(!r&&session,"create a camera session")){
		if(mm)mm_unref(mm);
		goto out;
	}
	uintn_t user=0x5a000000;
	r=mm_map_area(mm,user+session->ring_size+PAGE_SIZE,PAGE_SIZE,
		VM_READ|VM_WRITE,VM_SHARED,NULL,0);
	uintn_t doorbell=user+session->ring_size+PAGE_SIZE;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,1);
	ipcbus_write_map_end(&writer);
	const void*request;
	size_t request_len=0,out_len=0;
	int32_t status=0;
	if(!r)r=ipcbus_writer_finish(&writer,&request,&request_len);
	if(!r)r=ipcbus_kconn_call(NULL,session->path,"Configure",request,
		request_len,reply,sizeof(reply),&out_len,&status,0);
	ipcbus_writer_fini(&writer);
	if(!r)r=status;
	if(!r)r=register_slot(session,64,MEDIA_SLOT_FRAME,4096);
	if(!r)r=register_slot(session,65,MEDIA_SLOT_STATS,256);
	uint8_t settings[8]={40,0,0,0,0,0,0,0};
	memcpy(session->param,settings,sizeof(settings));
	aux_media_sqe params={.opcode=AUX_MEDIA_OP_SET_PARAMS,.generation=1,
		.param_size=sizeof(settings),.user_data=0x8000000};
	if(!r)r=submit(session,session->ring,mm,doorbell,&params);
	aux_media_cqe cqe;
	if(!r)for(unsigned i=0;i<1024;i++){
		if(pop_cqe(session,&cqe)&&cqe.user_data==0x8000000)break;
		task_msleep(1);
	}
	check(!r&&!cqe.result,"SET_PARAMS stores the latest camera settings");
	aux_media_sqe capture={.opcode=AUX_MEDIA_OP_CAPTURE,.generation=1,
		.nr_slots=2,.slots={64,65},.user_data=0x8000001};
	if(!r)r=submit(session,session->ring,mm,doorbell,&capture);
	bool frame=false,request_done=false,pattern=false;
	uint32_t meta_offset=0;
	if(!r)for(unsigned i=0;i<1024;i++){
		if(!pop_cqe(session,&cqe)){task_msleep(1);continue;}
		if(cqe.flags&AUX_CQE_FRAME){
			frame=true;
			meta_offset=cqe.aux32;
		}
		if(cqe.flags&AUX_CQE_REQUEST_DONE){
			request_done=true;
			meta_offset=cqe.aux32;
		}
		if(frame&&request_done)break;
	}
	if(frame){
		shmem_kmapping*map=NULL;
		void*address=NULL;
		if(!shmem_kmap(session->slots[64].file,0,4096,false,&map,&address)){
			uint8_t*p=address;
			pattern=p[0]!=p[1]||p[0]!=p[64];
			shmem_kunmap(map);
		}
	}
	mtcam_result result={0};
	if(meta_offset+MTCAM_RESULT_SIZE<=session->hdr->meta_size)
		memcpy(&result,(uint8_t*)session->meta+meta_offset,
			sizeof(result));
	check(!r&&frame&&request_done&&pattern&&result.sequence==1&&
		result.exposure_applied==40,
		"CAPTURE fills streams and reports request metadata");
	media_session_close(session);
	mm_unref(mm);
out:
	log_info("mtcam self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mtcam,"mtcam",
	"virtual camera graph, capture and metadata",mtcam_selftest,
	SELFTEST_DEFAULT);
