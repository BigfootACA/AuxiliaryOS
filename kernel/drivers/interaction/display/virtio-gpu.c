/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * VirtIO GPU 1.x 2D scanout driver.
 */
#define TAG "virtio-gpu"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/irq.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/soc/dma.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/virtio/virtio.h>
#include"virtio-gpu.h"
#include"virtio-gpu-private.h"
#include<kernel/task/handoff.h>
#include"edid/virtio.h"
#include<platform.h>
#include<kernel/virtio/virtio-internal.h>

#define VGPU_BYTES_PER_PIXEL 4
#define VGPU_WAIT_POLL_MS 16
#define VGPU_PRESENT_PERIOD_MS 33

static uint32_t vgpu_le32(uint32_t value){
	return virtio_cpu_to_le32(value);
}
static uint64_t vgpu_le64(uint64_t value){
	return virtio_cpu_to_le64(value);
}

static int vgpu_response_error(uint32_t type){
	switch(type){
		case VIRTIO_GPU_RESP_OK_NODATA:
		case VIRTIO_GPU_RESP_OK_DISPLAY_INFO:
		case VIRTIO_GPU_RESP_OK_EDID:return 0;
		case VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY:return ENOMEM;
		case VIRTIO_GPU_RESP_ERR_INVALID_SCANOUT_ID:return ENXIO;
		case VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID:return ENOENT;
		case VIRTIO_GPU_RESP_ERR_INVALID_CONTEXT_ID:
		case VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER:return EINVAL;
		case VIRTIO_GPU_RESP_ERR_UNSPEC:
		default:return EIO;
	}
}

bool vgpu_control_irq(virtio_queue*vq){
	virtio_gpu_device*gpu=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	if(unlikely(!gpu||vq!=gpu->controlq))return false;
	complete(&gpu->command_done);
	return true;
}

int vgpu_command(
	virtio_gpu_device*gpu,void*command,size_t command_size,
	void*data,size_t data_size,void*response,size_t response_size,
	uint32_t expected
){
	virtio_sg sg[3];
	void*cookie;
	size_t count=0;
	uint32_t used=0,type;
	int r;
	bool sleepable;
	if(unlikely(!gpu||!gpu->vdev||!gpu->controlq||!command||
	command_size<sizeof(virtio_gpu_ctrl_hdr)||!response||
	response_size<sizeof(virtio_gpu_ctrl_hdr)))RET(EINVAL);
	sleepable=sched_is_enabled()&&irq_enabled()&&
		!__atomic_load_n(&gpu->vdev->removing,__ATOMIC_ACQUIRE);
	r=sleepable?mutex_lock(&gpu->command_lock):mutex_trylock(&gpu->command_lock);
	if(unlikely(r!=0))return r;
	memzero(response,response_size);
	completion_reinit(&gpu->command_done);
	sg[count++]=(virtio_sg){.addr=command,.length=command_size};
	if(data&&data_size)sg[count++]=(virtio_sg){.addr=data,.length=data_size};
	sg[count++]=(virtio_sg){
		.addr=response,
		.length=response_size,
		.device_writes=true,
	};
	if(unlikely((r=virtio_queue_add(gpu->controlq,sg,count,command))!=0))goto done;
	virtio_queue_kick(gpu->controlq);
	{
		unsigned spins=0;
		cookie=NULL;
		while(!(cookie=virtio_queue_get_buf(gpu->controlq,&used))){
			if(!sleepable){
				if(++spins>10000000U){
					r=ETIMEDOUT;
					goto done;
				}
				cpu_relax();
				continue;
			}
			do{
				r=wait_for_completion_timeout(&gpu->command_done,VGPU_WAIT_POLL_MS);
			}while(r==EINTR);
			if(r==ENOTSUP)r=ETIMEDOUT;
			if(r&&r!=ETIMEDOUT)goto done;
			if(r==ETIMEDOUT)virtio_input_poll_pending();
		}
		r=0;
	}
	if(unlikely(cookie!=command||used<sizeof(virtio_gpu_ctrl_hdr))){
		r=EIO;
		goto done;
	}
	type=virtio_le32_to_cpu(((virtio_gpu_ctrl_hdr*)response)->type);
	r=vgpu_response_error(type);
	if(!r&&unlikely(type!=expected||used<response_size))r=EPROTO;
	done:
	mutex_unlock(&gpu->command_lock);
	/*
	 * Scanout present keeps one vCPU in this path. Tablet IRQs that land on
	 * the idle CPU never schedule the virtio-input worker, so drain events
	 * here after the GPU lock is dropped.
	 */
	virtio_input_poll_pending();
	return r;
}

