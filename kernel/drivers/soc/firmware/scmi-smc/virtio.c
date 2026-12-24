/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * VirtIO SCMI transport, based on Linux drivers/firmware/arm_scmi/transports/virtio.c.
 */

#define TAG "scmi-virtio"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/virtio/virtio.h>
#include<platform.h>
#include"scmi-smc.h"

#define SCMI_VIRTIO_ID 32U
#define SCMI_VIRTIO_MAX_PDU_SIZE (SCMI_MAX_PAYLOAD+8U)
#define SCMI_VIRTIO_QUEUE 0U
#define SCMI_VIRTIO_TIMEOUT_MS 60000U
#define SCMI_VIRTIO_TIMEOUT_SPINS 10000000U

static int scmi_virtio_status_to_errno(int32_t status){
	static const int errors[]={0,ENOTSUP,EINVAL,EACCES,ENOENT,ERANGE,EBUSY,ECOMM,EIO,EREMOTEIO,EPROTO};
	if(status==0)return 0;
	if(status<0&&(uint32_t)-status<ARRAY_SIZE(errors))return errors[-status];
	return EIO;
}

static bool scmi_virtio_queue_irq(virtio_queue*queue){
	scmi_smc_data*data=queue&&queue->vdev?queue->vdev->driver_data:NULL;
	if(unlikely(!data||queue!=data->virtio_tx))return false;
	if(virtio_queue_is_broken(queue))complete_all(&data->virtio_complete);
	else complete(&data->virtio_complete);
	return true;
}

static int scmi_virtio_wait(scmi_smc_data*data,uint32_t*used){
	uint64_t deadline=0;
	bool timed=timer_is_initialized();
	unsigned spins=0;
	if(timed)deadline=timer_read_milliseconds()+SCMI_VIRTIO_TIMEOUT_MS;
	for(;;){
		void*cookie=virtio_queue_get_buf(data->virtio_tx,used);
		if(cookie)return cookie==data?0:EPROTO;
		if(virtio_queue_is_broken(data->virtio_tx))return EIO;
		if(__atomic_load_n(&data->virtio_removed,__ATOMIC_ACQUIRE))return ENODEV;
		if((timed&&timer_read_milliseconds()>=deadline)||(!timed&&++spins>=SCMI_VIRTIO_TIMEOUT_SPINS))return ETIMEDOUT;
		if(!sched_is_enabled()){
			cpu_relax();
			continue;
		}
		int r=wait_for_completion_timeout(&data->virtio_complete,1U);
		if(r!=0&&r!=ETIMEDOUT&&r!=EINTR)return r;
	}
}

int scmi_virtio_xfer(
	scmi_smc_data*data,uint8_t protocol,uint8_t command,const void*tx,size_t tx_length,
	void*rx,size_t rx_capacity,size_t*rx_length
){
	virtio_sg sg[2];
	uint32_t header;
	uint32_t response_header;
	uint32_t used=0;
	uint32_t status;
	size_t available;
	size_t copy;
	int r;
	if(rx_length)*rx_length=0;
	if(unlikely(!data||!data->virtio_tx||!data->virtio_request||!data->virtio_response))return ENODEV;
	if(unlikely(tx_length>SCMI_MAX_PAYLOAD||(tx_length&&!tx)||(rx_capacity&&!rx)))return EINVAL;
	mutex_lock_uninterruptible(&data->lock);
	if(__atomic_load_n(&data->virtio_removed,__ATOMIC_ACQUIRE)){
		r=ENODEV;
		goto out;
	}
	data->token=(uint16_t)((data->token+1U)&0x3ffU);
	header=(uint32_t)command|((uint32_t)protocol<<10)|((uint32_t)data->token<<18);
	memzero(data->virtio_request,data->virtio_buffer_size);
	memzero(data->virtio_response,data->virtio_buffer_size);
	scmi_put_le32(data->virtio_request,header);
	if(tx_length)memcpy(data->virtio_request+4U,tx,tx_length);
	completion_reinit(&data->virtio_complete);
	sg[0]=(virtio_sg){
		.addr=data->virtio_request,
		.length=4U+tx_length,
	};
	sg[1]=(virtio_sg){
		.addr=data->virtio_response,
		.length=data->virtio_buffer_size,
		.device_writes=true,
	};
	if((r=virtio_queue_add(data->virtio_tx,sg,ARRAY_SIZE(sg),data))!=0)goto out;
	(void)virtio_queue_kick(data->virtio_tx);
	if((r=scmi_virtio_wait(data,&used))!=0)goto out;
	if(used<8U||used>data->virtio_buffer_size){
		r=EPROTO;
		goto out;
	}
	response_header=scmi_get_le32(data->virtio_response);
	if((response_header&0x0fffffffU)!=(header&0x0fffffffU)){
		r=EPROTO;
		goto out;
	}
	status=scmi_get_le32(data->virtio_response+4U);
	if((r=scmi_virtio_status_to_errno((int32_t)status))!=0)goto out;
	available=(size_t)used-8U;
	if(rx_length)*rx_length=available;
	copy=MIN(available,rx_capacity);
	if(copy)memcpy(rx,data->virtio_response+8U,copy);
	r=available>rx_capacity?EMSGSIZE:0;
out:
	mutex_unlock(&data->lock);
	return r;
}

static uint16_t scmi_virtio_queue_size(virtio_device*vdev){
	uint16_t size=vdev->ops->get_queue_size(vdev,SCMI_VIRTIO_QUEUE);
	uint16_t selected=1U;
	if(!size)return 0;
	while(selected<=UINT16_MAX/2U&&selected<=size/2U)selected=(uint16_t)(selected*2U);
	return selected;
}

