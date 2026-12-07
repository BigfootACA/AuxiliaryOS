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
#include<stdio.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>
#include"virtio-gpu-private.h"

static size_t live_command_responses;

size_t vgpu_live_command_responses(void){
	return __atomic_load_n(&live_command_responses,__ATOMIC_ACQUIRE);
}

static void vgpu_free(virtio_gpu_device*gpu){
	if(gpu->command_response){
		free(gpu->command_response);
		__atomic_sub_fetch(&live_command_responses,1,__ATOMIC_RELEASE);
	}
	free(gpu);
}

void vgpu_device_get(virtio_gpu_device*gpu){
	if(gpu)__atomic_add_fetch(&gpu->refs,1,__ATOMIC_RELAXED);
}

void vgpu_device_put(virtio_gpu_device*gpu){
	if(gpu&&__atomic_sub_fetch(&gpu->refs,1,__ATOMIC_ACQ_REL)==0)vgpu_free(gpu);
}

static void vgpu_remove_work(work_struct*work){
	virtio_gpu_device*gpu=container_of(work,virtio_gpu_device,remove_work);
	if(device_handoff_unregister(&gpu->handoff)){
		usleep(10000);
		(void)queue_work(system_wq,&gpu->remove_work);
		return;
	}
	vgpu_device_put(gpu);
}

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

typedef struct vgpu_handoff_snapshot{
	bool active[VIRTIO_GPU_MAX_SCANOUTS];
}vgpu_handoff_snapshot;

static int vgpu_handoff_prepare(device_handoff_participant*participant,void**prepared){
	virtio_gpu_device*gpu=participant?participant->context:NULL;
	if(!gpu)return EINVAL;
	vgpu_handoff_snapshot*snapshot=zalloc(sizeof(*snapshot));
	if(!snapshot)return ENOMEM;
	for(unsigned i=0;i<gpu->num_scanouts;i++){
		device*dev=gpu->outputs[i];
		virtio_gpu_output*output=dev?dev->data:NULL;
		snapshot->active[i]=output&&output->scanout_enabled;
	}
	*prepared=snapshot;
	return 0;
}

static int vgpu_handoff_drain(device_handoff_participant*participant,void*prepared){
	virtio_gpu_device*gpu=participant?participant->context:NULL;
	vgpu_handoff_snapshot*snapshot=prepared;
	if(!gpu||!snapshot)return EINVAL;
	for(unsigned i=0;i<gpu->num_scanouts;i++){
		if(!snapshot->active[i])continue;
		device*dev=gpu->outputs[i];
		virtio_gpu_output*output=dev?dev->data:NULL;
		if(!output||!output->scanout_enabled)return ESTALE;
		output->resource_ready=false;
		/* Scheduler handoff froze the worker; only joining it would deadlock. */
		vgpu_present_quiesce(output);
		int r=vgpu_set_scanout(output,false);
		if(r)return r;
	}
	return 0;
}

static void vgpu_handoff_rollback(device_handoff_participant*participant,void*prepared){
	virtio_gpu_device*gpu=participant?participant->context:NULL;
	vgpu_handoff_snapshot*snapshot=prepared;
	if(!gpu||!snapshot)return;
	for(unsigned i=0;i<gpu->num_scanouts;i++){
		if(!snapshot->active[i])continue;
		device*dev=gpu->outputs[i];
		virtio_gpu_output*output=dev?dev->data:NULL;
		if(output&&!vgpu_set_scanout(output,true)){
			output->resource_ready=true;
			vgpu_present_resume(output);
		}
	}
}

static void vgpu_handoff_release(device_handoff_participant*participant,void*prepared){
	(void)participant;
	free(prepared);
}

static int vgpu_handoff_stop(device_handoff_participant*participant,void*prepared){
	virtio_gpu_device*gpu=participant?participant->context:NULL;
	vgpu_handoff_snapshot*snapshot=prepared;
	if(!gpu||!snapshot)return EINVAL;
	for(unsigned i=0;i<gpu->num_scanouts;i++){
		if(!snapshot->active[i])continue;
		device*dev=gpu->outputs[i];
		virtio_gpu_output*output=dev?dev->data:NULL;
		if(!output||output->scanout_enabled||output->resource_ready)return EBUSY;
	}
	return 0;
}

static const device_handoff_ops vgpu_handoff_ops={
	.prepare=vgpu_handoff_prepare,
	.drain=vgpu_handoff_drain,
	.rollback=vgpu_handoff_rollback,
	.release=vgpu_handoff_release,
	.stop=vgpu_handoff_stop,
};