int vgpu_get_display_info(
	virtio_gpu_device*gpu,virtio_gpu_resp_display_info*response
){
	virtio_gpu_ctrl_hdr command={
		.type=vgpu_le32(VIRTIO_GPU_CMD_GET_DISPLAY_INFO),
	};
	return vgpu_command(
		gpu,&command,sizeof(command),NULL,0,response,sizeof(*response),
		VIRTIO_GPU_RESP_OK_DISPLAY_INFO
	);
}

static int vgpu_read_edid(virtio_gpu_output*output){
	virtio_gpu_device*gpu=output->gpu;
	if(!(gpu->vdev->features&BIT(VIRTIO_GPU_F_EDID)))return ENOTSUP;
	virtio_gpu_cmd_get_edid command={
		.hdr.type=virtio_cpu_to_le32(VIRTIO_GPU_CMD_GET_EDID),
		.scanout=virtio_cpu_to_le32(output->scanout_id),
	};
	virtio_gpu_resp_edid response;
	int r=vgpu_command(gpu,&command,sizeof(command),NULL,0,&response,sizeof(response),VIRTIO_GPU_RESP_OK_EDID);
	if(r)return r;
	return vgpu_update_edid(output->display.endpoint,response.edid,virtio_le32_to_cpu(response.size));
}

static virtio_gpu_rect vgpu_rect(
	uint32_t x,uint32_t y,uint32_t width,uint32_t height
){
	return (virtio_gpu_rect){
		.x=vgpu_le32(x),
		.y=vgpu_le32(y),
		.width=vgpu_le32(width),
		.height=vgpu_le32(height),
	};
}

static int vgpu_create_resource(virtio_gpu_output*output){
	virtio_gpu_ctrl_hdr response;
	virtio_gpu_resource_create_2d command={
		.hdr.type=vgpu_le32(VIRTIO_GPU_CMD_RESOURCE_CREATE_2D),
		.resource_id=vgpu_le32(output->resource_id),
		.format=vgpu_le32(VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM),
		.width=vgpu_le32((uint32_t)output->mode.width),
		.height=vgpu_le32((uint32_t)output->mode.height),
	};
	return vgpu_command(
		output->gpu,&command,sizeof(command),NULL,0,&response,sizeof(response),
		VIRTIO_GPU_RESP_OK_NODATA
	);
}

int vgpu_unref_resource(virtio_gpu_output*output){
	virtio_gpu_ctrl_hdr response;
	virtio_gpu_resource_unref command={
		.hdr.type=vgpu_le32(VIRTIO_GPU_CMD_RESOURCE_UNREF),
		.resource_id=vgpu_le32(output->resource_id),
	};
	return vgpu_command(
		output->gpu,&command,sizeof(command),NULL,0,&response,sizeof(response),
		VIRTIO_GPU_RESP_OK_NODATA
	);
}

static int vgpu_attach_backing(virtio_gpu_output*output){
	virtio_gpu_ctrl_hdr response;
	virtio_gpu_resource_attach_backing command={
		.hdr.type=vgpu_le32(VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING),
		.resource_id=vgpu_le32(output->resource_id),
		.nr_entries=vgpu_le32(1),
	};
	virtio_gpu_mem_entry entry={
		.addr=vgpu_le64(output->buffer_dma),
		.length=vgpu_le32((uint32_t)output->buffer_size),
	};
	return vgpu_command(
		output->gpu,&command,sizeof(command),&entry,sizeof(entry),
		&response,sizeof(response),VIRTIO_GPU_RESP_OK_NODATA
	);
}

