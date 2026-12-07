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
#include<kernel/interaction/display/display-edid.h>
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
#define VGPU_COMMAND_TIMEOUT_MS 5000U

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
	if(virtio_queue_is_broken(vq))complete_all(&gpu->command_done);
	else complete(&gpu->command_done);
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
	unsigned started;
	if(unlikely(!gpu||!gpu->vdev||!gpu->controlq||!command||
	command_size<sizeof(virtio_gpu_ctrl_hdr)||!response||
	response_size<sizeof(virtio_gpu_ctrl_hdr)))RET(EINVAL);
	sleepable=sched_can_block()&&
		!__atomic_load_n(&gpu->vdev->removing,__ATOMIC_ACQUIRE);
	r=sleepable?mutex_lock(&gpu->command_lock):mutex_trylock(&gpu->command_lock);
	if(unlikely(r!=0))return r;
	if(gpu->command_broken){r=EIO;goto done;}
	if(gpu->command_response_size<response_size){r=ENOSPC;goto done;}
	memzero(response,response_size);
	completion_reinit(&gpu->command_done);
	sg[count++]=(virtio_sg){.addr=command,.length=command_size};
	if(data&&data_size)sg[count++]=(virtio_sg){.addr=data,.length=data_size};
	sg[count++]=(virtio_sg){
		.addr=gpu->command_response,
		.length=response_size,
		.device_writes=true,
	};
	if(unlikely((r=virtio_queue_add(gpu->controlq,sg,count,command))!=0))goto done;
	virtio_queue_kick(gpu->controlq);
	{
		unsigned spins=0;
		started=timer_read_milliseconds();
		cookie=NULL;
		while(!(cookie=virtio_queue_get_buf(gpu->controlq,&used))){
			if(virtio_queue_is_broken(gpu->controlq)){
				r=EIO;
				goto done;
			}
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
			if(r==ETIMEDOUT){
				if(timer_read_milliseconds()-started>=VGPU_COMMAND_TIMEOUT_MS){
					gpu->command_broken=true;
					virtio_reset_device(gpu->vdev);
					r=ETIMEDOUT;
					goto done;
				}
#ifdef CONFIG_VIRTIO_INPUT
				virtio_input_poll_pending();
#endif
			}
			if(__atomic_load_n(&gpu->removing,__ATOMIC_ACQUIRE)){r=ENODEV;goto done;}
		}
		r=0;
	}
	if(unlikely(cookie!=command||used<sizeof(virtio_gpu_ctrl_hdr))){
		r=EIO;
		goto done;
	}
	type=virtio_le32_to_cpu(((virtio_gpu_ctrl_hdr*)gpu->command_response)->type);
	if(response_size)memcpy(response,gpu->command_response,response_size);
	r=vgpu_response_error(type);
	if(!r&&unlikely(type!=expected||used<response_size))r=EPROTO;
	done:
	mutex_unlock(&gpu->command_lock);
	/*
	 * Scanout present keeps one vCPU in this path. Tablet IRQs that land on
	 * the idle CPU never schedule the virtio-input worker, so drain events
	 * here after the GPU lock is dropped.
	 */
#ifdef CONFIG_VIRTIO_INPUT
	virtio_input_poll_pending();
#endif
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

static int vgpu_fetch_edid(
	virtio_gpu_output*output,uint8_t*bytes,size_t capacity,size_t*size
){
	virtio_gpu_device*gpu=output->gpu;
	if(!bytes||!size||capacity<VIRTIO_GPU_EDID_MAX_SIZE)return EINVAL;
	if(!(gpu->vdev->features&BIT(VIRTIO_GPU_F_EDID)))return ENOTSUP;
	virtio_gpu_cmd_get_edid command={
		.hdr.type=virtio_cpu_to_le32(VIRTIO_GPU_CMD_GET_EDID),
		.scanout=virtio_cpu_to_le32(output->scanout_id),
	};
	virtio_gpu_resp_edid response;
	int r=vgpu_command(gpu,&command,sizeof(command),NULL,0,&response,sizeof(response),VIRTIO_GPU_RESP_OK_EDID);
	if(r)return r;
	size_t length=virtio_le32_to_cpu(response.size);
	if(!length){
		*size=0;
		return 0;
	}
	if(length>VIRTIO_GPU_EDID_MAX_SIZE||length<DISPLAY_EDID_BLOCK_SIZE)return EPROTO;
	size_t declared=((size_t)response.edid[126]+1U)*DISPLAY_EDID_BLOCK_SIZE;
	if(declared>length)return EPROTO;
	memcpy(bytes,response.edid,declared);
	*size=declared;
	return 0;
}

