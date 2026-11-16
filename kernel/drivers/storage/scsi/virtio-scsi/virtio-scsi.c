/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * VirtIO SCSI host driver.
 */

#define TAG "virtio-scsi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/storage/scsi.h>
#include<kernel/virtio/virtio.h>
#include<platform.h>
#include"virtio-scsi-protocol.h"
#include"virtio-scsi-internal.h"

#define VIRTIO_SCSI_EVENT_BUFFERS 8U
#define VSCSI_REQUEST_TIMEOUT_MS 5000U
#define VSCSI_REQUEST_MAX_TIMEOUT_MS 30000U

typedef struct virtio_scsi virtio_scsi;

typedef struct virtio_scsi_event_node{
	virtio_scsi*scsi;
	virtio_scsi_event event;
	uint32_t used_length;
}virtio_scsi_event_node;

struct virtio_scsi{
	virtio_device*vdev;
	scsi_host*host;
	virtio_queue*control_queue;
	virtio_queue*event_queue;
	virtio_queue*request_queue;
	completion request_complete;
	completion event_ready;
	task*event_worker;
	virtio_scsi_cmd_request request;
	virtio_scsi_cmd_response response;
	virtio_scsi_event_node event_nodes[VIRTIO_SCSI_EVENT_BUFFERS];
	uint64_t next_tag;
	uint64_t active_tag;
	virtio_scsi_ctrl_tmf_request tmf_request;
	virtio_scsi_ctrl_tmf_response tmf_response;
	uint32_t used_length;
	unsigned event_count;
	int completion_error;
	bool completed;
	bool stopping;
};

static uint16_t vscsi_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static uint32_t vscsi_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static uint64_t vscsi_le64(uint64_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap64(value);
#else
	return value;
#endif
}

static int vscsi_read_config(virtio_device*vdev,virtio_scsi_config*config){
	if(unlikely(!vdev||!config||!vdev->ops||!vdev->ops->read_config))return ENOTSUP;
	return vdev->ops->read_config(vdev,0,config,sizeof(*config));
}

static void vscsi_lun(uint8_t lun[8],unsigned target,unsigned unit){
	memzero(lun,8);
	lun[0]=1;
	lun[1]=(uint8_t)target;
	lun[2]=(uint8_t)(0x40U|(unit>>8));
	lun[3]=(uint8_t)unit;
}

static int vscsi_decode_lun(virtio_scsi*scsi,const uint8_t lun[8],unsigned*target,unsigned*unit){
	if(unlikely(!scsi||!scsi->host||!lun||!target||!unit))return EINVAL;
	if(unlikely(lun[0]!=1U||(lun[2]&0xc0U)!=0x40U))return EPROTO;
	*target=lun[1];
	*unit=((unsigned)(lun[2]&0x3fU)<<8)|lun[3];
	if(unlikely(*target>=scsi->host->max_id||*unit>=scsi->host->max_lun))return ENODEV;
	return 0;
}

static bool vscsi_drain_request_queue(virtio_scsi*scsi){
	void*cookie;
	uint32_t used;
	bool handled=false;
	if(unlikely(!scsi||!scsi->request_queue))return false;
	while((cookie=virtio_queue_get_buf(scsi->request_queue,&used))){
		handled=true;
		if(cookie!=scsi)scsi->completion_error=EPROTO;
		scsi->used_length=used;
		__atomic_store_n(&scsi->completed,true,__ATOMIC_RELEASE);
		complete(&scsi->request_complete);
	}
	if(virtio_queue_is_broken(scsi->request_queue)){
		scsi->completion_error=EIO;
		__atomic_store_n(&scsi->completed,true,__ATOMIC_RELEASE);
		complete_all(&scsi->request_complete);
		handled=true;
	}
	return handled;
}

static bool vscsi_request_irq(virtio_queue*queue){
	virtio_scsi*scsi=queue&&queue->vdev?queue->vdev->driver_data:NULL;
	return vscsi_drain_request_queue(scsi);
}

