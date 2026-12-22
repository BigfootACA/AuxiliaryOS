/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "media-drain-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/tests/selftest.h>
#include"../../media/core-internal.h"

/*
 * A DRAIN handed to a device, or held by the core for a device without
 * a drain op, completes exactly once on every way out of the session.
 */

enum{UD_DECODE=0xd000,UD_DRAIN=0xd001,UD_DRAIN2=0xd002,LOG_MAX=64};

typedef enum drain_path{
	PATH_EOS,PATH_FLUSH,PATH_CLOSE,PATH_DEATH,PATH_FAIL,PATH_COUNT,
}drain_path;

static const char*const path_names[]={"eos","flush","close","death","fail"};

static unsigned passed,failed;
static mutex fake_lock=mutex_initiator("media-drain-fake");
static media_job*fake_held;
static media_job*fake_drain;
static unsigned fake_drains;
static aux_media_cqe cqe_log[LOG_MAX];
static unsigned cqe_count;

static bool check(bool good,const char*mode,const char*path,
	const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: media-drain: %s/%s: %s",mode,path,message);
	}
	return good;
}

static int fake_configure(media_session*session,ipcbus_view config,
	media_format*out){
	(void)session,(void)config;
	*out=(media_format){.width=64,.height=64,.coded_min_buffers=1,
		.raw_min_buffers=1,.coded_format="test",.raw_fourcc="FWHT"};
	return 0;
}

static int fake_submit(media_session*session,media_job*job){
	(void)session;
	mutex_lock_uninterruptible(&fake_lock);
	int r=fake_held?EBUSY:0;
	if(!r)fake_held=job;
	mutex_unlock(&fake_lock);
	return r;
}

static int fake_drain_op(media_session*session,media_job*job){
	(void)session;
	mutex_lock_uninterruptible(&fake_lock);
	int r=fake_drain?EBUSY:0;
	if(!r)fake_drain=job,fake_drains++;
	mutex_unlock(&fake_lock);
	return r;
}

/* Give back what the device holds: the frame first, then the drain. */
static void fake_return(int result,bool frame,bool drain){
	mutex_lock_uninterruptible(&fake_lock);
	media_job*held=frame?fake_held:NULL;
	media_job*dr=drain?fake_drain:NULL;
	if(frame)fake_held=NULL;
	if(drain)fake_drain=NULL;
	mutex_unlock(&fake_lock);
	if(held)media_job_complete(held,result,0,held->sqe.pts,
		AUX_MEDIA_SLOT_NONE,0,0);
	if(dr)media_job_complete(dr,result,result?0:AUX_CQE_EOS,dr->sqe.pts,
		AUX_MEDIA_SLOT_NONE,0,0);
}

static void fake_flush(media_session*session){
	(void)session;
	fake_return(-ECANCELED,true,true);
}

static void fake_close(media_session*session){
	(void)session;
	fake_return(-ECANCELED,true,true);
}

static const media_device_ops ops_drain={
	.configure=fake_configure,.submit=fake_submit,.flush=fake_flush,
	.close=fake_close,.drain=fake_drain_op,
};

static const media_device_ops ops_plain={
	.configure=fake_configure,.submit=fake_submit,.flush=fake_flush,
	.close=fake_close,
};

static const char*const fake_profiles[]={"baseline",NULL};
static const char*const fake_coded[]={"test",NULL};
static const char*const fake_modifiers[]={"linear",NULL};
static const char*const fake_features[]={"test",NULL};
static const media_caps_raw fake_raw[]={{.fourcc="FWHT",
	.modifiers=fake_modifiers}};