int vgpu_read_edid(virtio_gpu_output*output){
	uint8_t bytes[VIRTIO_GPU_EDID_MAX_SIZE];
	size_t size=0;
	int r;
	if(!output)return EINVAL;
	if((r=vgpu_fetch_edid(output,bytes,sizeof(bytes),&size))!=0)return r;
	return vgpu_update_edid(output->display.endpoint,bytes,size);
}

static bool vgpu_edid_matches(
	virtio_gpu_output*output,const uint8_t*bytes,size_t size
){
	display_edid_snapshot snapshot;
	bool matches;
	if(display_endpoint_edid_get(output->display.endpoint,&snapshot))return false;
	matches=snapshot.discovered_size==size&&
		(!size||!memcmp(snapshot.discovered,bytes,size));
	display_edid_snapshot_put(&snapshot);
	return matches;
}

int vgpu_output_refresh(
	virtio_gpu_output*output,uint32_t width,uint32_t height
){
	uint8_t*bytes;
	size_t size=0;
	int r;
	if(unlikely(!output||!output->gpu||!output->gpu->vdev))RET(ENODEV);
	if(unlikely(output->mode.width!=width||output->mode.height!=height))RET(EINVAL);
	if(!(bytes=malloc(VIRTIO_GPU_EDID_MAX_SIZE)))RET(ENOMEM);
	r=vgpu_fetch_edid(output,bytes,VIRTIO_GPU_EDID_MAX_SIZE,&size);
	if(r==ENOTSUP){
		free(bytes);
		return 0;
	}
	if(!r&&vgpu_edid_matches(output,bytes,size)){
		free(bytes);
		return 0;
	}
	free(bytes);
	if(r)return r;
	if((r=vgpu_output_stop(output)))return r;
	return vgpu_output_start(output,width,height);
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
	int r=vgpu_command(
		output->gpu,&command,sizeof(command),NULL,0,&response,sizeof(response),
		VIRTIO_GPU_RESP_OK_NODATA
	);
	if(!r)output->scanout_enabled=enable;
	return r;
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
	if(output&&output->test_present)return output->test_present(output,dirty);
	if((r=vgpu_transfer(output,dirty))!=0)return r;
	if((r=vgpu_flush_resource(output,dirty))!=0)return r;
	output->present_count++;
	return 0;
}

bool vgpu_complete_batch(
	virtio_gpu_output*output,const vgpu_present_batch*batch,int status
){
	display_commit commit;
	if(!batch||!batch->commit_valid)return false;
	commit=batch->commit;
	if(!display_commit_take(output->dev,&commit))return false;
	display_frame_done(output->dev,display_frame_now_ns(),status);
	display_commit_complete(output->dev,&commit,status);
	return true;
}

static void vgpu_present_drop_pending(virtio_gpu_output*output,int status){
	vgpu_present_batch*batch,*next;
	uintn_t flags;
	if(!output)return;
	flags=spinlock_lock_irqsave(&output->present_lock);
	batch=output->present_head;
	output->present_head=output->present_tail=NULL;
	spinlock_unlock_irqrestore(&output->present_lock,flags);
	while(batch){
		next=batch->next;
		vgpu_complete_batch(output,batch,status);
		free(batch);
		batch=next;
	}
}

static bool vgpu_batch_same_commit(
	const vgpu_present_batch*batch,const display_commit*commit,bool valid
){
	return batch&&batch->commit_valid==valid&&
		(!valid||(
			batch->commit.cookie==commit->cookie&&
			batch->commit.generation==commit->generation
		));
}

