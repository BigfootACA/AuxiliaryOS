/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synthetic VirtIO I2C, SPI and GPIO tests
 */

#define TAG "virtio-aux-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/log.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/memory.h>
#include<kernel/connections/i2c.h>
#include<kernel/connections/spi.h>
#include<kernel/connections/gpio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>
#include<kernel/virtio/virtio-aux.h>
#include"virtio-aux-selftest-private.h"

size_t aux_passed,aux_failed;

void aux_check(bool ok,const char*what){
	if(ok){
		aux_passed++;
		log_debug("pass: %s",what);
	}else{
		aux_failed++;
		log_error("FAIL: %s",what);
	}
}

static uint8_t aux_get_status(virtio_device*vdev){
	return ((struct aux_test_transport*)vdev)->status;
}

static void aux_set_status(virtio_device*vdev,uint8_t status){
	((struct aux_test_transport*)vdev)->status=status;
}

static uint64_t aux_get_features(virtio_device*vdev){
	return ((struct aux_test_transport*)vdev)->features;
}

static int aux_set_features(virtio_device*vdev,uint64_t features){
	((struct aux_test_transport*)vdev)->driver_features=features;
	return 0;
}

static uint16_t aux_get_queue_size(virtio_device*vdev,uint16_t index){
	return index?0:((struct aux_test_transport*)vdev)->qsize;
}

static int aux_setup_queue(
	virtio_device*vdev,uint16_t index,uint16_t size,dma_addr_t desc,dma_addr_t avail,dma_addr_t used
){
	struct aux_test_transport*t=(struct aux_test_transport*)vdev;
	uintn_t desc_virt,avail_virt,used_virt;
	if(unlikely(index||!size||size>t->qsize))return EINVAL;
	desc_virt=mm_phys_to_virt((uintn_t)desc);
	avail_virt=mm_phys_to_virt((uintn_t)avail);
	used_virt=mm_phys_to_virt((uintn_t)used);
	if(unlikely(desc_virt==UINTN_MAX||avail_virt==UINTN_MAX||used_virt==UINTN_MAX))return EFAULT;
	t->desc=(void*)desc_virt;
	t->avail=(void*)avail_virt;
	t->used=(void*)used_virt;
	t->seen_avail=t->used_idx=0;
	t->queue_ready=true;
	return 0;
}

static void aux_del_queue(virtio_device*vdev,uint16_t index){
	struct aux_test_transport*t=(struct aux_test_transport*)vdev;
	(void)index;
	cancel_work_sync(&t->irq_work);
	t->queue_ready=false;
	t->desc=NULL,t->avail=NULL,t->used=NULL;
}

static void aux_reset(virtio_device*vdev){
	((struct aux_test_transport*)vdev)->status=0;
}

static int aux_read_config(virtio_device*vdev,size_t off,void*buf,size_t len){
	struct aux_test_transport*t=(struct aux_test_transport*)vdev;
	if(unlikely(!buf||off>t->config_size||len>t->config_size-off))return ERANGE;
	memcpy(buf,t->config+off,len);
	return 0;
}

static bool aux_load_chain(
	struct aux_test_transport*t,uint16_t head,struct aux_test_chain*chain
){
	uint16_t id=head;
	memzero(chain,sizeof(*chain));
	for(;;){
		struct virtio_vring_desc*desc;
		uintn_t ptr;
		if(unlikely(id>=t->qsize||chain->count>=ARRAYLEN(chain->ptr)))return false;
		desc=&t->desc[id];
		ptr=mm_phys_to_virt((uintn_t)virtio_le64_to_cpu(desc->addr));
		if(unlikely(ptr==UINTN_MAX||!ptr))return false;
		chain->ptr[chain->count]=(void*)ptr;
		chain->len[chain->count]=virtio_le32_to_cpu(desc->len);
		chain->flags[chain->count]=virtio_le16_to_cpu(desc->flags);
		chain->count++;
		if(!(virtio_le16_to_cpu(desc->flags)&VIRTIO_DESC_F_NEXT))break;
		id=virtio_le16_to_cpu(desc->next);
	}
	return true;
}

static void aux_device_write(void*buf,size_t len){
	if(!buf||!len)return;
	cache_wb_data(buf,len);
}

static uint32_t aux_process_i2c(
	struct aux_test_transport*t,struct aux_test_chain*chain
){
	test_i2c_header*header;
	uint8_t*status;
	uint32_t flags,used=1;
	if(unlikely(chain->count<2||chain->count>3||chain->len[0]!=sizeof(*header)||chain->len[chain->count-1]!=1))goto invalid;
	header=chain->ptr[0];
	status=chain->ptr[chain->count-1];
	flags=virtio_le32_to_cpu(header->flags);
	if(t->requests<ARRAYLEN(t->i2c_addr)){
		t->i2c_addr[t->requests]=virtio_le16_to_cpu(header->addr);
		t->i2c_flags[t->requests]=flags;
	}
	if(chain->count==3&&(flags&TEST_I2C_M_RD)){
		uint8_t*data=chain->ptr[1];
		for(uint32_t i=0;i<chain->len[1];i++)data[i]=(uint8_t)(0xa0U+i);
		if(t->i2c_reply_pec&&chain->len[1]==2)
			data[1]=TEST_I2C_READ_PEC^(t->i2c_bad_pec?1:0);
		aux_device_write(data,chain->len[1]);
		used+=chain->len[1];
	}else if(chain->count==3){
		if(unlikely(chain->len[1]>sizeof(t->i2c_last_write)))goto invalid;
		t->i2c_last_write_len=chain->len[1];
		memcpy(t->i2c_last_write,chain->ptr[1],chain->len[1]);
	}
	*status=t->i2c_fail_at==(int)t->requests?1:0;
	aux_device_write(status,1);
	t->requests++;
	return used;
invalid:
	t->backend_error=true;
	return 0;
}