static const media_caps fake_caps[]={{
	.codec="test",.direction="decode",.model="stateful",
	.profiles=fake_profiles,.coded_formats=fake_coded,
	.max_bitstream_size=1024*1024,.raw=fake_raw,.nraw=1,
	.width={16,4096,1},.height={16,4096,1},.max_mbps=1000000,
	.max_sessions=1,.frame_slots={1,16},.bitstream_slots=16,
	.align={16,16,4096},.features=fake_features,
}};
static const media_device_info fake_info={
	.driver="media-drain-test",.bus_info="virtual",
	.model="media drain self test",.firmware="none",.version=1,
};
static const media_device_desc desc_drain={
	.name="draintest0",.info=&fake_info,.caps=fake_caps,
	.ncaps=ARRAY_SIZE(fake_caps),.ops=&ops_drain,.max_sessions=1,
};
static const media_device_desc desc_plain={
	.name="draintest1",.info=&fake_info,.caps=fake_caps,
	.ncaps=ARRAY_SIZE(fake_caps),.ops=&ops_plain,.max_sessions=1,
};

static int call_empty(ipcbus_kconn*conn,const char*path,const char*method){
	static uint8_t reply[128];
	ipcbus_writer w;
	const void*data;
	size_t len=0;
	int32_t status=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	if(!strcmp(method,"Configure")){
		ipcbus_write_key(&w,"generation");
		ipcbus_write_int(&w,1);
	}
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call(conn,path,method,data,len,reply,
		sizeof(reply),&len,&status,0);
	ipcbus_writer_fini(&w);
	return r?:status?-status:0;
}

static int open_session(media_device*dev,ipcbus_kconn*conn,
	media_session**session,file**ring){
	static uint8_t reply[512];
	ipcbus_writer w;
	const void*data;
	size_t len=0;
	int32_t status=0;
	ipcbus_khandle handles[1];
	size_t nhandles=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"codec");ipcbus_write_string(&w,"test");
	ipcbus_write_key(&w,"direction");ipcbus_write_string(&w,"decode");
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(conn,dev->path,"CreateSession",data,
		len,NULL,0,reply,sizeof(reply),&len,&status,0,handles,1,
		&nhandles);
	ipcbus_writer_fini(&w);
	if(!r&&(status||nhandles!=1||!handles[0].file))r=status?-status:EIO;
	if(r){
		if(nhandles&&handles[0].file)file_unref(handles[0].file);
		return r;
	}
	*ring=handles[0].file;
	mutex_lock_uninterruptible(&dev->lock);
	*session=dev->sessions;
	mutex_unlock(&dev->lock);
	return call_empty(conn,(*session)->path,"Configure");
}

static int submit(media_session*session,file*ring,mm_struct*mm,
	uintn_t count_address,uint8_t opcode,uint64_t user_data){
	aux_media_sqe sqe={.opcode=opcode,.generation=1,.user_data=user_data};
	uint32_t tail=__atomic_load_n(&session->hdr->sq_tail,__ATOMIC_ACQUIRE);
	memcpy((uint8_t*)session->sq+(uint64_t)(tail&(session->hdr->sq_entries-
		1))*AUX_MEDIA_SQE_SIZE,&sqe,sizeof(sqe));
	__atomic_store_n(&session->hdr->sq_tail,tail+1,__ATOMIC_RELEASE);
	uint32_t doorbell=1;
	if(mm_copy_to_user(mm,count_address,&doorbell,sizeof(doorbell)))
		return EFAULT;
	size_t writes=0;
	return file_write_user(ring,mm,count_address,sizeof(doorbell),&writes);
}

static void collect(media_session*session){
	for(;;){
		uint32_t head=__atomic_load_n(&session->hdr->cq_head,
			__ATOMIC_ACQUIRE);
		uint32_t tail=__atomic_load_n(&session->hdr->cq_tail,
			__ATOMIC_ACQUIRE);
		if(head==tail)return;
		aux_media_cqe cqe=*(aux_media_cqe*)((uint8_t*)session->cq+
			(uint64_t)(head&(session->hdr->cq_entries-1))*
			AUX_MEDIA_CQE_SIZE);
		__atomic_store_n(&session->hdr->cq_head,head+1,__ATOMIC_RELEASE);
		if(cqe_count<LOG_MAX)cqe_log[cqe_count++]=cqe;
	}
}