static int vgpu_present_worker_batch(
	virtio_gpu_output*output,vgpu_present_batch*batch
){
	int r;
	if(!output||!batch)return EINVAL;
	if(__atomic_load_n(&output->present_stop,__ATOMIC_ACQUIRE)||
		!output->gpu||!output->resource_ready){
		vgpu_complete_batch(output,batch,ENODEV);
		return ENODEV;
	}
	r=vgpu_host_present(output,&batch->dirty);
	if(!vgpu_complete_batch(output,batch,r)&&!r)return EIO;
	return r;
}

static int vgpu_present_worker(void*arg){
	virtio_gpu_output*output=arg;
	int r;
	if(unlikely(!output))RET(EINVAL);
	__atomic_store_n(&output->present_running,true,__ATOMIC_RELEASE);
	log_debug("virtio-gpu present worker running");
	while(!__atomic_load_n(&output->present_stop,__ATOMIC_ACQUIRE)){
		vgpu_present_batch*batch;
		uintn_t flags;
		flags=spinlock_lock_irqsave(&output->present_lock);
		while(!output->present_head&&!__atomic_load_n(&output->present_stop,__ATOMIC_ACQUIRE)){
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
		batch=output->present_head;
		output->present_head=batch->next;
		if(!output->present_head)output->present_tail=NULL;
		batch->next=NULL;
		spinlock_unlock_irqrestore(&output->present_lock,flags);
		if(timer_is_initialized()&&sched_is_enabled())
			task_msleep(VGPU_PRESENT_PERIOD_MS);
		if(__atomic_load_n(&output->present_stop,__ATOMIC_ACQUIRE)){
			vgpu_complete_batch(output,batch,ENODEV);
			free(batch);
			break;
		}
		r=vgpu_present_worker_batch(output,batch);
		free(batch);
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
	vgpu_present_batch*batch;
	display_commit commit={0};
	area clipped;
	uintn_t flags;
	bool async;
	if(unlikely(!output||!output->gpu||!output->resource_ready||!dirty))RET(ENODEV);
	clipped=*dirty,area_fix(&clipped);
	clipped.d.x=MIN(clipped.d.x,output->mode.width);
	clipped.d.y=MIN(clipped.d.y,output->mode.height);
	if(unlikely(clipped.s.x>=clipped.d.x||clipped.s.y>=clipped.d.y))RET(ERANGE);
	vgpu_capture(output);
	async=output->test_worker||(
		output->present_worker&&
		__atomic_load_n(&output->present_running,__ATOMIC_ACQUIRE)&&sched_is_enabled()
	);
	if(!async)
		return vgpu_host_present(output,&clipped);
	if(unlikely(!(batch=malloc(sizeof(*batch)))))RET(ENOMEM);
	batch->dirty=clipped,batch->next=NULL;
	batch->commit_valid=display_commit_snapshot(dev,&commit);
	if(batch->commit_valid)batch->commit=commit;
	flags=spinlock_lock_irqsave(&output->present_lock);
	if(output->present_tail&&vgpu_batch_same_commit(
		output->present_tail,&commit,batch->commit_valid
	)){
		vgpu_area_join(&output->present_tail->dirty,&clipped);
		spinlock_unlock_irqrestore(&output->present_lock,flags);
		free(batch);
		return 0;
	}
	if(output->present_tail)output->present_tail->next=batch;
	else output->present_head=batch;
	output->present_tail=batch;
	(void)wait_queue_wake(&output->present_wait);
	spinlock_unlock_irqrestore(&output->present_lock,flags);
	RET(0);
}

int vgpu_test_flush_worker(virtio_gpu_output*output,const area*dirty){
	vgpu_present_batch*batch;
	uintn_t flags;
	int r;
	if(!output||!output->dev||!dirty)return EINVAL;
	output->test_worker=true;
	r=vgpu_display_flush(output->dev,dirty);
	output->test_worker=false;
	if(r)return r;
	flags=spinlock_lock_irqsave(&output->present_lock);
	batch=output->present_head;
	if(batch){
		output->present_head=batch->next;
		if(!output->present_head)output->present_tail=NULL;
	}
	spinlock_unlock_irqrestore(&output->present_lock,flags);
	if(!batch)return EIO;
	r=vgpu_present_worker_batch(output,batch);
	free(batch);
	return r;
}

static bool vgpu_mode_equal(const display_mode*a,const display_mode*b){
	return a->width==b->width&&a->height==b->height&&
		a->stride==b->stride&&a->format==b->format;
}

static int vgpu_build_modes(
	virtio_gpu_output*output,uint32_t width,uint32_t height,
	const uint8_t*edid,size_t edid_size
){
	display_timing*timings=NULL;
	display_mode parsed[VGPU_MAX_MODES];
	size_t stride=(size_t)width*VGPU_BYTES_PER_PIXEL;
	size_t written=0,total=0,built=0,built_total=0;
	int r=0;
	output->mode=(display_mode){
		.id=0,
		.refresh_millihz=60000,
		.width=width,
		.height=height,
		.stride=stride,
		.format=FORMAT_BGRA8888,
		.flags=DISPLAY_MODE_PREFERRED,
	};
	if((r=display_mode_required_size(&output->mode,&output->mode.buffer_length))!=0)return r;
	output->modes[0]=output->mode;
	output->mode_count=1;
	if(!edid_size)return 0;
	r=display_edid_timings(edid,edid_size,NULL,0,&written,&total);
	if(r&&r!=ENOSPC)return 0;
	if(!total)return 0;
	if(total>SIZE_MAX/sizeof(*timings))return EOVERFLOW;
	if(!(timings=malloc(total*sizeof(*timings))))return ENOMEM;
	r=display_edid_timings(edid,edid_size,timings,total,&written,&total);
	if(r&&r!=ENOSPC)goto done;
	r=display_edid_build_modes(
		timings,written,output->mode.buffer_length,parsed,VGPU_MAX_MODES,
		&built,&built_total
	);
	if(r&&r!=ENOSPC)goto done;
	for(size_t i=0;i<built&&output->mode_count<VGPU_MAX_MODES;i++){
		display_mode mode=parsed[i];
		if(mode.width>width||mode.height>height)continue;
		mode.stride=stride;
		mode.buffer_length=stride*mode.height;
		if(mode.buffer_length>output->mode.buffer_length)continue;
		bool duplicate=false;
		for(size_t at=0;at<output->mode_count;at++)
			if(vgpu_mode_equal(&output->modes[at],&mode)){
				if(mode.flags&DISPLAY_MODE_PREFERRED)
					output->modes[at].flags|=DISPLAY_MODE_PREFERRED;
				duplicate=true;
				break;
			}
		if(duplicate)continue;
		mode.id=(uint32_t)output->mode_count;
		output->modes[output->mode_count++]=mode;
	}
	r=0;
done:
	free(timings);
	return r;
}

static int vgpu_display_set_mode(device*dev,const display_mode*mode){
	virtio_gpu_output*output=dev?dev->data:NULL;
	display_mode previous;
	area full;
	bool ready;
	int r;
	if(unlikely(!output||!output->gpu||!output->active||!mode))RET(EINVAL);
	if(mode->id>=output->mode_count||
		!vgpu_mode_equal(&output->modes[mode->id],mode))RET(ENOTSUP);
	if(vgpu_mode_equal(&output->mode,mode))return vgpu_set_scanout(output,true);
	previous=output->mode,ready=output->resource_ready;
	output->resource_ready=false;
	vgpu_present_stop(output);
	if((r=vgpu_set_scanout(output,false))!=0){
		output->resource_ready=ready;
		(void)vgpu_present_start(output);
		return r;
	}
	output->mode=*mode;
	full=(area){{0,0},{output->mode.width,output->mode.height}};
	r=vgpu_set_scanout(output,true);
	if(!r)r=vgpu_transfer(output,&full);
	if(!r)r=vgpu_flush_resource(output,&full);
	if(r){
		output->mode=previous;
		if(vgpu_set_scanout(output,true)==0){
			full=(area){{0,0},{output->mode.width,output->mode.height}};
			(void)vgpu_transfer(output,&full);
			(void)vgpu_flush_resource(output,&full);
			output->resource_ready=ready;
		}
	}else output->resource_ready=true;
	(void)vgpu_present_start(output);
	return r;
}

void vgpu_present_stop(virtio_gpu_output*output){
	if(!output->present_worker)return;
	__atomic_store_n(&output->present_stop,true,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&output->present_wait);
	int r;
	do{
		r=task_join(output->present_worker,NULL);
	}while(r==EINTR);
	output->present_worker=NULL;
	vgpu_present_drop_pending(output,ENODEV);
}

void vgpu_present_quiesce(virtio_gpu_output*output){
	if(!output||!output->present_worker)return;
	__atomic_store_n(&output->present_stop,true,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&output->present_wait);
}

void vgpu_present_resume(virtio_gpu_output*output){
	if(!output||!output->present_worker)return;
	__atomic_store_n(&output->present_stop,false,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&output->present_wait);
}

int vgpu_present_start(virtio_gpu_output*output){
	if(!output)return EINVAL;
	if(output->present_worker)return 0;
	output->present_stop=false;
	output->present_head=output->present_tail=NULL;
	output->present_worker=task_create_kernel_ex(
		"virtio-gpu-present",vgpu_present_worker,output,TASK_PRIORITY_DEFAULT,false
	);
	if(output->present_worker&&task_start(output->present_worker)!=0){
		task_free(output->present_worker);
		output->present_worker=NULL;
	}
	if(!output->present_worker)
		dev_warn(output->dev,"virtio-gpu: present worker missing, scanout flushes stay synchronous");
	return 0;
}

int vgpu_output_start(virtio_gpu_output*output,uint32_t width,uint32_t height){
	device*dev;
	area full;
	uint8_t*edid=NULL;
	size_t edid_size=0;
	int r;
	if(unlikely(!output||!output->gpu||!output->gpu->vdev))RET(ENODEV);
	if(unlikely(output->active||output->display.registered))RET(EBUSY);
	if(unlikely(!width||!height||(size_t)width>SIZE_MAX/VGPU_BYTES_PER_PIXEL))
		RET(EINVAL);
	dev=output->dev;
	output->buffer_size=0;
	if((r=vgpu_build_modes(output,width,height,NULL,0))!=0)return r;
	output->buffer_size=output->mode.buffer_length;
	if(unlikely(output->buffer_size>UINT32_MAX))RET(EOVERFLOW);
	if((edid=malloc(VIRTIO_GPU_EDID_MAX_SIZE))){
		if((r=vgpu_fetch_edid(output,edid,VIRTIO_GPU_EDID_MAX_SIZE,&edid_size))!=0){
			if(r!=ENOTSUP)dev_warn(dev,"VirtIO GPU scanout %u EDID unavailable: %s",
				output->scanout_id,strerror(r));
			edid_size=0;
		}
		if(edid_size&&(r=vgpu_build_modes(
			output,width,height,edid,edid_size
		))!=0)goto fail_edid;
	}
	r=0;
	output->buffer_size=output->modes[0].buffer_length;
	output->buffer=dma_alloc_coherent(
		output->gpu->vdev->dev,output->buffer_size,&output->buffer_dma
	);
	if(unlikely(!output->buffer)){
		r=ENOMEM;
		goto fail_edid;
	}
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
	output->present_count++;
	output->resource_ready=true;
	{
		char connector_key[DISPLAY_RECORD_CONNECTOR_KEY_MAX];
		int written=snprintf(connector_key,sizeof(connector_key),"virtio:%s#scanout=%u",
			dev->id,output->scanout_id);
		if(written>=0&&(size_t)written<sizeof(connector_key))
			(void)display_device_set_identity(&output->display,connector_key,
				DISPLAY_ENDPOINT_ROLE_EXTERNAL,DISPLAY_ENDPOINT_SCANOUT_INDEPENDENT);
	}
	if((r=display_device_init(
	&output->display,dev,output->compose,output->buffer_size,
	output->modes,output->mode_count,0
	))!=0)goto fail_scanout;
	if(edid_size&&(r=vgpu_update_edid(
		output->display.endpoint,edid,edid_size
	))!=0)dev_warn(dev,"VirtIO GPU scanout %u EDID update failed: %s",
		output->scanout_id,strerror(r));
	(void)vgpu_present_start(output);
	dev_info(
		dev,"VirtIO GPU scanout %u: %zux%zu BGRA8888, %zu modes",
		output->scanout_id,output->mode.width,output->mode.height,
		output->mode_count
	);
	output->active=true;
	free(edid);
	return 0;
	fail_scanout:
	output->resource_ready=false;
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
	output->buffer_size=0;
fail_edid:
	free(edid);
	return r;
}

int vgpu_output_stop(virtio_gpu_output*output){
	if(!output)return EINVAL;
	int r=0;
	output->resource_ready=false;
	vgpu_present_stop(output);
	if(output->scanout_enabled&&output->gpu&&output->gpu->vdev)
		if((r=vgpu_set_scanout(output,false))!=0)return r;
	output->active=false;
	if(output->display.registered){
		/* A pinned client keeps the backing allocation alive until reconnect
		 * can retry the teardown. The host scanout is already disabled. */
		r=display_device_unregister(&output->display);
		if(r==EBUSY&&output->display.endpoint){
			/* Revoke routes before retrying a client-busy unregister. */
			(void)display_endpoint_invalidate(output->display.endpoint);
			r=display_device_unregister(&output->display);
		}
		if(r)return r;
	}
	if(output->gpu&&output->gpu->vdev&&output->buffer){
		(void)vgpu_unref_resource(output);
		if(output->compose){
			free(output->compose);
			output->compose=NULL;
		}
		dma_free_coherent(
			output->gpu->vdev->dev,output->buffer_size,
			output->buffer,output->buffer_dma
		);
		output->buffer=NULL,output->buffer_dma=UINT64_MAX;
		output->buffer_size=0;
	}
	output->active=false;
	return 0;
}

void vgpu_output_destroy(virtio_gpu_output*output){
	if(!output)return;
	/* A client may still pin the screen; keep its storage valid and make the
	 * removed transport reject future operations. */
	(void)vgpu_output_stop(output);
	if(output->gpu_retained){
		output->gpu_retained=false;
		vgpu_device_put(output->gpu);
	}
	output->gpu=NULL;
}

static int vgpu_display_probe(device*dev){
	virtio_gpu_output*output=dev?dev->data:NULL;
	if(!output)RET(EINVAL);
	return vgpu_output_start(output,output->pending_width,output->pending_height);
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
	if(unlikely(!gpu||!width||!height||(size_t)width>SIZE_MAX/VGPU_BYTES_PER_PIXEL))
		RET(EINVAL);
	stride=(size_t)width*VGPU_BYTES_PER_PIXEL;
	if(unlikely(!(dev=device_create_by_driver(&vgpu_display_driver.driver))))
		return errno?:ENOMEM;
	if((r=vgpu_output_name(dev))!=0)goto fail;
	output=dev->data;
	output->dev=dev,output->gpu=gpu,output->scanout_id=scanout;
	output->resource_id=scanout+1;
	output->pending_width=width,output->pending_height=height;
	output->buffer_dma=UINT64_MAX;
	output->present_wait=(wait_queue)wait_queue_initiator("virtio-gpu-present");
	output->present_lock=spinlock_initiator;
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
	gpu->outputs[scanout]=dev;
	output->gpu_retained=true;
	vgpu_device_get(gpu);
	/* Dynamic display children are not probed by the transport bus worker. */
	r = driver_call_probe(dev);
	if (r) {
		int cleanup = device_unregister(dev);
		if (cleanup) {
			/* A failed remove keeps the child published for a later retry. */
			gpu->outputs[scanout] = dev;
			return cleanup;
		}
		output->gpu_retained=false;
		vgpu_device_put(gpu);
		gpu->outputs[scanout] = NULL;
		goto fail;
	}
	gpu->output_count++;
	return 0;
	fail:
	vgpu_free_unregistered_device(dev);
	return r;
}