static int vscsi_wait_request_complete(virtio_scsi*scsi,unsigned timeout_ms){
	uint64_t start=timer_is_initialized()?timer_read_milliseconds():0;
	uint64_t spins;
	bool timed=timer_is_initialized();
	int r;
	if(!timeout_ms)timeout_ms=VSCSI_REQUEST_TIMEOUT_MS;
	else if(timeout_ms>VSCSI_REQUEST_MAX_TIMEOUT_MS)
		timeout_ms=VSCSI_REQUEST_MAX_TIMEOUT_MS;
	spins=(uint64_t)timeout_ms*200000U;
	while(!__atomic_load_n(&scsi->completed,__ATOMIC_ACQUIRE)){
		(void)vscsi_drain_request_queue(scsi);
		if(__atomic_load_n(&scsi->completed,__ATOMIC_ACQUIRE))break;
		if(timed){
			if(vscsi_request_expired(start,timer_read_milliseconds(),timeout_ms))
				return ETIMEDOUT;
		}else if(!spins--)return ETIMEDOUT;
		if(!sched_is_enabled()){
			cpu_relax();
			continue;
		}
		r=wait_for_completion_timeout(&scsi->request_complete,1);
		if(r&&r!=ETIMEDOUT&&r!=EINTR&&r!=ENOTSUP)return r;
		if(r==ENOTSUP)task_yield();
	}
	return scsi->completion_error;
}

static int vscsi_send_tmf(virtio_scsi*scsi,scsi_device*device,
	uint32_t subtype,uint64_t tag){
	virtio_sg sg[2];
	uint64_t start=timer_is_initialized()?timer_read_milliseconds():0;
	uint64_t spins=(uint64_t)VSCSI_REQUEST_TIMEOUT_MS*200000U;
	uint32_t used=0;
	bool timed=timer_is_initialized();
	int r;
	if(!scsi||!device||!scsi->control_queue)return EINVAL;
	memzero(&scsi->tmf_request,sizeof(scsi->tmf_request));
	memzero(&scsi->tmf_response,sizeof(scsi->tmf_response));
	scsi->tmf_request.type=vscsi_le32(VIRTIO_SCSI_T_TMF);
	scsi->tmf_request.subtype=vscsi_le32(subtype);
	vscsi_lun(scsi->tmf_request.lun,device->target,device->lun);
	scsi->tmf_request.tag=vscsi_le64(tag);
	sg[0]=(virtio_sg){.addr=&scsi->tmf_request,.length=sizeof(scsi->tmf_request)};
	sg[1]=(virtio_sg){.addr=&scsi->tmf_response,
		.length=sizeof(scsi->tmf_response),.device_writes=true};
	if((r=virtio_queue_add(scsi->control_queue,sg,ARRAY_SIZE(sg),scsi))!=0)return r;
	if((r=virtio_queue_kick(scsi->control_queue))!=0)return r;
	for(;;){
		void*cookie=virtio_queue_get_buf(scsi->control_queue,&used);
		if(cookie){
			if(cookie!=scsi||used<sizeof(scsi->tmf_response))return EPROTO;
			return scsi->tmf_response.response==VIRTIO_SCSI_S_OK||
				scsi->tmf_response.response==VIRTIO_SCSI_S_FUNCTION_SUCCEEDED?0:EIO;
		}
		if(timed){
			if(vscsi_request_expired(start,timer_read_milliseconds(),
				VSCSI_REQUEST_TIMEOUT_MS))return ETIMEDOUT;
		}else if(!spins--)return ETIMEDOUT;
		if(sched_is_enabled())task_yield();
		else cpu_relax();
	}
}

typedef struct vscsi_timeout_context{
	virtio_scsi*scsi;
	scsi_device*device;
	uint64_t tag;
}vscsi_timeout_context;

static int vscsi_abort_timed_out(void*argument){
	vscsi_timeout_context*context=argument;
	return vscsi_send_tmf(context->scsi,context->device,
		VIRTIO_SCSI_T_TMF_ABORT_TASK,context->tag);
}

static bool vscsi_drain_timed_out(void*argument){
	vscsi_timeout_context*context=argument;
	return vscsi_drain_request_queue(context->scsi)&&
		!context->scsi->completion_error&&
	__atomic_load_n(&context->scsi->completed,__ATOMIC_ACQUIRE);
}

static int vscsi_reset_timed_out_lun(void*argument){
	vscsi_timeout_context*context=argument;
	return vscsi_send_tmf(context->scsi,context->device,
		VIRTIO_SCSI_T_TMF_LOGICAL_UNIT_RESET,0);
}