int vgpu_set_scanout(virtio_gpu_output*output,bool enable){
	virtio_gpu_ctrl_hdr response;
	virtio_gpu_set_scanout command={
		.hdr.type=vgpu_le32(VIRTIO_GPU_CMD_SET_SCANOUT),
		.r=enable?vgpu_rect(
			0,0,(uint32_t)output->mode.width,(uint32_t)output->mode.height
		):(virtio_gpu_rect){0},
		.scanout_id=vgpu_le32(output->scanout_id),
		.resource_id=vgpu_le32(enable?output->resource_id:0),
	};
	return vgpu_command(
		output->gpu,&command,sizeof(command),NULL,0,&response,sizeof(response),
		VIRTIO_GPU_RESP_OK_NODATA
	);
}

static int vgpu_transfer(virtio_gpu_output*output,const area*dirty){
	virtio_gpu_ctrl_hdr response;
	virtio_gpu_transfer_to_host_2d command;
	uint32_t width,height;
	(void)dirty;
	if(unlikely(!output||!output->gpu))RET(EINVAL);
	/*
	 * QEMU 10.2 copies stride*height in one iov_to_buf when x==0 and width is
	 * the pixman image width. A non-zero offset still walks the mapped iov.
	 * Always transfer the whole scanout from offset 0 so that path stays one
	 * bulk copy. Partial flushes still clip RESOURCE_FLUSH for VNC.
	 */
	width=(uint32_t)output->mode.width;
	height=(uint32_t)output->mode.height;
	dma_sync_single_for_device(
		output->gpu->vdev->dev,output->buffer_dma,output->buffer_size,DMA_TO_DEVICE
	);
	command=(virtio_gpu_transfer_to_host_2d){
		.hdr.type=vgpu_le32(VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D),
		.r=vgpu_rect(0,0,width,height),
		.offset=vgpu_le64(0),
		.resource_id=vgpu_le32(output->resource_id),
	};
	return vgpu_command(
		output->gpu,&command,sizeof(command),NULL,0,&response,sizeof(response),
		VIRTIO_GPU_RESP_OK_NODATA
	);
}

static int vgpu_flush_resource(virtio_gpu_output*output,const area*dirty){
	virtio_gpu_ctrl_hdr response;
	virtio_gpu_resource_flush command;
	area clipped;
	uint32_t y,height;
	if(unlikely(!output||!output->gpu||!dirty))RET(EINVAL);
	clipped=*dirty,area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,output->mode.width);
	clipped.d.y=MIN(clipped.d.y,output->mode.height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(ERANGE);
	y=(uint32_t)clipped.s.y;
	height=(uint32_t)(clipped.d.y-clipped.s.y);
	command=(virtio_gpu_resource_flush){
		.hdr.type=vgpu_le32(VIRTIO_GPU_CMD_RESOURCE_FLUSH),
		.r=vgpu_rect(0,y,(uint32_t)output->mode.width,height),
		.resource_id=vgpu_le32(output->resource_id),
	};
	return vgpu_command(
		output->gpu,&command,sizeof(command),NULL,0,&response,sizeof(response),
		VIRTIO_GPU_RESP_OK_NODATA
	);
}

static void vgpu_area_join(area*into,const area*extra){
	if(!into||!extra)return;
	if(extra->s.x<into->s.x)into->s.x=extra->s.x;
	if(extra->s.y<into->s.y)into->s.y=extra->s.y;
	if(extra->d.x>into->d.x)into->d.x=extra->d.x;
	if(extra->d.y>into->d.y)into->d.y=extra->d.y;
}

static int vgpu_host_present(virtio_gpu_output*output,const area*dirty){
	int r;
	if((r=vgpu_transfer(output,dirty))!=0)return r;
	return vgpu_flush_resource(output,dirty);
}

