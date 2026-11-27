/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO SPI controller
 */

#define TAG "virtio-spi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/connections/spi.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>

#define VIRTIO_ID_SPI 45

#define VIRTIO_SPI_CPHA          BIT(0)
#define VIRTIO_SPI_CPOL          BIT(1)
#define VIRTIO_SPI_CS_HIGH       BIT(2)
#define VIRTIO_SPI_LSB_FIRST     BIT(3)
#define VIRTIO_SPI_LOOP          BIT(4)

#define VIRTIO_SPI_BUS_DUAL  BIT(0)
#define VIRTIO_SPI_BUS_QUAD  BIT(1)
#define VIRTIO_SPI_BUS_OCTAL BIT(2)

#define VIRTIO_SPI_CPHA_0    BIT(0)
#define VIRTIO_SPI_CPHA_1    BIT(1)
#define VIRTIO_SPI_CPOL_0    BIT(2)
#define VIRTIO_SPI_CPOL_1    BIT(3)
#define VIRTIO_SPI_CS_HIGH_F BIT(4)
#define VIRTIO_SPI_LSB_F     BIT(5)
#define VIRTIO_SPI_LOOP_F    BIT(6)

#define VIRTIO_SPI_TRANS_OK  0
#define VIRTIO_SPI_PARAM_ERR 1
#define VIRTIO_SPI_TRANS_ERR 2

typedef struct virtio_spi_config{
	uint8_t cs_max_number;
	uint8_t cs_change_supported;
	uint8_t tx_nbits_supported;
	uint8_t rx_nbits_supported;
	uint32_t bits_per_word_mask;
	uint32_t mode_func_supported;
	uint32_t max_freq_hz;
	uint32_t max_word_delay_ns;
	uint32_t max_cs_setup_ns;
	uint32_t max_cs_hold_ns;
	uint32_t max_cs_inactive_ns;
}cdecl_attr_packed virtio_spi_config;

typedef struct virtio_spi_transfer_head{
	uint8_t chip_select_id;
	uint8_t bits_per_word;
	uint8_t cs_change;
	uint8_t tx_nbits;
	uint8_t rx_nbits;
	uint8_t reserved[3];
	uint32_t mode;
	uint32_t freq;
	uint32_t word_delay_ns;
	uint32_t cs_setup_ns;
	uint32_t cs_delay_hold_ns;
	uint32_t cs_change_delay_inactive_ns;
}cdecl_attr_packed virtio_spi_transfer_head;

typedef struct virtio_spi_transfer_result{
	uint8_t result;
}cdecl_attr_packed virtio_spi_transfer_result;

typedef struct virtio_spi_req{
	virtio_spi_transfer_head head;
	virtio_spi_transfer_result result;
	completion complete;
	uint32_t used_length;
	bool done;
}virtio_spi_req;

typedef struct virtio_spi{
	virtio_device*vdev;
	virtio_queue*vq;
	spi_controller controller;
	virtio_spi_req*active;
	uint32_t mode_func_supported;
	uint32_t max_cs_hold_ns;
	bool cs_change_supported;
}virtio_spi;

static_assert(sizeof(virtio_spi_config)==32,"VirtIO SPI config layout mismatch");
static_assert(sizeof(virtio_spi_transfer_head)==32,"VirtIO SPI request layout mismatch");
static_assert(sizeof(virtio_spi_transfer_result)==1,"VirtIO SPI result layout mismatch");
static_assert(VIRTIO_SPI_CPHA==SPI_CPHA,"VirtIO SPI CPHA bit mismatch");
static_assert(VIRTIO_SPI_CPOL==SPI_CPOL,"VirtIO SPI CPOL bit mismatch");
static_assert(VIRTIO_SPI_CS_HIGH==SPI_CS_HIGH,"VirtIO SPI CS_HIGH bit mismatch");
static_assert(VIRTIO_SPI_LSB_FIRST==SPI_LSB_FIRST,"VirtIO SPI LSB_FIRST bit mismatch");

static bool vspi_irq(virtio_queue*vq){
	virtio_spi*vs=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	virtio_spi_req*req;
	uint32_t used;
	bool handled=false;
	while((req=virtio_queue_get_buf(vq,&used))!=NULL){
		handled=true;
		req->used_length=used;
		req->done=true;
		complete(&req->complete);
	}
	if(virtio_queue_is_broken(vq)&&vs&&vs->active)complete_all(&vs->active->complete);
	return handled;
}

static int vspi_setup(spi_device*spi){
	virtio_spi*vs=spi&&spi->controller?spi->controller->data:NULL;
	uint32_t mode;
	if(unlikely(!vs))return EINVAL;
	mode=vs->mode_func_supported;
	if(unlikely((spi->mode&SPI_CPHA)&&!(mode&VIRTIO_SPI_CPHA_1)))return ENOTSUP;
	if(unlikely(!(spi->mode&SPI_CPHA)&&!(mode&VIRTIO_SPI_CPHA_0)))return ENOTSUP;
	if(unlikely((spi->mode&SPI_CPOL)&&!(mode&VIRTIO_SPI_CPOL_1)))return ENOTSUP;
	if(unlikely(!(spi->mode&SPI_CPOL)&&!(mode&VIRTIO_SPI_CPOL_0)))return ENOTSUP;
	return 0;
}