static int vscsi_wait_request(virtio_scsi*scsi,scsi_command*command,unsigned timeout_ms){
	int r=vscsi_wait_request_complete(scsi,timeout_ms);
	if(r!=ETIMEDOUT)return r;
	vscsi_timeout_context context={
		.scsi=scsi,.device=command->device,.tag=scsi->active_tag,
	};
	if(!vscsi_timeout_recover(&context,vscsi_abort_timed_out,
		vscsi_drain_timed_out,vscsi_reset_timed_out_lun))return ETIMEDOUT;
	__atomic_store_n(&scsi->stopping,true,__ATOMIC_RELEASE);
	virtio_reset_device(scsi->vdev);
	virtio_synchronize_interrupts(scsi->vdev);
	return EIO;
}

static int vscsi_response_error(uint8_t response){
	switch(response){
		case VIRTIO_SCSI_S_OK:return 0;
		case VIRTIO_SCSI_S_BAD_TARGET:
		case VIRTIO_SCSI_S_INCORRECT_LUN:return ENODEV;
		case VIRTIO_SCSI_S_BUSY:return EBUSY;
		case VIRTIO_SCSI_S_ABORTED:return ECANCELED;
		case VIRTIO_SCSI_S_RESET:return ECONNRESET;
		case VIRTIO_SCSI_S_OVERRUN:return EOVERFLOW;
		case VIRTIO_SCSI_S_TRANSPORT_FAILURE:
		case VIRTIO_SCSI_S_TARGET_FAILURE:
		case VIRTIO_SCSI_S_NEXUS_FAILURE:
		case VIRTIO_SCSI_S_FAILURE:
		default:return EIO;
	}
}

static int vscsi_status_error(uint8_t status){
	switch(status){
		case SCSI_STATUS_GOOD:return 0;
		case SCSI_STATUS_BUSY:
		case SCSI_STATUS_RESERVATION_CONFLICT:return EBUSY;
		case SCSI_STATUS_CHECK_CONDITION:
		default:return EIO;
	}
}

static int vscsi_complete_command(virtio_scsi*scsi,scsi_command*command){
	uint32_t residual=vscsi_le32(scsi->response.residual);
	uint32_t sense_length=vscsi_le32(scsi->response.sense_length);
	int r;
	if(unlikely(sense_length>VIRTIO_SCSI_SENSE_SIZE||scsi->used_length<12U+sense_length||residual>command->data_len))return EPROTO;
	command->resid=residual;
	command->sense_len=MIN((size_t)sense_length,sizeof(command->sense));
	if(command->sense_len)memcpy(command->sense,scsi->response.sense,command->sense_len);
	command->status=scsi->response.status;
	if((r=vscsi_response_error(scsi->response.response))!=0)return r;
	return vscsi_status_error(scsi->response.status);
}

static int vscsi_queuecommand(scsi_command*command){
	virtio_scsi*scsi;
	virtio_sg sg[4];
	size_t count=0;
	int r;
	if(unlikely(!command||!command->device||!command->device->host))return EINVAL;
	scsi=command->device->host->hostdata;
	if(unlikely(!scsi||scsi->host!=command->device->host||scsi->stopping||!scsi->request_queue))return ENODEV;
	if(unlikely(command->crypt_key||command->crypt_keyslot))return ENOTSUP;
	if(unlikely(command->cdb_len>VIRTIO_SCSI_CDB_SIZE||command->device->target>UINT8_MAX||command->device->lun>0x3fffU))return EINVAL;
	memzero(&scsi->request,sizeof(scsi->request));
	memzero(&scsi->response,sizeof(scsi->response));
	vscsi_lun(scsi->request.lun,command->device->target,command->device->lun);
	scsi->next_tag++;
	if(!scsi->next_tag)scsi->next_tag++;
	scsi->active_tag=scsi->next_tag;
	scsi->request.tag=vscsi_le64(scsi->active_tag);
	scsi->request.task_attr=VIRTIO_SCSI_S_SIMPLE;
	memcpy(scsi->request.cdb,command->cdb,command->cdb_len);
	sg[count++]=(virtio_sg){.addr=&scsi->request,.length=sizeof(scsi->request)};
	if(command->direction==SCSI_DATA_TO_DEVICE&&command->data_len)
		sg[count++]=(virtio_sg){.addr=command->data,.length=command->data_len};
	sg[count++]=(virtio_sg){.addr=&scsi->response,.length=sizeof(scsi->response),.device_writes=true};
	if(command->direction==SCSI_DATA_FROM_DEVICE&&command->data_len)
		sg[count++]=(virtio_sg){.addr=command->data,.length=command->data_len,.device_writes=true};
	completion_reinit(&scsi->request_complete);
	scsi->used_length=0;
	scsi->completion_error=0;
	__atomic_store_n(&scsi->completed,false,__ATOMIC_RELEASE);
	if((r=virtio_queue_add(scsi->request_queue,sg,count,scsi))!=0)return r;
	(void)virtio_queue_kick(scsi->request_queue);
	r=vscsi_wait_request(
		scsi,command,command->timeout_ms?:command->device->host->template->timeout_ms
	);
	if(!r)r=vscsi_complete_command(scsi,command);
	command->result=r;
	return 0;
}