void vgpu_config_changed(virtio_device*vdev){
	virtio_gpu_device*gpu=vdev?vdev->driver_data:NULL;
	uint32_t events=0;
	if(!gpu||!vdev->ops||!vdev->ops->read_config)return;
	if(vdev->ops->read_config(
		vdev,offsetof(virtio_gpu_config,events_read),&events,sizeof(events)
	))return;
	events=virtio_le32_to_cpu(events);
	if(!(events&VIRTIO_GPU_EVENT_DISPLAY))return;
	uint32_t acknowledge=virtio_cpu_to_le32(VIRTIO_GPU_EVENT_DISPLAY);
	if(vdev->ops->write_config)
		(void)vdev->ops->write_config(
			vdev,offsetof(virtio_gpu_config,events_clear),
			&acknowledge,sizeof(acknowledge)
		);
	uintn_t flags=spinlock_lock_irqsave(&gpu->hotplug_lock);
	bool queue=!gpu->removing;
	if(queue)gpu->hotplug_retry=true;
	spinlock_unlock_irqrestore(&gpu->hotplug_lock,flags);
	if(queue)(void)queue_work(system_wq,&gpu->hotplug_work);
}

static bool vgpu_hotplug_take(virtio_gpu_device*gpu){
	uintn_t flags=spinlock_lock_irqsave(&gpu->hotplug_lock);
	bool retry=gpu->hotplug_retry&&!gpu->removing;
	gpu->hotplug_retry=false;
	spinlock_unlock_irqrestore(&gpu->hotplug_lock,flags);
	return retry;
}

static void vgpu_hotplug_defer(virtio_gpu_device*gpu){
	uintn_t flags=spinlock_lock_irqsave(&gpu->hotplug_lock);
	bool defer=!gpu->removing;
	spinlock_unlock_irqrestore(&gpu->hotplug_lock,flags);
	if(defer)(void)schedule_delayed_work(&gpu->hotplug_delayed,100);
}

void vgpu_hotplug_deferred(work_struct*work){
	delayed_work*delayed=to_delayed_work(work);
	virtio_gpu_device*gpu=container_of(delayed,virtio_gpu_device,hotplug_delayed);
	uintn_t flags=spinlock_lock_irqsave(&gpu->hotplug_lock);
	bool queue=!gpu->removing;
	if(queue)gpu->hotplug_retry=true;
	spinlock_unlock_irqrestore(&gpu->hotplug_lock,flags);
	if(queue)(void)queue_work(system_wq,&gpu->hotplug_work);
}

static int vgpu_reconcile_output(
	virtio_gpu_device*gpu,unsigned scanout,bool enabled,
	uint32_t width,uint32_t height
){
	device*dev=gpu->outputs[scanout];
	virtio_gpu_output*output=dev?dev->data:NULL;
	int r;
	if(!enabled){
		if(!output||(!output->active&&!output->display.registered))return 0;
		r=vgpu_output_stop(output);
		if(r)log_warn(
			"virtio-gpu: scanout %u disconnect deferred: %s",
			scanout,strerror(r)
		);
		else log_debug("virtio-gpu: scanout %u disconnected",scanout);
		return r;
	}
	if(!dev){
		r=vgpu_register_output(gpu,scanout,width,height);
		if(r){
			log_warn("virtio-gpu: register scanout %u failed: %s",scanout,strerror(r));
			return r;
		}
		dev=gpu->outputs[scanout];
		output=dev->data;
	}
	if(!output->active){
		if(output->display.registered){
			r=vgpu_output_stop(output);
			if(r)return r;
		}
		r=vgpu_output_start(output,width,height);
		if(r){
			log_warn("virtio-gpu: start scanout %u failed: %s",scanout,strerror(r));
			return r;
		}
		return 0;
	}
	if(output->mode.width!=width||output->mode.height!=height){
		if((r=vgpu_output_stop(output)))return r;
		if((r=vgpu_output_start(output,width,height))){
			log_warn("virtio-gpu: resize scanout %u failed: %s",scanout,strerror(r));
			return r;
		}
		return 0;
	}
	return vgpu_output_refresh(output,width,height);
}

void vgpu_hotplug_work(work_struct*work){
	virtio_gpu_device*gpu=container_of(work,virtio_gpu_device,hotplug_work);
	virtio_gpu_resp_display_info info;
	if(!gpu)return;
	mutex_lock_uninterruptible(&gpu->output_lock);
	while(vgpu_hotplug_take(gpu)){
		if(gpu->removing)break;
		if(vgpu_get_display_info(gpu,&info)){
			log_warn("virtio-gpu: display change query failed");
			break;
		}
		size_t active=0;
		bool retry=false;
		for(unsigned i=0;i<gpu->num_scanouts;i++){
			uint32_t enabled=virtio_le32_to_cpu(info.pmodes[i].enabled);
			uint32_t width=virtio_le32_to_cpu(info.pmodes[i].r.width);
			uint32_t height=virtio_le32_to_cpu(info.pmodes[i].r.height);
			int r=vgpu_reconcile_output(
				gpu,i,enabled&&width&&height,width,height
			);
			if(r==EBUSY)retry=true;
			device*dev=gpu->outputs[i];
			virtio_gpu_output*output=dev?dev->data:NULL;
			if(output&&output->active){
				log_debug(
					"virtio-gpu: scanout %u active %zux%zu, %zu modes, %"FMT_U64" frames",
					i,output->mode.width,output->mode.height,output->mode_count,
					output->present_count
				);
				active++;
			}
		}
		if(gpu->output_count!=active){
			log_debug(
				"virtio-gpu: %zu/%u active scanouts after display change",
				active,gpu->num_scanouts
			);
			gpu->output_count=active;
		}
		if(retry)vgpu_hotplug_defer(gpu);
	}
	/* A disconnected output may return without another config interrupt. */
	if(!gpu->output_count&&!gpu->removing)
		(void)queue_delayed_work(system_wq,&gpu->hotplug_delayed,1000);
	mutex_unlock(&gpu->output_lock);
}

