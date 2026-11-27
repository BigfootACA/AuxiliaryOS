/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO GPIO controller
 */

#define TAG "virtio-gpio"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>

#define VIRTIO_ID_GPIO 41

#define VIRTIO_GPIO_MSG_GET_NAMES     0x0001
#define VIRTIO_GPIO_MSG_GET_DIRECTION 0x0002
#define VIRTIO_GPIO_MSG_SET_DIRECTION 0x0003
#define VIRTIO_GPIO_MSG_GET_VALUE     0x0004
#define VIRTIO_GPIO_MSG_SET_VALUE     0x0005

#define VIRTIO_GPIO_STATUS_OK  0
#define VIRTIO_GPIO_STATUS_ERR 1

#define VIRTIO_GPIO_DIRECTION_NONE 0
#define VIRTIO_GPIO_DIRECTION_OUT  1
#define VIRTIO_GPIO_DIRECTION_IN   2

typedef struct virtio_gpio_config{
	uint16_t ngpio;
	uint8_t padding[2];
	uint32_t gpio_names_size;
}cdecl_attr_packed virtio_gpio_config;

typedef struct virtio_gpio_request{
	uint16_t type;
	uint16_t gpio;
	uint32_t value;
}cdecl_attr_packed virtio_gpio_request;

typedef struct virtio_gpio_response{
	uint8_t status;
	uint8_t value;
}cdecl_attr_packed virtio_gpio_response;

typedef struct virtio_gpio{
	virtio_device*vdev;
	virtio_queue*vq;
	gpio_chip chip;
	mutex request_lock;
	completion complete;
	virtio_gpio_request request;
	virtio_gpio_response response;
	uint32_t used_length;
	bool done;
}virtio_gpio;

static_assert(sizeof(virtio_gpio_config)==8,"VirtIO GPIO config layout mismatch");
static_assert(sizeof(virtio_gpio_request)==8,"VirtIO GPIO request layout mismatch");
static_assert(sizeof(virtio_gpio_response)==2,"VirtIO GPIO response layout mismatch");

static bool vgpio_irq(virtio_queue*vq){
	virtio_gpio*vg=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	void*cookie;
	uint32_t used;
	bool handled=false;
	if(unlikely(!vg))return false;
	while((cookie=virtio_queue_get_buf(vq,&used))!=NULL){
		handled=true;
		if(cookie==vg){
			vg->used_length=used;
			vg->done=true;
			complete(&vg->complete);
		}
	}
	if(virtio_queue_is_broken(vq))complete_all(&vg->complete);
	return handled;
}

static int vgpio_request(
	virtio_gpio*vg,uint16_t type,unsigned offset,uint32_t txvalue,uint8_t*rxvalue
){
	virtio_sg sg[2];
	int r;
	if(unlikely(!vg||offset>=vg->chip.ngpio))return EINVAL;
	if(unlikely((r=mutex_lock(&vg->request_lock))!=0))return r;
	vg->request.type=virtio_cpu_to_le16(type);
	vg->request.gpio=virtio_cpu_to_le16((uint16_t)offset);
	vg->request.value=virtio_cpu_to_le32(txvalue);
	vg->response.status=0xff;
	vg->response.value=0xff;
	vg->used_length=0;
	vg->done=false;
	completion_reinit(&vg->complete);
	sg[0]=(virtio_sg){.addr=&vg->request,.length=sizeof(vg->request)};
	sg[1]=(virtio_sg){
		.addr=&vg->response,
		.length=sizeof(vg->response),
		.device_writes=true,
	};
	if(unlikely((r=virtio_queue_add(vg->vq,sg,ARRAYLEN(sg),vg))!=0))goto done;
	virtio_queue_kick(vg->vq);
	do{
		r=wait_for_completion(&vg->complete);
	}while(r==EINTR);
	if(unlikely(r!=0))goto done;
	if(unlikely(virtio_queue_is_broken(vg->vq))){
		r=EIO;
		goto done;
	}
	if(unlikely(!vg->done||vg->used_length!=sizeof(vg->response))){
		r=EIO;
		goto done;
	}
	if(unlikely(vg->response.status!=VIRTIO_GPIO_STATUS_OK)){
		r=EINVAL;
		goto done;
	}
	if(rxvalue)*rxvalue=vg->response.value;
done:
	mutex_unlock(&vg->request_lock);
	return r;
}

static void vgpio_free(gpio_chip*chip,unsigned offset){
	virtio_gpio*vg=gpiochip_get_data(chip);
	int r=vgpio_request(vg,VIRTIO_GPIO_MSG_SET_DIRECTION,offset,VIRTIO_GPIO_DIRECTION_NONE,NULL);
	if(r)dev_warn(vg?vg->vdev->dev:NULL,"failed to release GPIO %u: %s",offset,strerror(r));
}

static int vgpio_get_direction(gpio_chip*chip,unsigned offset){
	virtio_gpio*vg=gpiochip_get_data(chip);
	uint8_t direction;
	int r=vgpio_request(vg,VIRTIO_GPIO_MSG_GET_DIRECTION,offset,0,&direction);
	if(r)return r;
	switch(direction){
		case VIRTIO_GPIO_DIRECTION_IN:return GPIO_DIRECTION_INPUT;
		case VIRTIO_GPIO_DIRECTION_OUT:return GPIO_DIRECTION_OUTPUT;
		default:return EIO;
	}
}