static const scsi_host_template vscsi_host_template={
	.name="virtio-scsi",
	.supports_readonly_passthru=true,
	.timeout_ms=VSCSI_REQUEST_TIMEOUT_MS,
	.timeout_max_ms=VSCSI_REQUEST_MAX_TIMEOUT_MS,
	.queuecommand=vscsi_queuecommand,
};

static int vscsi_handle_event(virtio_scsi_event_node*node){
	virtio_scsi*scsi=node->scsi;
	uint32_t event=vscsi_le32(node->event.event);
	uint32_t reason=vscsi_le32(node->event.reason);
	unsigned target,unit;
	int r=0;
	if(unlikely(node->used_length<sizeof(node->event)))return EPROTO;
	if(event&VIRTIO_SCSI_T_EVENTS_MISSED){
		event&=~VIRTIO_SCSI_T_EVENTS_MISSED;
		if((r=scsi_rescan_host(scsi->host))!=0)
			log_warn("virtio-scsi: rescan after missed events failed: %s",strerror(r));
	}
	if(event==VIRTIO_SCSI_T_NO_EVENT)return r;
	if(event!=VIRTIO_SCSI_T_TRANSPORT_RESET&&event!=VIRTIO_SCSI_T_PARAM_CHANGE)return ENOTSUP;
	if((r=vscsi_decode_lun(scsi,node->event.lun,&target,&unit))!=0)return r;
	if(event==VIRTIO_SCSI_T_PARAM_CHANGE)return scsi_rescan_target(scsi->host,target,unit);
	switch(reason){
		case VIRTIO_SCSI_EVT_RESET_HARD:
			return scsi_rescan_target(scsi->host,target,unit);
		case VIRTIO_SCSI_EVT_RESET_RESCAN:
			r=scsi_rescan_target(scsi->host,target,unit);
			if(r==ENODEV)r=scsi_scan_target(scsi->host,target,unit,NULL);
			return r;
		case VIRTIO_SCSI_EVT_RESET_REMOVED:
			return scsi_remove_target(scsi->host,target,unit);
		default:return EPROTO;
	}
}

static int vscsi_post_event(virtio_scsi_event_node*node){
	virtio_scsi*scsi=node?node->scsi:NULL;
	virtio_sg sg;
	int r;
	if(unlikely(!scsi||!scsi->event_queue||scsi->stopping))return ENODEV;
	memzero(&node->event,sizeof(node->event));
	node->used_length=0;
	sg=(virtio_sg){.addr=&node->event,.length=sizeof(node->event),.device_writes=true};
	if((r=virtio_queue_add(scsi->event_queue,&sg,1,node))!=0)return r;
	(void)virtio_queue_kick(scsi->event_queue);
	return 0;
}

static bool vscsi_event_irq(virtio_queue*queue){
	virtio_scsi*scsi=queue&&queue->vdev?queue->vdev->driver_data:NULL;
	if(unlikely(!scsi||!scsi->event_queue))return false;
	if(virtio_queue_is_broken(queue)){
		__atomic_store_n(&scsi->stopping,true,__ATOMIC_RELEASE);
		complete_all(&scsi->event_ready);
	}else complete(&scsi->event_ready);
	return true;
}