static int vgpu_probe(virtio_device*vdev){
	virtio_gpu_resp_display_info info;
	virtio_gpu_device*gpu;
	uint16_t control_size,cursor_size;
	uint32_t width,height,enabled;
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_GPU))RET(EINVAL);
	if(unlikely(!(gpu=zalloc(sizeof(*gpu)))))RET(ENOMEM);
	gpu->refs=1;
	gpu->vdev=vdev,vdev->driver_data=gpu;
	mutex_init(&gpu->command_lock,"virtio-gpu-command");
	mutex_init(&gpu->output_lock,"virtio-gpu-output");
	spinlock_init(&gpu->hotplug_lock);
	completion_init(&gpu->command_done,"virtio-gpu-command");
	gpu->command_response_size=MAX(sizeof(virtio_gpu_resp_display_info),
		sizeof(virtio_gpu_resp_edid));
	if(unlikely(!(gpu->command_response=malloc(gpu->command_response_size)))){
		vdev->driver_data=NULL;
		vgpu_device_put(gpu);
		return ENOMEM;
	}
	__atomic_add_fetch(&live_command_responses,1,__ATOMIC_RELEASE);
	INIT_WORK(&gpu->remove_work,vgpu_remove_work);
	INIT_WORK(&gpu->hotplug_work,vgpu_hotplug_work);
	INIT_DELAYED_WORK(&gpu->hotplug_delayed,vgpu_hotplug_deferred);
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
	vdev->config_changed=vgpu_config_changed;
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
	for(unsigned i=0;i<gpu->num_scanouts;i++)if(gpu->outputs[i]){
		snprintf(gpu->handoff_name,sizeof(gpu->handoff_name),"%s",gpu->outputs[i]->id);
		break;
	}
	gpu->handoff=(device_handoff_participant){
		.name=gpu->handoff_name,
		.ops=&vgpu_handoff_ops,
		.context=gpu,
	};
	if((r=device_handoff_register(&gpu->handoff)))goto fail_handoff;
	gpu->handoff_registered=true;
	log_info(
		"virtio-gpu: registered %zu/%u active scanouts",
		gpu->output_count,gpu->num_scanouts
	);
	return 0;
fail_handoff:
	virtio_reset_device(vdev);
	if(gpu->cursorq)virtio_queue_delete(gpu->cursorq),gpu->cursorq=NULL;
	if(gpu->controlq)virtio_queue_delete(gpu->controlq),gpu->controlq=NULL;
	vdev->driver_data=NULL;
	vgpu_device_put(gpu);
	return r;
fail_queues:
	virtio_reset_device(vdev);
	if(gpu->cursorq)virtio_queue_delete(gpu->cursorq),gpu->cursorq=NULL;
fail_queue:
	if(gpu->controlq)virtio_queue_delete(gpu->controlq),gpu->controlq=NULL;
fail:
	vdev->driver_data=NULL;
	vgpu_device_put(gpu);
	return r;
}

static void vgpu_remove(virtio_device*vdev){
	virtio_gpu_device*gpu=vdev?vdev->driver_data:NULL;
	if(!gpu)return;
	vdev->config_changed=NULL;
	spinlock_lock(&gpu->hotplug_lock);
	gpu->removing=true;
	spinlock_unlock(&gpu->hotplug_lock);
	(void)cancel_work_sync(&gpu->hotplug_work);
	(void)cancel_delayed_work_sync(&gpu->hotplug_delayed);
	bool handoff_busy=false;
	if(gpu->handoff_registered){
		int r=device_handoff_unregister(&gpu->handoff);
		if(r){
			handoff_busy=true;
			log_warn("virtio-gpu: handoff participant busy during removal: %s",strerror(r));
		}else gpu->handoff_registered=false;
	}
	mutex_lock_uninterruptible(&gpu->output_lock);
	for(size_t i=0;i<gpu->num_scanouts;i++){
		device*dev=gpu->outputs[i];
		virtio_gpu_output*output=dev?dev->data:NULL;
		if(!output)continue;
		vgpu_output_destroy(output);
	}
	mutex_unlock(&gpu->output_lock);
	vdev->driver_data=NULL;
	if(handoff_busy)(void)queue_work(system_wq,&gpu->remove_work);
	else vgpu_device_put(gpu);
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