static uint32_t vspi_mode(uint32_t mode){
	uint32_t ret=mode&(VIRTIO_SPI_CPHA|VIRTIO_SPI_CPOL|
		VIRTIO_SPI_CS_HIGH|VIRTIO_SPI_LSB_FIRST);
	if(mode&SPI_LOOP)ret|=VIRTIO_SPI_LOOP;
	return ret;
}

static uint8_t vspi_width(uint8_t width){
	return width?:SPI_NBITS_SINGLE;
}

static int vspi_result(const virtio_spi_req*req){
	if(unlikely(!req->done||req->used_length<sizeof(req->result)))return EIO;
	switch(req->result.result){
		case VIRTIO_SPI_TRANS_OK:return 0;
		case VIRTIO_SPI_PARAM_ERR:return EINVAL;
		case VIRTIO_SPI_TRANS_ERR:return EIO;
		default:return EIO;
	}
}

static int vspi_transfer_one(spi_controller*controller,spi_device*spi,spi_transfer*transfer){
	virtio_spi*vs=controller?controller->data:NULL;
	virtio_spi_req req;
	virtio_sg sg[4];
	size_t count=0;
	uint64_t delay_ns;
	int r;
	if(unlikely(!vs||!spi||!transfer))return EINVAL;
	if(unlikely(transfer->cs_change&&!vs->cs_change_supported))return ENOTSUP;
	memzero(&req,sizeof(req));
	completion_init(&req.complete,"virtio-spi");
	req.result.result=0xff;
	req.head.chip_select_id=(uint8_t)spi->chip_select;
	req.head.bits_per_word=transfer->bits_per_word?:spi->bits_per_word;
	req.head.cs_change=transfer->cs_change?1:0;
	req.head.tx_nbits=transfer->tx_buf?vspi_width(transfer->tx_nbits):0;
	req.head.rx_nbits=transfer->rx_buf?vspi_width(transfer->rx_nbits):0;
	req.head.mode=virtio_cpu_to_le32(vspi_mode(spi->mode));
	req.head.freq=virtio_cpu_to_le32(transfer->speed_hz?:spi->max_speed_hz);
	delay_ns=(uint64_t)transfer->delay_usecs*1000U;
	if(unlikely(delay_ns>UINT32_MAX))return ERANGE;
	if(unlikely(delay_ns&&(!vs->max_cs_hold_ns||delay_ns>vs->max_cs_hold_ns)))
		return ENOTSUP;
	req.head.cs_delay_hold_ns=virtio_cpu_to_le32((uint32_t)delay_ns);
	sg[count++]=(virtio_sg){.addr=&req.head,.length=sizeof(req.head)};
	if(transfer->len&&transfer->tx_buf)sg[count++]=(virtio_sg){
		.addr=(void*)transfer->tx_buf,
		.length=transfer->len,
	};
	if(transfer->len&&transfer->rx_buf)sg[count++]=(virtio_sg){
		.addr=transfer->rx_buf,
		.length=transfer->len,
		.device_writes=true,
	};
	sg[count++]=(virtio_sg){
		.addr=&req.result,
		.length=sizeof(req.result),
		.device_writes=true,
	};
	if(unlikely((r=virtio_queue_add(vs->vq,sg,count,&req))!=0))return r;
	vs->active=&req;
	virtio_queue_kick(vs->vq);
	do{
		r=wait_for_completion(&req.complete);
	}while(r==EINTR);
	vs->active=NULL;
	if(unlikely(r!=0))return r;
	return vspi_result(&req);
}

static const spi_controller_ops vspi_controller_ops={
	.setup=vspi_setup,
	.transfer_one=vspi_transfer_one,
};

spi_controller*virtio_spi_get_controller(virtio_device*vdev){
	virtio_spi*vs=vdev?vdev->driver_data:NULL;
	if(!vs||vs->vdev!=vdev||vdev->device_id!=VIRTIO_ID_SPI)return NULL;
	return &vs->controller;
}

static int vspi_read_config(virtio_device*vdev,virtio_spi_config*config){
	int r;
	if(unlikely(!vdev->ops->read_config))return ENOTSUP;
	memzero(config,sizeof(*config));
	if(unlikely((r=vdev->ops->read_config(vdev,0,config,sizeof(*config)))!=0))return r;
	config->bits_per_word_mask=virtio_le32_to_cpu(config->bits_per_word_mask);
	config->mode_func_supported=virtio_le32_to_cpu(config->mode_func_supported);
	config->max_freq_hz=virtio_le32_to_cpu(config->max_freq_hz);
	config->max_word_delay_ns=virtio_le32_to_cpu(config->max_word_delay_ns);
	config->max_cs_setup_ns=virtio_le32_to_cpu(config->max_cs_setup_ns);
	config->max_cs_hold_ns=virtio_le32_to_cpu(config->max_cs_hold_ns);
	config->max_cs_inactive_ns=virtio_le32_to_cpu(config->max_cs_inactive_ns);
	return 0;
}

