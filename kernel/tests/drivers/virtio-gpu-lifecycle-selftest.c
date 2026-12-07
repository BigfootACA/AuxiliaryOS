/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "vgpu-lifecycle-test"
#include"../../drivers/interaction/display/virtio-gpu-private.h"
#include<kernel/virtio/virtio-internal.h>
#include<kernel/mm/memory.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/task/task-api.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<platform.h>

typedef struct gpu_transport{
	virtio_device vdev;
	struct virtio_vring_desc*desc;
	struct virtio_vring_avail*avail;
	struct virtio_vring_used*used;
	uint16_t consumed;
	uint8_t status;
	uint32_t scanouts;
	bool fail_queue,no_display;
	bool inject_child;
	device*child;
}gpu_transport;

static driver vgpu_test_child_driver={
	.id="vgpu-test-child",
	.name="VirtIO GPU lifecycle test child",
	.type=DRIVER_GENERIC,
};

static unsigned passed,failed;
static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
}
static uint8_t get_status(virtio_device*vdev){return ((gpu_transport*)vdev)->status;}
static void set_status(virtio_device*vdev,uint8_t status){((gpu_transport*)vdev)->status=status;}
static uint64_t get_features(virtio_device*vdev){(void)vdev;return BIT(VIRTIO_F_VERSION_1);}
static int set_features(virtio_device*vdev,uint64_t features){(void)vdev,(void)features;return 0;}
static uint16_t get_queue_size(virtio_device*vdev,uint16_t index){
	(void)index;
	return ((gpu_transport*)vdev)->fail_queue?0:16;
}
static int setup_queue(virtio_device*vdev,uint16_t index,uint16_t size,dma_addr_t desc,dma_addr_t avail,dma_addr_t used){
	gpu_transport*t=(gpu_transport*)vdev;
	(void)size;
	if(index==0){
		t->desc=(void*)mm_phys_to_virt(desc);
		t->avail=(void*)mm_phys_to_virt(avail);
		t->used=(void*)mm_phys_to_virt(used);
		t->consumed=0;
	}
	return 0;
}
static void del_queue(virtio_device*vdev,uint16_t index){
	gpu_transport*t=(gpu_transport*)vdev;
	if(index==0)t->desc=NULL,t->avail=NULL,t->used=NULL;
}
static void notify_queue(virtio_device*vdev,uint16_t index){
	gpu_transport*t=(gpu_transport*)vdev;
	if(index||!t->avail)return;
	while(t->consumed!=virtio_le16_to_cpu(t->avail->idx)){
		uint16_t head=virtio_le16_to_cpu(t->avail->ring[t->consumed%16]),current=head;
		virtio_gpu_ctrl_hdr*command=(void*)mm_phys_to_virt(virtio_le64_to_cpu(t->desc[head].addr));
		uint32_t type=virtio_le32_to_cpu(command->type),length=0;
		for(unsigned n=0;n<16;n++){
			struct virtio_vring_desc*d=&t->desc[current];
			uint16_t flags=virtio_le16_to_cpu(d->flags);
			if(flags&VIRTIO_DESC_F_WRITE){
				virtio_gpu_ctrl_hdr*response=(void*)mm_phys_to_virt(virtio_le64_to_cpu(d->addr));
				length=virtio_le32_to_cpu(d->len);
				memzero(response,length);
				response->type=virtio_cpu_to_le32(type==VIRTIO_GPU_CMD_GET_DISPLAY_INFO?
					VIRTIO_GPU_RESP_OK_DISPLAY_INFO:VIRTIO_GPU_RESP_OK_NODATA);
				if(t->inject_child&&type==VIRTIO_GPU_CMD_RESOURCE_CREATE_2D&&!t->child){
					virtio_gpu_device*gpu=vdev->driver_data;
					device*output=gpu&&gpu->outputs[0]?gpu->outputs[0]:NULL;
					if(output&&(t->child=device_create_by_driver(&vgpu_test_child_driver))){
						strlcpy(t->child->id,"vgpu-test-child",sizeof(t->child->id));
						if(!device_register(output,t->child))t->inject_child=false;
						else free(t->child),t->child=NULL;
					}
					response->type=virtio_cpu_to_le32(VIRTIO_GPU_RESP_ERR_UNSPEC);
				}
				if(type==VIRTIO_GPU_CMD_GET_DISPLAY_INFO&&!t->no_display){
					virtio_gpu_resp_display_info*info=(void*)response;
					for(uint32_t scanout=0;scanout<t->scanouts;scanout++){
						info->pmodes[scanout].enabled=virtio_cpu_to_le32(1);
						info->pmodes[scanout].r.width=virtio_cpu_to_le32(64+scanout);
						info->pmodes[scanout].r.height=virtio_cpu_to_le32(64+scanout);
					}
				}
			}
			if(!(flags&VIRTIO_DESC_F_NEXT))break;
			current=virtio_le16_to_cpu(d->next);
		}
		unsigned used=virtio_le16_to_cpu(t->used->idx);
		t->used->ring[used%16].id=virtio_cpu_to_le32(head);
		t->used->ring[used%16].len=virtio_cpu_to_le32(length);
		mem_barrier();
		t->used->idx=virtio_cpu_to_le16(used+1);
		t->consumed++;
	}
}
static void reset(virtio_device*vdev){((gpu_transport*)vdev)->status=0;}
static int read_config(virtio_device*vdev,size_t offset,void*data,size_t length){
	(void)vdev;
	if(offset!=offsetof(virtio_gpu_config,num_scanouts)||length!=4)return EINVAL;
	*(uint32_t*)data=virtio_cpu_to_le32(((gpu_transport*)vdev)->scanouts);
	return 0;
}
static const virtio_transport_ops transport_ops={
	.get_status=get_status,.set_status=set_status,.get_features=get_features,.set_features=set_features,
	.get_queue_size=get_queue_size,.setup_queue=setup_queue,.del_queue=del_queue,
	.notify_queue=notify_queue,.reset=reset,.read_config=read_config,
};
static void init_transport(gpu_transport*t){
	memzero(t,sizeof(*t));
	t->vdev.ops=&transport_ops;t->vdev.device_id=VIRTIO_ID_GPU;
	t->vdev.vendor_id=0xfeed;t->scanouts=1;
}
static bool wait_responses(size_t count){
	selftest_wait_while_state(vgpu_live_command_responses()!=count,
		"live_responses=%zu expected=%zu",vgpu_live_command_responses(),count){
		task_yield();
	}
	return true;
}