static int vgpu_present_worker(void*arg){
	virtio_gpu_output*output=arg;
	int r;
	if(unlikely(!output))RET(EINVAL);
	__atomic_store_n(&output->present_running,true,__ATOMIC_RELEASE);
	log_info("virtio-gpu present worker running");
	while(!__atomic_load_n(&output->present_stop,__ATOMIC_ACQUIRE)){
		area dirty;
		uintn_t flags;
		flags=spinlock_lock_irqsave(&output->present_lock);
		while(!output->present_pending&&!__atomic_load_n(&output->present_stop,__ATOMIC_ACQUIRE)){
			r=sched_handoff_wait(
				&output->present_wait,&output->present_lock,&flags,1000
			);
			if(r&&r!=ETIMEDOUT&&r!=EINTR){
				spinlock_unlock_irqrestore(&output->present_lock,flags);
				return r;
			}
		}
		if(__atomic_load_n(&output->present_stop,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&output->present_lock,flags);
			break;
		}
		dirty=output->present_dirty;
		output->present_pending=false;
		spinlock_unlock_irqrestore(&output->present_lock,flags);
		if(timer_is_initialized()&&sched_is_enabled())
			task_msleep(VGPU_PRESENT_PERIOD_MS);
		if(__atomic_load_n(&output->present_stop,__ATOMIC_ACQUIRE))break;
		flags=spinlock_lock_irqsave(&output->present_lock);
		if(output->present_pending){
			vgpu_area_join(&dirty,&output->present_dirty);
			output->present_pending=false;
		}
		spinlock_unlock_irqrestore(&output->present_lock,flags);
		if(!output->gpu||!output->resource_ready)continue;
		(void)vgpu_host_present(output,&dirty);
	}
	__atomic_store_n(&output->present_running,false,__ATOMIC_RELEASE);
	RET(0);
}

/*
 * Snapshot the damaged rows into the transfer buffer. The caller holds the
 * compositor's overlay lock, so what lands here is a complete frame; the
 * present worker then copies it to the host without racing the next
 * composition, which is what used to tear a dragged window.
 */
static void vgpu_capture(virtio_gpu_output*output){
	if(!output->compose||output->compose==output->buffer)return;
	/*
	 * The whole scanout is copied, not just the reported damage. The transfer
	 * below already sends every row for QEMU's bulk path, so a repaint that
	 * under-reports its damage must not be able to strand a stale rectangle
	 * in the pages the host reads.
	 */
	memcpy(output->buffer,output->compose,output->buffer_size);
}

static int vgpu_display_flush(device*dev,const area*dirty){
	virtio_gpu_output*output=dev?dev->data:NULL;
	area clipped;
	uintn_t flags;
	bool async;
	if(unlikely(!output||!output->gpu||!output->resource_ready||!dirty))RET(ENODEV);
	clipped=*dirty,area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,output->mode.width);
	clipped.d.y=MIN(clipped.d.y,output->mode.height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(ERANGE);
	vgpu_capture(output);
	async=output->present_worker&&__atomic_load_n(&output->present_running,__ATOMIC_ACQUIRE)&&sched_is_enabled();
	if(!async)
		return vgpu_host_present(output,&clipped);
	flags=spinlock_lock_irqsave(&output->present_lock);
	if(output->present_pending)vgpu_area_join(&output->present_dirty,&clipped);
	else output->present_dirty=clipped,output->present_pending=true;
	(void)wait_queue_wake(&output->present_wait);
	spinlock_unlock_irqrestore(&output->present_lock,flags);
	RET(0);
}

static int vgpu_display_set_mode(device*dev,const display_mode*mode){
	virtio_gpu_output*output=dev?dev->data:NULL;
	if(unlikely(!output||!output->gpu||!mode))RET(EINVAL);
	if(mode->id!=output->mode.id||mode->width!=output->mode.width||
	mode->height!=output->mode.height||mode->stride!=output->mode.stride||
	mode->format!=output->mode.format)RET(ENOTSUP);
	return vgpu_set_scanout(output,true);
}