static int scmi_virtio_discover(scmi_smc_data *data, uint8_t protocol,
				 bool *present)
{
	uint32_t version;
	int r = scmi_protocol_version(data, protocol, &version);

	*present = false;
	if (r == ENOTSUP || r == ENOENT)
		return 0;
	if (r)
		return r;
	*present = true;
	return 0;
}

static int scmi_virtio_prepare_remove(virtio_device *vdev)
{
	scmi_smc_data *data = vdev ? vdev->driver_data : NULL;

	return data ? scmi_suspend_protocols(data) : 0;
}

static void scmi_virtio_cancel_remove(virtio_device *vdev)
{
	scmi_smc_data *data = vdev ? vdev->driver_data : NULL;
	int r;

	if (!data)
		return;
	r = scmi_resume_protocols(data);
	if (r)
		dev_err(data->dev, "failed to restore SCMI providers: %s", strerror(r));
}

static int scmi_virtio_probe(virtio_device*vdev){
	scmi_smc_data*data;
	uint16_t qsize;
	int r;
	if(unlikely(!vdev||!vdev->dev||vdev->device_id!=SCMI_VIRTIO_ID||!vdev->ops||!vdev->ops->get_queue_size))return EINVAL;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->dev=vdev->dev;
	data->transport_type=SCMI_TRANSPORT_VIRTIO;
	scmi_init_protocol_owners(data);
	data->virtio_vdev=vdev;
	data->virtio_buffer_size=SCMI_VIRTIO_MAX_PDU_SIZE;
	vdev->driver_data=data;
	mutex_init(&data->lock,"scmi-virtio");
	if((r=virtio_negotiate_features(vdev,0))!=0)goto fail;
	qsize=scmi_virtio_queue_size(vdev);
	if(!qsize){
		r=ENOSPC;
		goto fail;
	}
	data->virtio_request=zalloc(data->virtio_buffer_size);
	data->virtio_response=zalloc(data->virtio_buffer_size);
	if(!data->virtio_request||!data->virtio_response){
		r=ENOMEM;
		goto fail;
	}
	completion_init(&data->virtio_complete,"scmi-virtio");
	if(unlikely(!(data->virtio_tx=virtio_queue_create(vdev,SCMI_VIRTIO_QUEUE,qsize)))){
		r=errno?:ENOMEM;
		goto fail;
	}
	virtio_queue_set_callback(data->virtio_tx,scmi_virtio_queue_irq);
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)goto fail_queue;
	r = scmi_virtio_discover(data, SCMI_PROTOCOL_CLOCK, &data->clock_node_valid);
	if (r)
		goto fail_queue;
	r = scmi_virtio_discover(data, SCMI_PROTOCOL_RESET, &data->reset_node_valid);
	if (r)
		goto fail_queue;
	r = scmi_virtio_discover(data, SCMI_PROTOCOL_POWER, &data->power_node_valid);
	if (r)
		goto fail_queue;
	r = scmi_virtio_discover(data, SCMI_PROTOCOL_PERF, &data->perf_node_valid);
	if (r)
		goto fail_queue;
	if (!data->clock_node_valid && !data->reset_node_valid &&
	    !data->power_node_valid && !data->perf_node_valid) {
		r = ENODEV;
		goto fail_queue;
	}
	r = scmi_register_clocks(data);
	if (r)
		goto fail_protocols;
	r = scmi_register_resets(data);
	if (r)
		goto fail_protocols;
	r = scmi_register_power_domains(data);
	if (r)
		goto fail_protocols;
	r = scmi_register_performance_domains(data);
	if (r)
		goto fail_protocols;
	data->power_owner.status = DEVICE_STARTED;
	data->perf_owner.status = DEVICE_STARTED;
	dev_info(vdev->dev,"SCMI VirtIO transport ready");
	return 0;
fail_protocols:
	{
		int cleanup = scmi_cleanup_protocols(data);

		if (cleanup)
			return cleanup;
	}
fail_queue:
	virtio_reset_device(vdev);
	virtio_synchronize_interrupts(vdev);
	if(data->virtio_tx)virtio_queue_delete(data->virtio_tx);
fail:
	free(data->virtio_request);
	free(data->virtio_response);
	vdev->driver_data=NULL;
	free(data);
	return r;
}

static void scmi_virtio_remove(virtio_device*vdev){
	scmi_smc_data*data=vdev?vdev->driver_data:NULL;
	if(!data)return;
	__atomic_store_n(&data->virtio_removed,true,__ATOMIC_RELEASE);
	complete(&data->virtio_complete);
	if (scmi_cleanup_protocols(data)) {
		dev_err(data->dev, "SCMI cleanup retained live resources");
		return;
	}
	virtio_reset_device(vdev);
	virtio_synchronize_interrupts(vdev);
	if(data->virtio_tx)virtio_queue_delete(data->virtio_tx);
	free(data->virtio_request);
	free(data->virtio_response);
	vdev->driver_data=NULL;
	free(data);
}

static const virtio_device_id scmi_virtio_ids[]={
	{SCMI_VIRTIO_ID,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver scmi_virtio_driver={
	.name="scmi-virtio",
	.ids=scmi_virtio_ids,
	.features=0,
	.probe=scmi_virtio_probe,
	.prepare_remove = scmi_virtio_prepare_remove,
	.cancel_remove = scmi_virtio_cancel_remove,
	.remove=scmi_virtio_remove,
};

static void scmi_virtio_register(void){
	int r=virtio_register_driver(&scmi_virtio_driver);
	if(r&&r!=EEXIST)log_warn("failed to register scmi-virtio: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(scmi_virtio_register);