static int vscsi_event_worker(void*argument){
	virtio_scsi*scsi=argument;
	for(;;){
		virtio_scsi_event_node*node;
		uint32_t used;
		int r;
		do{
			r=wait_for_completion_handoff(&scsi->event_ready);
		}while(r==EINTR);
		if(r)return r;
		if(__atomic_load_n(&scsi->stopping,__ATOMIC_ACQUIRE))break;
		while((node=virtio_queue_get_buf(scsi->event_queue,&used))){
			if(unlikely(node->scsi!=scsi))continue;
			node->used_length=used;
			r=vscsi_handle_event(node);
			if(r&&r!=ENODEV&&r!=ENOMEDIUM)
				log_warn("virtio-scsi: event handling failed: %s",strerror(r));
			if(!__atomic_load_n(&scsi->stopping,__ATOMIC_ACQUIRE)&&(r=vscsi_post_event(node))!=0)
				log_warn("virtio-scsi: failed to replenish event queue: %s",strerror(r));
		}
	}
	return 0;
}

static int vscsi_start_event_worker(virtio_scsi*scsi){
	task*worker;
	int r;
	worker=task_create_kernel_ex("virtio-scsi-events",vscsi_event_worker,scsi,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!worker))return errno?:ENOMEM;
	scsi->event_worker=worker;
	if((r=task_start(worker))!=0){
		scsi->event_worker=NULL;
		task_free(worker);
		return r;
	}
	return 0;
}

static void vscsi_stop_event_worker(virtio_scsi*scsi){
	int r;
	if(!scsi||!scsi->event_worker)return;
	__atomic_store_n(&scsi->stopping,true,__ATOMIC_RELEASE);
	complete_all(&scsi->event_ready);
	do{
		r=task_join(scsi->event_worker,NULL);
	}while(r==EINTR);
	if(r)log_warn("virtio-scsi: event worker stopped with error: %s",strerror(r));
	scsi->event_worker=NULL;
}

static uint16_t vscsi_queue_size(virtio_device*vdev,uint16_t index){
	uint16_t size=vdev->ops->get_queue_size(vdev,index);
	uint16_t selected=1;
	if(!size)return 0;
	while(selected<=UINT16_MAX/2U&&selected<=size/2U)selected=(uint16_t)(selected*2U);
	return selected;
}

static void vscsi_delete_queues(virtio_scsi*scsi){
	if(!scsi)return;
	if(scsi->request_queue)virtio_queue_delete(scsi->request_queue);
	if(scsi->event_queue)virtio_queue_delete(scsi->event_queue);
	if(scsi->control_queue)virtio_queue_delete(scsi->control_queue);
	scsi->request_queue=NULL;
	scsi->event_queue=NULL;
	scsi->control_queue=NULL;
}

static int vscsi_queue_events(virtio_scsi*scsi){
	int r;
	for(unsigned index=0;index<scsi->event_count;index++){
		scsi->event_nodes[index].scsi=scsi;
		if((r=vscsi_post_event(&scsi->event_nodes[index]))!=0)return r;
	}
	return 0;
}

static void vscsi_release_host(scsi_host*host,int remove_result){
	if(!remove_result){
		scsi_host_free(host);
		return;
	}
	if(!scsi_remove_host_later(host,NULL,NULL))return;
	log_warn("virtio-scsi: host retained after removal: %s",strerror(remove_result));
}