static uint32_t vspi_mode_bits(const virtio_spi_config*config){
	uint32_t bits=0,mode=config->mode_func_supported;
	if(mode&VIRTIO_SPI_CPHA_1)bits|=SPI_CPHA;
	if(mode&VIRTIO_SPI_CPOL_1)bits|=SPI_CPOL;
	if(mode&VIRTIO_SPI_CS_HIGH_F)bits|=SPI_CS_HIGH;
	if(mode&VIRTIO_SPI_LSB_F)bits|=SPI_LSB_FIRST;
	if(mode&VIRTIO_SPI_LOOP_F)bits|=SPI_LOOP;
	if(config->tx_nbits_supported&VIRTIO_SPI_BUS_DUAL)bits|=SPI_TX_DUAL;
	if(config->tx_nbits_supported&VIRTIO_SPI_BUS_QUAD)bits|=SPI_TX_QUAD;
	if(config->tx_nbits_supported&VIRTIO_SPI_BUS_OCTAL)bits|=SPI_TX_OCTAL;
	if(config->rx_nbits_supported&VIRTIO_SPI_BUS_DUAL)bits|=SPI_RX_DUAL;
	if(config->rx_nbits_supported&VIRTIO_SPI_BUS_QUAD)bits|=SPI_RX_QUAD;
	if(config->rx_nbits_supported&VIRTIO_SPI_BUS_OCTAL)bits|=SPI_RX_OCTAL;
	return bits;
}

static int vspi_probe(virtio_device*vdev){
	virtio_spi_config config;
	virtio_spi*vs;
	uint16_t qsize;
	bool valid_modes;
	int r;
	if(unlikely(!vdev||!vdev->dev||vdev->device_id!=VIRTIO_ID_SPI))return EINVAL;
	vs=zalloc(sizeof(*vs));
	if(unlikely(!vs))return ENOMEM;
	vs->vdev=vdev;
	vdev->driver_data=vs;
	if(unlikely((r=virtio_negotiate_features(vdev,0))!=0))goto fail;
	if(unlikely((r=vspi_read_config(vdev,&config))!=0))goto fail;
	valid_modes=config.mode_func_supported&(VIRTIO_SPI_CPHA_0|VIRTIO_SPI_CPHA_1);
	valid_modes&=(config.mode_func_supported&(VIRTIO_SPI_CPOL_0|VIRTIO_SPI_CPOL_1))!=0;
	if(unlikely(!config.cs_max_number||!valid_modes)){
		r=EINVAL;
		goto fail;
	}
	qsize=vdev->ops->get_queue_size(vdev,0);
	if(unlikely(qsize<4)){
		r=ENOSPC;
		goto fail;
	}
	vs->vq=virtio_queue_create(vdev,0,qsize);
	if(unlikely(!vs->vq)){
		r=errno?:ENOMEM;
		goto fail;
	}
	virtio_queue_set_callback(vs->vq,vspi_irq);
	vs->mode_func_supported=config.mode_func_supported;
	vs->max_cs_hold_ns=config.max_cs_hold_ns;
	vs->cs_change_supported=!!config.cs_change_supported;
	strlcpy(vs->controller.name,"virtio-spi",sizeof(vs->controller.name));
	vs->controller.bus_num=-1;
	vs->controller.num_chipselect=config.cs_max_number;
	vs->controller.max_speed_hz=config.max_freq_hz;
	vs->controller.mode_bits=vspi_mode_bits(&config);
	vs->controller.bits_per_word_mask=config.bits_per_word_mask?:UINT32_MAX;
	vs->controller.ops=&vspi_controller_ops;
	vs->controller.data=vs;
	vs->controller.dev=vdev->dev;
	vs->controller.of_node=&vdev->dev->of;
	if(unlikely((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0))goto fail_queue;
	if(unlikely((r=spi_register_controller(&vs->controller))!=0))goto fail_queue;
	dev_info(vdev->dev,"registered VirtIO SPI controller %d with %u chip selects",vs->controller.bus_num,vs->controller.num_chipselect);
	return 0;
fail_queue:
	if(vs->controller.registered)spi_unregister_controller(&vs->controller);
	virtio_reset_device(vdev);
	virtio_queue_delete(vs->vq);
	vs->vq=NULL;
fail:
	vdev->driver_data=NULL;
	free(vs);
	return r;
}

static void vspi_remove(virtio_device*vdev){
	virtio_spi*vs=vdev?vdev->driver_data:NULL;
	if(!vs)return;
	if(vs->controller.registered)spi_unregister_controller(&vs->controller);
	if(vs->vq)virtio_queue_delete(vs->vq);
	vdev->driver_data=NULL;
	free(vs);
}

static const virtio_device_id vspi_ids[]={
	{VIRTIO_ID_SPI,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver vspi_driver={
	.name="virtio-spi",
	.ids=vspi_ids,
	.probe=vspi_probe,
	.remove=vspi_remove,
};

static void vspi_register(void){
	int r=virtio_register_driver(&vspi_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-spi: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vspi_register);