static int vgpu_display_probe(device*dev){
	virtio_gpu_output*output=dev?dev->data:NULL;
	area full;
	int r;
	if(unlikely(!output||!output->gpu||!output->gpu->vdev))RET(ENODEV);
	if(unlikely(output->buffer_size>UINT32_MAX))RET(EOVERFLOW);
	output->buffer=dma_alloc_coherent(
		output->gpu->vdev->dev,output->buffer_size,&output->buffer_dma
	);
	if(unlikely(!output->buffer))RET(ENOMEM);
	memzero(output->buffer,output->buffer_size);
	/* Composition target, kept apart from the pages the host transfers. */
	if(!(output->compose=zalloc(output->buffer_size))){
		r=ENOMEM;
		goto fail_buffer;
	}
	if((r=vgpu_create_resource(output))!=0)goto fail_compose;
	if((r=vgpu_attach_backing(output))!=0)goto fail_resource;
	if((r=vgpu_set_scanout(output,true))!=0)goto fail_resource;
	full=(area){{0,0},{output->mode.width,output->mode.height}};
	if((r=vgpu_transfer(output,&full))!=0||
	(r=vgpu_flush_resource(output,&full))!=0)goto fail_scanout;
	if((r=display_device_init(
	&output->display,dev,output->compose,output->buffer_size,
	&output->mode,1,0
	))!=0)goto fail_scanout;
	r=vgpu_read_edid(output);
	if(r&&r!=ENOTSUP)dev_warn(dev,"VirtIO GPU scanout %u EDID unavailable: %s",output->scanout_id,strerror(r));
	output->resource_ready=true;
	output->present_wait=(wait_queue)wait_queue_initiator("virtio-gpu-present");
	output->present_lock=spinlock_initiator;
	output->present_worker=task_create_kernel_ex(
		"virtio-gpu-present",vgpu_present_worker,output,TASK_PRIORITY_DEFAULT,false
	);
	if(output->present_worker&&task_start(output->present_worker)!=0){
		task_free(output->present_worker);
		output->present_worker=NULL;
	}
	if(!output->present_worker)
		dev_warn(dev,"virtio-gpu: present worker missing, scanout flushes stay synchronous");
	dev_info(
		dev,"VirtIO GPU scanout %u: %zux%zu BGRA8888",
		output->scanout_id,output->mode.width,output->mode.height
	);
	return 0;
	fail_scanout:
	(void)vgpu_set_scanout(output,false);
	fail_resource:
	(void)vgpu_unref_resource(output);
	fail_compose:
	free(output->compose);
	output->compose=NULL;
	fail_buffer:
	dma_free_coherent(
		output->gpu->vdev->dev,output->buffer_size,
		output->buffer,output->buffer_dma
	);
	output->buffer=NULL,output->buffer_dma=UINT64_MAX;
	return r;
}

static const display_ops vgpu_display_ops={
	.set_mode=vgpu_display_set_mode,
	.flush=vgpu_display_flush,
};

static display_driver vgpu_display_driver={
	.driver={
		.id="virtio-gpu-display",
		.name="VirtIO GPU scanout",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(virtio_gpu_output),
		.probe=vgpu_display_probe,
		.features={.console=true},
	},
	.ops=&vgpu_display_ops,
};

REGISTER_DRIVER(vgpu_display_driver);

static int vgpu_output_name(device*dev){
	if(unlikely(!dev))RET(EINVAL);
	for(size_t i=0;i<UINT16_MAX;i++){
		snprintf(dev->id,sizeof(dev->id),"virtio-gpu%zu",i);
		if(!device_find_by_id(dev->id))return 0;
	}
	RET(ENOSPC);
}

static void vgpu_free_unregistered_device(device*dev){
	if(!dev)return;
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
}

int vgpu_register_output(
	virtio_gpu_device*gpu,unsigned scanout,uint32_t width,uint32_t height
){
	virtio_gpu_output*output;
	device*dev;
	size_t stride,required;
	int r;
	if(unlikely(!gpu||!width||!height||width>SIZE_MAX/VGPU_BYTES_PER_PIXEL))
		RET(EINVAL);
	stride=(size_t)width*VGPU_BYTES_PER_PIXEL;
	if(unlikely(!(dev=device_create_by_driver(&vgpu_display_driver.driver))))
		return errno?:ENOMEM;
	if((r=vgpu_output_name(dev))!=0)goto fail;
	output=dev->data;
	output->gpu=gpu,output->scanout_id=scanout;
	output->resource_id=scanout+1;
	output->buffer_dma=UINT64_MAX;
	output->mode=(display_mode){
		.id=0,
		.refresh_millihz=60000,
		.width=width,
		.height=height,
		.stride=stride,
		.format=FORMAT_BGRA8888,
		.flags=DISPLAY_MODE_PREFERRED,
	};
	if((r=display_mode_required_size(&output->mode,&required))!=0)goto fail;
	if(unlikely(required>UINT32_MAX)){
		r=EOVERFLOW;
		goto fail;
	}
	output->mode.buffer_length=required,output->buffer_size=required;
	/* The transport probe holds its device lock. Registering beneath it here
	* would recurse through parent->lock in device_register(). */
	if((r=device_register(drv_system,dev))!=0)goto fail;
	gpu->outputs[gpu->output_count++]=dev;
	return 0;
	fail:
	vgpu_free_unregistered_device(dev);
	return r;
}