static int vgpio_direction_input(gpio_chip*chip,unsigned offset){
	return vgpio_request(gpiochip_get_data(chip),VIRTIO_GPIO_MSG_SET_DIRECTION,offset,VIRTIO_GPIO_DIRECTION_IN,NULL);
}

static int vgpio_direction_output(gpio_chip*chip,unsigned offset,bool value){
	virtio_gpio*vg=gpiochip_get_data(chip);
	int r;
	if(unlikely((r=vgpio_request(vg,VIRTIO_GPIO_MSG_SET_VALUE,offset,value?1:0,NULL))!=0))return r;
	return vgpio_request(vg,VIRTIO_GPIO_MSG_SET_DIRECTION,offset,VIRTIO_GPIO_DIRECTION_OUT,NULL);
}

static int vgpio_get(gpio_chip*chip,unsigned offset){
	uint8_t value;
	int r=vgpio_request(gpiochip_get_data(chip),VIRTIO_GPIO_MSG_GET_VALUE,offset,0,&value);
	if(r)return r;
	return value<=1?value:EIO;
}

static int vgpio_set(gpio_chip*chip,unsigned offset,bool value){
	return vgpio_request(gpiochip_get_data(chip),VIRTIO_GPIO_MSG_SET_VALUE,offset,value?1:0,NULL);
}

static const gpio_ops vgpio_ops={
	.free=vgpio_free,
	.get_direction=vgpio_get_direction,
	.direction_input=vgpio_direction_input,
	.direction_output=vgpio_direction_output,
	.get=vgpio_get,
	.set=vgpio_set,
};

static int vgpio_read_config(virtio_device*vdev,virtio_gpio_config*config){
	int r;
	if(unlikely(!vdev->ops->read_config))return ENOTSUP;
	memzero(config,sizeof(*config));
	if(unlikely((r=vdev->ops->read_config(vdev,0,config,sizeof(*config)))!=0))return r;
	config->ngpio=virtio_le16_to_cpu(config->ngpio);
	config->gpio_names_size=virtio_le32_to_cpu(config->gpio_names_size);
	return 0;
}

static int vgpio_probe(virtio_device*vdev){
	virtio_gpio_config config;
	virtio_gpio*vg;
	uint16_t qsize;
	int r;
	if(unlikely(!vdev||!vdev->dev||vdev->device_id!=VIRTIO_ID_GPIO))return EINVAL;
	vg=zalloc(sizeof(*vg));
	if(unlikely(!vg))return ENOMEM;
	vg->vdev=vdev;
	vdev->driver_data=vg;
	if(unlikely((r=virtio_negotiate_features(vdev,0))!=0))goto fail;
	if(unlikely((r=vgpio_read_config(vdev,&config))!=0))goto fail;
	if(unlikely(!config.ngpio)){
		r=EINVAL;
		goto fail;
	}
	qsize=vdev->ops->get_queue_size(vdev,0);
	if(unlikely(qsize<2)){
		r=ENOSPC;
		goto fail;
	}
	vg->vq=virtio_queue_create(vdev,0,qsize);
	if(unlikely(!vg->vq)){
		r=errno?:ENOMEM;
		goto fail;
	}
	mutex_init(&vg->request_lock,"virtio-gpio-request");
	completion_init(&vg->complete,"virtio-gpio");
	virtio_queue_set_callback(vg->vq,vgpio_irq);
	vg->chip.label=vdev->dev->id[0]?vdev->dev->id:"virtio-gpio";
	vg->chip.dev=vdev->dev;
	vg->chip.ops=&vgpio_ops;
	vg->chip.driver_data=vg;
	vg->chip.ngpio=config.ngpio;
	vg->chip.base=-1;
	if(unlikely((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0))goto fail_queue;
	if(unlikely((r=gpiochip_add(&vg->chip))!=0))goto fail_queue;
	dev_info(vdev->dev,"registered VirtIO GPIO controller with %u lines",vg->chip.ngpio);
	return 0;
fail_queue:
	if(vg->chip.registered)gpiochip_remove(&vg->chip);
	virtio_reset_device(vdev);
	virtio_queue_delete(vg->vq);
	vg->vq=NULL;
fail:
	vdev->driver_data=NULL;
	free(vg);
	return r;
}

static void vgpio_remove(virtio_device*vdev){
	virtio_gpio*vg=vdev?vdev->driver_data:NULL;
	int r;
	if(!vg)return;
	if(vg->chip.registered&&(r=gpiochip_remove(&vg->chip))!=0){
		dev_warn(vdev->dev,"failed to remove VirtIO GPIO controller: %s",strerror(r));
		return;
	}
	if(vg->vq)virtio_queue_delete(vg->vq);
	vdev->driver_data=NULL;
	free(vg);
}

static const virtio_device_id vgpio_ids[]={
	{VIRTIO_ID_GPIO,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver vgpio_driver={
	.name="virtio-gpio",
	.ids=vgpio_ids,
	.probe=vgpio_probe,
	.remove=vgpio_remove,
};

static void vgpio_register(void){
	int r=virtio_register_driver(&vgpio_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-gpio: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vgpio_register);