static uint32_t aux_process_spi(
	struct aux_test_transport*t,struct aux_test_chain*chain
){
	test_spi_header*header;
	uint8_t*result,*tx=NULL,*rx=NULL;
	uint32_t txlen=0,rxlen=0,used=1;
	if(unlikely(chain->count<2||chain->count>4||chain->len[0]!=sizeof(*header)||chain->len[chain->count-1]!=1))goto invalid;
	header=chain->ptr[0];
	result=chain->ptr[chain->count-1];
	for(unsigned i=1;i+1<chain->count;i++){
		if(chain->flags[i]&VIRTIO_DESC_F_WRITE)rx=chain->ptr[i],rxlen=chain->len[i];
		else tx=chain->ptr[i],txlen=chain->len[i];
	}
	if(rx){
		if(tx)memcpy(rx,tx,MIN(txlen,rxlen));
		else memset(rx,0x5a,rxlen);
		aux_device_write(rx,rxlen);
		used+=rxlen;
	}
	memcpy(&t->spi_header,header,sizeof(*header));
	*result=0;
	aux_device_write(result,1);
	t->requests++;
	return used;
invalid:
	t->backend_error=true;
	return 0;
}

static uint32_t aux_process_gpio(
	struct aux_test_transport*t,struct aux_test_chain*chain
){
	test_gpio_request*request;
	uint8_t*response;
	uint16_t type,gpio;
	uint32_t value;
	if(unlikely(chain->count!=2||chain->len[0]!=sizeof(*request)||chain->len[1]!=2))goto invalid;
	request=chain->ptr[0];
	response=chain->ptr[1];
	type=virtio_le16_to_cpu(request->type);
	gpio=virtio_le16_to_cpu(request->gpio);
	value=virtio_le32_to_cpu(request->value);
	response[0]=0,response[1]=0;
	if(gpio>=ARRAYLEN(t->gpio_value))response[0]=1;
	else switch(type){
		case TEST_GPIO_GET_DIRECTION:response[1]=t->gpio_direction[gpio];break;
		case TEST_GPIO_SET_DIRECTION:t->gpio_direction[gpio]=(uint8_t)value;break;
		case TEST_GPIO_GET_VALUE:response[1]=t->gpio_value[gpio];break;
		case TEST_GPIO_SET_VALUE:t->gpio_value[gpio]=value?1:0;break;
		default:response[0]=1;break;
	}
	aux_device_write(response,2);
	t->requests++;
	return 2;
invalid:
	t->backend_error=true;
	return 0;
}

static void aux_interrupt(work_struct*work){
	container_val(t,work,struct aux_test_transport,irq_work);
	virtio_interrupt_queues(&t->vdev);
}

static void aux_notify_queue(virtio_device*vdev,uint16_t index){
	struct aux_test_transport*t=(struct aux_test_transport*)vdev;
	uint16_t avail;
	(void)index;
	if(unlikely(!t->queue_ready||!t->vdev.queues))return;
	avail=virtio_le16_to_cpu(t->avail->idx);
	while(t->seen_avail!=avail){
		struct aux_test_chain chain;
		uint16_t head=virtio_le16_to_cpu(t->avail->ring[t->seen_avail%t->qsize]);
		uint32_t used=0;
		if(t->kind==AUX_TEST_I2C&&t->i2c_hold_after_first&&t->requests){
			t->i2c_held=avail-t->seen_avail;
			break;
		}
		if(aux_load_chain(t,head,&chain))switch(t->kind){
			case AUX_TEST_I2C:used=aux_process_i2c(t,&chain);break;
			case AUX_TEST_SPI:used=aux_process_spi(t,&chain);break;
			case AUX_TEST_GPIO:used=aux_process_gpio(t,&chain);break;
		}
		else t->backend_error=true;
		t->used->ring[t->used_idx%t->qsize].id=virtio_cpu_to_le32(head);
		t->used->ring[t->used_idx%t->qsize].len=virtio_cpu_to_le32(used);
		t->used_idx++;
		t->used->idx=virtio_cpu_to_le16(t->used_idx);
		t->seen_avail++;
	}
	aux_device_write(t->used,sizeof(*t->used)+t->qsize*sizeof(struct virtio_vring_used_elem));
	if(t->i2c_sync_irq)virtio_interrupt_queues(&t->vdev);
	else queue_work(system_wq,&t->irq_work);
}

static const virtio_transport_ops aux_ops={
	.get_status=aux_get_status,
	.set_status=aux_set_status,
	.get_features=aux_get_features,
	.set_features=aux_set_features,
	.get_queue_size=aux_get_queue_size,
	.setup_queue=aux_setup_queue,
	.del_queue=aux_del_queue,
	.notify_queue=aux_notify_queue,
	.reset=aux_reset,
	.read_config=aux_read_config,
};

void aux_init(
	struct aux_test_transport*t,enum aux_test_kind kind,uint32_t device_id,const char*name
){
	memzero(t,sizeof(*t));
	INIT_WORK(&t->irq_work,aux_interrupt);
	t->i2c_fail_at=-1;
	t->kind=kind;
	t->features=BIT(VIRTIO_F_VERSION_1);
	t->qsize=16;
	strlcpy(t->dev.id,name,sizeof(t->dev.id));
	t->dev.status=DEVICE_STARTED;
	t->vdev.dev=&t->dev;
	t->vdev.ops=&aux_ops;
	t->vdev.device_id=device_id;
	t->vdev.vendor_id=0x1af4;
}