static int vscsi_probe(virtio_device*vdev){
	virtio_scsi_config config;
	virtio_scsi*scsi;
	scsi_host*host;
	uint32_t max_lun,max_sectors;
	uint16_t max_channel,max_target,control_size,event_size,request_size;
	int scan_result,r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_SCSI))return EINVAL;
	if(unlikely(!(host=scsi_host_alloc(&vscsi_host_template,sizeof(*scsi)))))return errno?:ENOMEM;
	scsi=host->hostdata;
	scsi->vdev=vdev;
	scsi->host=host;
	vdev->driver_data=scsi;
	if((r=virtio_negotiate_features(vdev,BIT(VIRTIO_SCSI_F_HOTPLUG)|BIT(VIRTIO_SCSI_F_CHANGE)))!=0)goto fail;
	if((r=vscsi_read_config(vdev,&config))!=0)goto fail;
	max_channel=vscsi_le16(config.max_channel);
	max_target=vscsi_le16(config.max_target);
	max_lun=vscsi_le32(config.max_lun);
	max_sectors=vscsi_le32(config.max_sectors);
	if(
		max_channel||vscsi_le32(config.num_queues)<1U||
		vscsi_le32(config.cdb_size)<SCSI_MAX_CDB_SIZE||vscsi_le32(config.sense_size)<SCSI_SENSE_SIZE
	){
		r=ENOTSUP;
		goto fail;
	}
	control_size=vscsi_queue_size(vdev,VIRTIO_SCSI_CONTROL_QUEUE);
	event_size=vscsi_queue_size(vdev,VIRTIO_SCSI_EVENT_QUEUE);
	request_size=vscsi_queue_size(vdev,VIRTIO_SCSI_REQUEST_QUEUE);
	if(control_size<2U||!event_size||request_size<3U){
		r=ENOSPC;
		goto fail;
	}
	if(unlikely(!(scsi->control_queue=virtio_queue_create(vdev,VIRTIO_SCSI_CONTROL_QUEUE,control_size)))){
		r=errno?:ENOMEM;
		goto fail;
	}
	if(unlikely(!(scsi->event_queue=virtio_queue_create(vdev,VIRTIO_SCSI_EVENT_QUEUE,event_size)))){
		r=errno?:ENOMEM;
		goto fail_queue;
	}
	if(unlikely(!(scsi->request_queue=virtio_queue_create(vdev,VIRTIO_SCSI_REQUEST_QUEUE,request_size)))){
		r=errno?:ENOMEM;
		goto fail_queue;
	}
	completion_init(&scsi->request_complete,"virtio-scsi-request");
	completion_init(&scsi->event_ready,"virtio-scsi-event");
	virtio_queue_set_callback(scsi->event_queue,vscsi_event_irq);
	virtio_queue_set_callback(scsi->request_queue,vscsi_request_irq);
	scsi->event_count=MIN((unsigned)event_size,(unsigned)ARRAY_SIZE(scsi->event_nodes));
	host->max_id=MIN((unsigned)max_target,SCSI_MAX_TARGETS-1U)+1U;
	host->max_lun=MIN((unsigned)max_lun,SCSI_MAX_LUNS-1U)+1U;
	host->max_sectors=max_sectors?:256U;
	if((r=vscsi_start_event_worker(scsi))!=0)goto fail_queue;
	if((r=scsi_add_host(host,vdev->dev))!=0)goto fail_worker;
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)goto fail_host;
	if((r=vscsi_queue_events(scsi))!=0)goto fail_ready;
	scan_result=scsi_scan_host(host);
	if(scan_result)log_warn("virtio-scsi: initial scan completed with error: %s",strerror(scan_result));
	log_info(
		"virtio-scsi: host %u with %u target(s), %u LUN(s), %u sector request limit",
		host->host_no,host->max_id,host->max_lun,host->max_sectors
	);
	return 0;
fail_ready:
	virtio_reset_device(vdev);
fail_host:
	vscsi_stop_event_worker(scsi);
	(void)scsi_remove_host(host);
	goto fail_queue;
fail_worker:
	vscsi_stop_event_worker(scsi);
fail_queue:
	virtio_reset_device(vdev);
	vscsi_delete_queues(scsi);
fail:
	vdev->driver_data=NULL;
	scsi_host_free(host);
	return r;
}

static void vscsi_remove(virtio_device*vdev){
	virtio_scsi*scsi=vdev?vdev->driver_data:NULL;
	scsi_host*host;
	int r;
	if(!scsi)return;
	host=scsi->host;
	__atomic_store_n(&scsi->stopping,true,__ATOMIC_RELEASE);
	vscsi_stop_event_worker(scsi);
	r=scsi_remove_host(host);
	virtio_reset_device(vdev);
	vscsi_delete_queues(scsi);
	scsi->vdev=NULL;
	scsi->host=NULL;
	vdev->driver_data=NULL;
	vscsi_release_host(host,r);
}

static const virtio_device_id vscsi_ids[]={
	{VIRTIO_ID_SCSI,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver vscsi_driver={
	.name="virtio-scsi",
	.ids=vscsi_ids,
	.features=BIT(VIRTIO_SCSI_F_HOTPLUG)|BIT(VIRTIO_SCSI_F_CHANGE),
	.probe=vscsi_probe,
	.remove=vscsi_remove,
};

static void vscsi_register(void){
	int r=virtio_register_driver(&vscsi_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-scsi: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vscsi_register);
