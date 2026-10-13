/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "virtio-gpu"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>
#include"virtio-gpu-private.h"

static int vgpu_read_num_scanouts(virtio_device*vdev,uint32_t*scanouts){
	uint32_t value;
	int r;
	if(scanouts)*scanouts=0;
	if(unlikely(!vdev||!scanouts||!vdev->ops||!vdev->ops->read_config))RET(EINVAL);
	if((r=vdev->ops->read_config(
		vdev,offsetof(virtio_gpu_config,num_scanouts),&value,sizeof(value)
	))!=0)return r;
	value=virtio_le32_to_cpu(value);
	if(unlikely(!value))RET(ENODEV);
	*scanouts=MIN(value,VIRTIO_GPU_MAX_SCANOUTS);
	return 0;
}

static int vgpu_probe(virtio_device*vdev){
	virtio_gpu_resp_display_info info;
	virtio_gpu_device*gpu;
	uint16_t control_size,cursor_size;
	uint32_t width,height,enabled;
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_GPU))RET(EINVAL);
	if(unlikely(!(gpu=zalloc(sizeof(*gpu)))))RET(ENOMEM);
	gpu->vdev=vdev,vdev->driver_data=gpu;
	mutex_init(&gpu->command_lock,"virtio-gpu-command");
	completion_init(&gpu->command_done,"virtio-gpu-command");
	if((r=virtio_negotiate_features(vdev,BIT(VIRTIO_GPU_F_EDID)))!=0)goto fail;
	if((r=vgpu_read_num_scanouts(vdev,&gpu->num_scanouts))!=0)goto fail;
	control_size=vdev->ops->get_queue_size(vdev,VGPU_CONTROL_QUEUE);
	cursor_size=vdev->ops->get_queue_size(vdev,VGPU_CURSOR_QUEUE);
	if(unlikely(control_size<3||!cursor_size)){
		r=ENOSPC;
		goto fail;
	}
	if(unlikely(!(gpu->controlq=virtio_queue_create(
		vdev,VGPU_CONTROL_QUEUE,control_size
	)))){
		r=errno?:ENOMEM;
		goto fail;
	}
	if(unlikely(!(gpu->cursorq=virtio_queue_create(
		vdev,VGPU_CURSOR_QUEUE,cursor_size
	)))){
		r=errno?:ENOMEM;
		goto fail_queue;
	}
	virtio_queue_set_callback(gpu->controlq,vgpu_control_irq);
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)
		goto fail_queues;
	if((r=vgpu_get_display_info(gpu,&info))!=0)goto fail_queues;
	for(unsigned i=0;i<gpu->num_scanouts;i++){
		enabled=virtio_le32_to_cpu(info.pmodes[i].enabled);
		width=virtio_le32_to_cpu(info.pmodes[i].r.width);
		height=virtio_le32_to_cpu(info.pmodes[i].r.height);
		if(!enabled||!width||!height)continue;
		if((r=vgpu_register_output(gpu,i,width,height))!=0){
			log_warn("virtio-gpu: register scanout %u failed: %s",i,strerror(r));
			continue;
		}
	}
	if(unlikely(!gpu->output_count)){
		r=ENODEV;
		goto fail_queues;
	}
	log_info(
		"virtio-gpu: registered %zu/%u active scanouts",
		gpu->output_count,gpu->num_scanouts
	);
	return 0;
fail_queues:
	virtio_reset_device(vdev);
	if(gpu->cursorq)virtio_queue_delete(gpu->cursorq),gpu->cursorq=NULL;
fail_queue:
	if(gpu->controlq)virtio_queue_delete(gpu->controlq),gpu->controlq=NULL;
fail:
	vdev->driver_data=NULL;
	free(gpu);
	return r;
}

static void vgpu_remove(virtio_device*vdev){
	virtio_gpu_device*gpu=vdev?vdev->driver_data:NULL;
	if(!gpu)return;
	for(size_t i=0;i<gpu->output_count;i++){
		device*dev=gpu->outputs[i];
		virtio_gpu_output*output=dev?dev->data:NULL;
		if(!output)continue;
		if(output->present_worker){
			int r;
			__atomic_store_n(&output->present_stop,true,__ATOMIC_RELEASE);
			(void)wait_queue_wake_all(&output->present_wait);
			do{
				r=task_join(output->present_worker,NULL);
			}while(r==EINTR);
			output->present_worker=NULL;
		}
		if(output->resource_ready){
			(void)vgpu_set_scanout(output,false);
			(void)vgpu_unref_resource(output);
			output->resource_ready=false;
		}
		/* The base device model retains registered devices. Keep the backing
		 * allocation valid for existing screen users, but make future flushes
		 * fail cleanly after transport removal. */
		output->gpu=NULL;
	}
	vdev->driver_data=NULL;
	free(gpu);
}

static const virtio_device_id vgpu_ids[]={
	{VIRTIO_ID_GPU,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver vgpu_driver={
	.name="virtio-gpu",
	.ids=vgpu_ids,
	.probe=vgpu_probe,
	.remove=vgpu_remove,
};

static void vgpu_register(void){
	int r=virtio_register_driver(&vgpu_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-gpu: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vgpu_register);
