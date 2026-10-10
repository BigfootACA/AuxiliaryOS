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
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/irq.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/dma.h>
#include<kernel/driver.h>
#include<kernel/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/driver/display.h>
#include<kernel/virtio.h>
#include<kernel/virtio_gpu.h>
#include<platform.h>
#include"virtio-internal.h"
#include"../interaction/display/edid/virtio.h"

#define VGPU_CONTROL_QUEUE 0
#define VGPU_CURSOR_QUEUE  1
#define VGPU_BYTES_PER_PIXEL 4

typedef struct virtio_gpu_device virtio_gpu_device;
typedef struct virtio_gpu_output virtio_gpu_output;

struct virtio_gpu_device{
	virtio_device*vdev;
	virtio_queue*controlq;
	virtio_queue*cursorq;
	mutex command_lock;
	completion command_done;
	device*outputs[VIRTIO_GPU_MAX_SCANOUTS];
	size_t output_count;
	uint32_t num_scanouts;
};

struct virtio_gpu_output{
	/* display_device must remain first for display_from_device(). */
	display_device display;
	virtio_gpu_device*gpu;
	display_mode mode;
	void*buffer;
	dma_addr_t buffer_dma;
	size_t buffer_size;
	uint32_t scanout_id;
	uint32_t resource_id;
	bool resource_ready;
};

static uint32_t vgpu_le32(uint32_t value){return virtio_cpu_to_le32(value);}
static uint64_t vgpu_le64(uint64_t value){return virtio_cpu_to_le64(value);}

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

static bool vgpu_control_irq(virtio_queue*vq){
	virtio_gpu_device*gpu=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	if(unlikely(!gpu||vq!=gpu->controlq))return false;
	complete(&gpu->command_done);
	return true;
}

static int vgpu_command(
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
		.addr=response,.length=response_size,.device_writes=true,
	};
	if(unlikely((r=virtio_queue_add(gpu->controlq,sg,count,command))!=0))goto done;
	virtio_queue_kick(gpu->controlq);
	if(sleepable){
		do r=wait_for_completion(&gpu->command_done);while(r==EINTR);
		if(unlikely(r!=0))goto done;
		cookie=virtio_queue_get_buf(gpu->controlq,&used);
	}else while(!(cookie=virtio_queue_get_buf(gpu->controlq,&used)))cpu_relax();
	if(unlikely(cookie!=command||used<sizeof(virtio_gpu_ctrl_hdr))){
		r=EIO;
		goto done;
	}
	type=virtio_le32_to_cpu(((virtio_gpu_ctrl_hdr*)response)->type);
	r=vgpu_response_error(type);
	if(!r&&unlikely(type!=expected||used<response_size))r=EPROTO;
	done:
	mutex_unlock(&gpu->command_lock);
	return r;
}