static unsigned seen(uint64_t user_data,aux_media_cqe*last){
	unsigned n=0;
	for(unsigned i=0;i<cqe_count;i++)if(cqe_log[i].user_data==user_data){
		n++;
		if(last)*last=cqe_log[i];
	}
	return n;
}

/* Bounded: a DRAIN that never completes is a failure, not a hang. */
static bool wait_seen(media_session*session,uint64_t user_data){
	for(unsigned i=0;i<2000&&!seen(user_data,NULL);i++){
		collect(session);
		if(!seen(user_data,NULL))task_msleep(1);
	}
	return seen(user_data,NULL)!=0;
}

static bool wait_closed(media_session*session){
	selftest_wait_while(!media_session_closing(session))task_msleep(1);
	return media_session_closing(session);
}

/* The DRAIN sits with the device, or with the core worker, behind a frame. */
static bool drain_pending(media_session*session,bool device_drains){
	selftest_wait_while(({
		mutex_lock_uninterruptible(&fake_lock);
		bool ready=device_drains?fake_drain!=NULL:fake_held!=NULL;
		mutex_unlock(&fake_lock);
		mutex_lock_uninterruptible(&session->lock);
		ready=ready&&!session->queued&&session->owned==2;
		mutex_unlock(&session->lock);
		!ready;
	}))task_msleep(1);
	mutex_lock_uninterruptible(&session->lock);
	bool ready=!session->queued&&session->owned==2;
	mutex_unlock(&session->lock);
	return ready;
}