static bool wait_outputs_ready(virtio_gpu_device *gpu, size_t count)
{
	selftest_wait_while_state(!gpu || gpu->output_count < count ||
		!gpu->outputs[0] || !gpu->outputs[1] ||
		!((virtio_gpu_output *)gpu->outputs[0]->data)->display.endpoint ||
		!((virtio_gpu_output *)gpu->outputs[1]->data)->display.endpoint,
		"outputs=%zu expected=%zu", gpu ? gpu->output_count : 0, count) {
		task_yield();
	}
	return true;
}
static int dependent_prepare(device_handoff_participant*p,void**prepared){(void)p;*prepared=NULL;return 0;}
static int dependent_step(device_handoff_participant*p,void*prepared){(void)p,(void)prepared;return 0;}
static void dependent_release(device_handoff_participant*p,void*prepared){(void)p,(void)prepared;}
static const device_handoff_ops dependent_ops={
	.prepare=dependent_prepare,.drain=dependent_step,.stop=dependent_step,
	.rollback=dependent_release,.release=dependent_release,
};

static int vgpu_lifecycle_selftest(void){
	gpu_transport t;
	size_t baseline=vgpu_live_command_responses();
	int r;
	passed=failed=0;
	init_transport(&t);t.fail_queue=true;
	r=virtio_register_device(&t.vdev);
	check(r==ENOSPC&&!t.vdev.driver_data&&!t.vdev.queues&&vgpu_live_command_responses()==baseline,
		"probe queue failure releases the persistent response and driver state");
	if(!r)(void)virtio_unregister_device(&t.vdev);
	init_transport(&t);t.no_display=true;
	r=virtio_register_device(&t.vdev);
	check(r==ENODEV&&!t.vdev.driver_data&&!t.vdev.queues&&vgpu_live_command_responses()==baseline,
		"probe failure after a real display-info command releases all command storage");
	if(!r)(void)virtio_unregister_device(&t.vdev);
	for(unsigned iteration=0;iteration<3;iteration++){
		init_transport(&t);
		r=virtio_register_device(&t.vdev);
		check(!r&&t.vdev.driver_data&&vgpu_live_command_responses()==baseline+1,
			"real virtio-gpu probe allocates exactly one persistent response");
		if(r)break;
		r=virtio_unregister_device(&t.vdev);
		check(!r&&!t.vdev.driver_data&&!t.vdev.queues&&vgpu_live_command_responses()==baseline,
			"repeated remove releases the response together with the GPU");
	}
	init_transport(&t);t.inject_child=true;
	r=virtio_register_device(&t.vdev);
	check(r==ENODEV&&!t.vdev.driver_data&&!t.vdev.queues&&
		vgpu_live_command_responses()==baseline+1,
		"a retained child keeps its GPU parent alive after probe failure");
	if(t.child&&t.child->parent){
		device*output=t.child->parent;
		virtio_gpu_output*child=output->data;
		virtio_gpu_device*gpu=child?child->gpu:NULL;
		(void)device_unregister(t.child);
		device_mem_free_all(t.child);
		free(t.child->data);
		free(t.child);
		t.child=NULL;
		if(gpu&&vgpu_live_command_responses()==baseline+1)vgpu_output_destroy(child);
		(void)device_unregister(output);
		device_mem_free_all(output);
		free(output->data);
		free(output);
		check(wait_responses(baseline),"the retained child's release frees the GPU storage");
	}
	init_transport(&t);t.scanouts=2;
	r=virtio_register_device(&t.vdev);
	check(!r&&t.vdev.driver_data&&((virtio_gpu_device*)t.vdev.driver_data)->output_count==2,
		"probe two independent VirtIO GPU scanouts");
	if(!r){
		virtio_gpu_device*gpu=t.vdev.driver_data;
		(void)wait_outputs_ready(gpu, 2);
		virtio_gpu_output*first=gpu->outputs[0]?gpu->outputs[0]->data:NULL;
		virtio_gpu_output*second=gpu->outputs[1]?gpu->outputs[1]->data:NULL;
		display_record first_record={0},second_record={0};
		check(first&&second&&display_endpoint_record_get(first->display.endpoint,&first_record)==0&&
			display_endpoint_record_get(second->display.endpoint,&second_record)==0&&
			first_record.attachment&&second_record.attachment&&
			first_record.attachment!=second_record.attachment&&
			first_record.scanout==DISPLAY_ENDPOINT_SCANOUT_INDEPENDENT&&
			second_record.scanout==DISPLAY_ENDPOINT_SCANOUT_INDEPENDENT&&
			!strncmp(first_record.connector_key,"virtio:",7)&&
			!strncmp(second_record.connector_key,"virtio:",7)&&
			strstr(first_record.connector_key,"#scanout=0")&&
			strstr(second_record.connector_key,"#scanout=1")&&
			strcmp(first_record.connector_key,second_record.connector_key),
			"VirtIO scanouts publish distinct connector keys and attachment generations");
		(void)virtio_unregister_device(&t.vdev);
		check(!t.vdev.driver_data&&vgpu_live_command_responses()==baseline,
			"removing independent VirtIO scanouts releases both endpoint lifetimes");
	}
	init_transport(&t);
	r=virtio_register_device(&t.vdev);
	check(!r&&t.vdev.driver_data,"probe the handoff-busy removal fixture");
	if(!r){
		virtio_gpu_device*gpu=t.vdev.driver_data;
		device_handoff_participant*suppliers[]={&gpu->handoff};
		device_handoff_participant dependent={.name="vgpu-test-dependent",.ops=&dependent_ops,
			.suppliers=suppliers,.supplier_count=1};
		r=device_handoff_register(&dependent);
		check(!r,"a registered dependent pins the GPU handoff lifetime");
		(void)virtio_unregister_device(&t.vdev);
		check(!t.vdev.driver_data&&vgpu_live_command_responses()==baseline+1,
			"busy handoff retains response storage until its participant can retire");
		if(!r)(void)device_handoff_unregister(&dependent);
		check(wait_responses(baseline),"deferred handoff removal eventually frees the GPU response");
	}
	log_info("VirtIO GPU lifecycle self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(vgpu_lifecycle,"virtio-gpu-lifecycle","VirtIO GPU probe/remove response lifetime",
	vgpu_lifecycle_selftest,SELFTEST_DEFAULT);