static int vgpu_get_display_info(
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
		.x=vgpu_le32(x),.y=vgpu_le32(y),
		.width=vgpu_le32(width),.height=vgpu_le32(height),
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

static int vgpu_unref_resource(virtio_gpu_output*output){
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

static int vgpu_set_scanout(virtio_gpu_output*output,bool enable){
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
	area clipped;
	uint64_t offset;
	uint32_t x,y,width,height;
	if(unlikely(!output||!output->gpu||!dirty))RET(EINVAL);
	clipped=*dirty,area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,output->mode.width);
	clipped.d.y=MIN(clipped.d.y,output->mode.height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(ERANGE);
	x=(uint32_t)clipped.s.x,y=(uint32_t)clipped.s.y;
	width=(uint32_t)(clipped.d.x-clipped.s.x);
	height=(uint32_t)(clipped.d.y-clipped.s.y);
	offset=(uint64_t)y*output->mode.stride+(uint64_t)x*VGPU_BYTES_PER_PIXEL;
	command=(virtio_gpu_transfer_to_host_2d){
		.hdr.type=vgpu_le32(VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D),
		.r=vgpu_rect(x,y,width,height),
		.offset=vgpu_le64(offset),
		.resource_id=vgpu_le32(output->resource_id),
	};
	dma_sync_single_for_device(
		output->gpu->vdev->dev,output->buffer_dma,
		output->buffer_size,DMA_TO_DEVICE
	);
	return vgpu_command(
		output->gpu,&command,sizeof(command),NULL,0,&response,sizeof(response),
		VIRTIO_GPU_RESP_OK_NODATA
	);
}

static int vgpu_flush_resource(virtio_gpu_output*output,const area*dirty){
	virtio_gpu_ctrl_hdr response;
	virtio_gpu_resource_flush command;
	area clipped;
	uint32_t x,y,width,height;
	if(unlikely(!output||!output->gpu||!dirty))RET(EINVAL);
	clipped=*dirty,area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,output->mode.width);
	clipped.d.y=MIN(clipped.d.y,output->mode.height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(ERANGE);
	x=(uint32_t)clipped.s.x,y=(uint32_t)clipped.s.y;
	width=(uint32_t)(clipped.d.x-clipped.s.x);
	height=(uint32_t)(clipped.d.y-clipped.s.y);
	command=(virtio_gpu_resource_flush){
		.hdr.type=vgpu_le32(VIRTIO_GPU_CMD_RESOURCE_FLUSH),
		.r=vgpu_rect(x,y,width,height),
		.resource_id=vgpu_le32(output->resource_id),
	};
	return vgpu_command(
		output->gpu,&command,sizeof(command),NULL,0,&response,sizeof(response),
		VIRTIO_GPU_RESP_OK_NODATA
	);
}

static int vgpu_display_flush(device*dev,const area*dirty){
	virtio_gpu_output*output=dev?dev->data:NULL;
	int r;
	if(unlikely(!output||!output->gpu||!output->resource_ready))RET(ENODEV);
	if((r=vgpu_transfer(output,dirty))!=0)return r;
	return vgpu_flush_resource(output,dirty);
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
	if((r=vgpu_create_resource(output))!=0)goto fail_buffer;
	if((r=vgpu_attach_backing(output))!=0)goto fail_resource;
	if((r=vgpu_set_scanout(output,true))!=0)goto fail_resource;
	full=(area){{0,0},{output->mode.width,output->mode.height}};
	if((r=vgpu_transfer(output,&full))!=0||
	   (r=vgpu_flush_resource(output,&full))!=0)goto fail_scanout;
	if((r=display_device_init(
	   &output->display,dev,output->buffer,output->buffer_size,
	   &output->mode,1,0
	))!=0)goto fail_scanout;
	r=vgpu_read_edid(output);
	if(r&&r!=ENOTSUP)dev_warn(dev,"VirtIO GPU scanout %u EDID unavailable: %s",output->scanout_id,strerror(r));
	output->resource_ready=true;
	dev_info(dev,"VirtIO GPU scanout %u: %zux%zu BGRA8888",
		output->scanout_id,output->mode.width,output->mode.height);
	return 0;
	fail_scanout:
	(void)vgpu_set_scanout(output,false);
	fail_resource:
	(void)vgpu_unref_resource(output);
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

static int vgpu_register_output(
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
		.id=0,.refresh_millihz=60000,.width=width,.height=height,
		.stride=stride,.format=FORMAT_BGRA8888,
		.flags=DISPLAY_MODE_PREFERRED,
	};
	if((r=display_mode_required_size(&output->mode,&required))!=0)goto fail;
	if(unlikely(required>UINT32_MAX)){r=EOVERFLOW;goto fail;}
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
	if(unlikely(control_size<3||!cursor_size)){r=ENOSPC;goto fail;}
	if(unlikely(!(gpu->controlq=virtio_queue_create(
	   vdev,VGPU_CONTROL_QUEUE,control_size
	)))){r=errno?:ENOMEM;goto fail;}
	if(unlikely(!(gpu->cursorq=virtio_queue_create(
	   vdev,VGPU_CURSOR_QUEUE,cursor_size
	)))){r=errno?:ENOMEM;goto fail_queue;}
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
	if(unlikely(!gpu->output_count)){r=ENODEV;goto fail_queues;}
	log_info("virtio-gpu: registered %zu/%u active scanouts",
		gpu->output_count,gpu->num_scanouts);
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