static void run_path(media_device*dev,bool device_drains,drain_path path,
	mm_struct*mm,uintn_t count_address){
	const char*mode=device_drains?"device-drain":"core-drain";
	const char*name=path_names[path];
	ipcbus_kconn*conn=NULL;
	media_session*session=NULL;
	file*ring=NULL;
	cqe_count=0;
	fake_drains=0;
	log_info("media-drain: %s/%s",mode,name);
	if(path==PATH_DEATH&&!check(!ipcbus_kconn_create(0,&conn),mode,name,
		"create the owner bus"))return;
	int r=open_session(dev,conn,&session,&ring);
	if(!check(!r,mode,name,"open and configure a session"))goto out;
	r=submit(session,ring,mm,count_address,AUX_MEDIA_OP_DECODE,UD_DECODE);
	if(!r)r=submit(session,ring,mm,count_address,AUX_MEDIA_OP_DRAIN,
		UD_DRAIN);
	if(!check(!r,mode,name,"submit a frame and a DRAIN"))goto out;
	if(!check(drain_pending(session,device_drains),mode,name,
		"the DRAIN is pending behind the frame"))goto out;
	collect(session);
	check(!seen(UD_DRAIN,NULL),mode,name,"no DRAIN completion yet");
	int want_drain=0,want_frame=0;
	uint32_t want_flags=0;
	switch(path){
		case PATH_EOS:
			fake_return(0,true,false);
			if(device_drains)fake_return(0,false,true);
			want_flags=AUX_CQE_EOS;
		break;
		case PATH_FLUSH:
			check(!call_empty(conn,session->path,"Flush"),mode,name,
				"Flush is accepted");
			want_frame=-ECANCELED;
			/* The core's own DRAIN ends once the frame is back. */
			if(device_drains)want_drain=-ECANCELED;
			else want_flags=AUX_CQE_EOS;
		break;
		case PATH_CLOSE:
			media_session_close(session);
			want_frame=want_drain=-ECANCELED;
		break;
		case PATH_DEATH:
			ipcbus_kconn_destroy(conn);
			conn=NULL;
			check(wait_closed(session),mode,name,
				"owner death closes the session");
			want_frame=want_drain=-ECANCELED;
		break;
		case PATH_FAIL:
			if(!device_drains){
				/* A second DRAIN still queued behind the first is cancelled too. */
				check(!submit(session,ring,mm,count_address,AUX_MEDIA_OP_DRAIN,UD_DRAIN2),mode,name,
					"queue a second DRAIN");
				selftest_wait_while(({
					mutex_lock_uninterruptible(&session->lock);
					bool q=session->queued==1;
					mutex_unlock(&session->lock);
					!q;
				}))task_msleep(1);
			}
			media_device_fail(dev,EIO);
			media_session_fail(session,EIO);
			/* A device that drains fails its own work; the core does not. */
			if(device_drains)fake_return(-EIO,true,true);
			/* The core cancels its own DRAIN; a device ends its own as it chooses. */
			want_drain=device_drains?-EIO:-ECANCELED;
			want_frame=device_drains?-EIO:-ECANCELED;
		break;
		default:break;
	}
	aux_media_cqe last={0};
	check(wait_seen(session,UD_DRAIN),mode,name,"the DRAIN completes");
	check(seen(UD_DRAIN,&last)==1&&last.result==want_drain&&
		last.flags==want_flags,mode,name,
		"the DRAIN completes once with the expected result");
	if(path==PATH_FAIL&&!device_drains){
		aux_media_cqe second={0};
		check(wait_seen(session,UD_DRAIN2)&&seen(UD_DRAIN2,&second)==1&&second.result==-ECANCELED,mode,name,
			"a queued DRAIN is cancelled by the failure, once");
	}
	if(path!=PATH_CLOSE&&path!=PATH_DEATH)media_session_close(session);
	if(path==PATH_FAIL)media_device_recover(dev);
	collect(session);
	check(seen(UD_DRAIN,NULL)==1,mode,name,
		"close after the DRAIN does not complete it again");
	check(seen(UD_DECODE,&last)==1&&last.result==want_frame,mode,name,
		"the frame completes once with the expected result");
	check(fake_drains==(device_drains?1u:0u),mode,name,
		"only a device with a drain op receives the DRAIN");
	mutex_lock_uninterruptible(&fake_lock);
	bool empty=!fake_held&&!fake_drain;
	mutex_unlock(&fake_lock);
	check(empty,mode,name,"the device holds nothing after close");
out:
	if(session&&!media_session_closing(session))media_session_close(session);
	fake_return(-ECANCELED,true,true);
	if(conn)ipcbus_kconn_destroy(conn);
	if(ring)file_unref(ring);
	if(dev){
		selftest_wait_while(({
			mutex_lock_uninterruptible(&dev->lock);
			unsigned n=dev->nsessions;
			mutex_unlock(&dev->lock);
			n!=0;
		}))task_msleep(1);
	}
}

static int selftest_run(void){
	media_device*devs[2]={NULL,NULL};
	mm_struct*mm=mm_new();
	uintn_t count_address=0x55000000;
	passed=failed=0;
	if(!check(mm&&!mm_map_area(mm,count_address,PAGE_SIZE,
		VM_READ|VM_WRITE,VM_SHARED,NULL,0),"setup","-",
		"map the doorbell count page"))goto out;
	if(!check(!media_device_register(&desc_drain,&devs[0])&&
		!media_device_register(&desc_plain,&devs[1]),"setup","-",
		"register the drain test devices"))goto out;
	for(unsigned d=0;d<2;d++)for(unsigned p=0;p<PATH_COUNT;p++)
		run_path(devs[d],d==0,(drain_path)p,mm,count_address);
out:
	for(unsigned d=0;d<2;d++)if(devs[d])media_device_unregister(devs[d]);
	if(mm)mm_unref(mm);
	log_info("media-drain self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(media_drain,"media-drain",
	"media core DRAIN completes once on every path",selftest_run,
	SELFTEST_DEFAULT);
