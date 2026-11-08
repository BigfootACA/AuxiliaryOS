/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* SPI driven infrared LED, based on Linux drivers/media/rc/ir-spi.c. */

#define TAG "ir-spi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>
#include<kernel/connections/spi.h>
#include"rc-core.h"

#define IR_SPI_DEFAULT_FREQUENCY 38000U
#define IR_SPI_BITS_PER_PULSE    16U
#define IR_SPI_MAX_BUFFER_BYTES  (16U*1024U*1024U)

typedef struct ir_spi_data{
	spi_device*spi;
	device dev;
	regulator*supply;
	rc_dev rc;
	uint32_t frequency;
	uint16_t pulse;
	uint16_t space;
	bool negated;
}ir_spi_data;

static bool ir_spi_property(const ir_spi_data*data,const char*name){
	fdt tree=data?of_node_get_fdt((of_node*)&data->spi->of_node):NULL;
	return tree&&fdt_getprop(tree,data->spi->of_node.node,name,NULL)!=NULL;
}

static int ir_spi_set_carrier(rc_dev*rc,uint32_t carrier){
	ir_spi_data*data=rc?rc->priv:NULL;
	uint64_t speed;
	if(unlikely(!data||!data->spi||!data->spi->controller||!carrier))
		return EINVAL;
	speed=(uint64_t)carrier*IR_SPI_BITS_PER_PULSE;
	if(speed>UINT32_MAX||speed>data->spi->max_speed_hz)return EINVAL;
	if(data->spi->controller->max_speed_hz&&speed>data->spi->controller->max_speed_hz)return EINVAL;
	if(data->spi->controller->min_speed_hz&&speed<data->spi->controller->min_speed_hz)return EINVAL;
	data->frequency=carrier;
	return 0;
}

static int ir_spi_set_duty_cycle(rc_dev*rc,uint32_t duty){
	ir_spi_data*data=rc?rc->priv:NULL;
	unsigned last;
	if(unlikely(!data||!duty||duty>=100))return EINVAL;
	last=(duty*15U)/100U;
	data->pulse=(uint16_t)((UINT32_C(1)<<(last+1U))-1U);
	if(data->negated){
		data->pulse=(uint16_t)~data->pulse;
		data->space=UINT16_MAX;
	}else data->space=0;
	return 0;
}

static size_t ir_spi_duration_cycles(uint32_t duration,uint32_t frequency){
	return (size_t)(((uint64_t)duration*frequency+500000U)/1000000U);
}

static int ir_spi_transmit(rc_dev*rc,const uint32_t*durations,size_t count){
	ir_spi_data*data=rc?rc->priv:NULL;
	spi_transfer transfer;
	uint16_t*buffer;
	size_t cycles=0,position=0;
	int r,disable;
	if(unlikely(!data||!data->spi||!data->supply||!durations||!count||!data->frequency))return EINVAL;
	for(size_t i=0;i<count;i++){
		size_t add=ir_spi_duration_cycles(durations[i],data->frequency);
		if(unlikely(add>SIZE_MAX-cycles))return EOVERFLOW;
		cycles+=add;
	}
	if(unlikely(!cycles||cycles>IR_SPI_MAX_BUFFER_BYTES/sizeof(*buffer)))
		return E2BIG;
	if(unlikely(!(buffer=malloc(cycles*sizeof(*buffer)))))return ENOMEM;
	for(size_t i=0;i<count;i++){
		size_t pulses=ir_spi_duration_cycles(durations[i],data->frequency);
		uint16_t value=(i&1U)?data->space:data->pulse;
		for(size_t j=0;j<pulses;j++)buffer[position++]=value;
	}
	assert(position==cycles);
	transfer=(spi_transfer){
		.tx_buf=buffer,
		.len=cycles*sizeof(*buffer),
		.speed_hz=data->frequency*IR_SPI_BITS_PER_PULSE,
		.bits_per_word=8,
	};
	if((r=regulator_enable(data->supply))==0){
		r=spi_sync_transfer(data->spi,&transfer,1);
		disable=regulator_disable(data->supply);
		if(disable)log_warn(
			"failed to release IR LED supply: %s",
			strerror(disable)
		);
	}
	free(buffer);
	return r;
}

static regulator*ir_spi_get_supply(ir_spi_data*data){
	regulator*supply;
	int r;
	errno=0;
	supply=regulator_get(&data->dev,"power");
	if(supply)return supply;
	r=errno?:ENOENT;
	if(r!=ENOENT&&r!=ENODEV)return NULL;
	errno=0;
	return regulator_get(&data->dev,"irda_regulator");
}

static int ir_spi_probe(spi_device*spi,const spi_device_id*id){
	ir_spi_data*data;
	uint32_t duty=50;
	int property,r;
	(void)id;
	if(unlikely(!spi||spi->data||!spi->controller||!spi->controller->dev))
		return EINVAL;
	if(unlikely(!(data=zalloc(sizeof(*data)))))return ENOMEM;
	data->spi=spi;
	memzero(&data->dev,sizeof(data->dev));
	memcpy(data->dev.id,"ir-spi",sizeof("ir-spi"));
	data->dev.parent=spi->controller->dev;
	data->dev.of=spi->of_node;
	data->dev.status=DEVICE_STARTED;
	data->negated=ir_spi_property(data,"led-active-low");
	property=of_read_u32(&spi->of_node,"duty-cycle",&duty);
	if(property!=0){
		if(property!=-FDT_ERR_NOTFOUND){
			r=EINVAL;
			goto fail;
		}
		duty=50;
	}
	if(unlikely(!(data->supply=ir_spi_get_supply(data)))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	memzero(&data->rc,sizeof(data->rc));
	data->rc.dev=&data->dev;
	data->rc.device_name="IR SPI";
	data->rc.driver_name="ir-spi";
	data->rc.priv=data;
	data->rc.tx_ir=ir_spi_transmit;
	data->rc.carrier_hz=IR_SPI_DEFAULT_FREQUENCY;
	data->rc.duty_percent=duty;
	data->rc.set_tx_carrier=ir_spi_set_carrier;
	data->rc.set_tx_duty_cycle=ir_spi_set_duty_cycle;
	if((r=ir_spi_set_carrier(&data->rc,IR_SPI_DEFAULT_FREQUENCY))!=0)goto fail;
	if((r=ir_spi_set_duty_cycle(&data->rc,duty))!=0)goto fail;
	spi->data=data;
	if((r=rc_register_device(&data->rc))!=0){
		spi->data=NULL;
		goto fail;
	}
	log_info(
		"IR SPI LED at SPI %d.%u, /dev/%s, %u Hz, %u%% duty",
		spi->controller->bus_num,
		spi->chip_select,
		data->rc.cdev_name,
		data->frequency,
		duty
	);
	return 0;
fail:
	regulator_put(data->supply);
	free(data);
	return r;
}

static int ir_spi_remove(spi_device*spi){
	ir_spi_data*data=spi?spi->data:NULL;
	int r;
	if(!data)return 0;
	if((r=rc_unregister_device(&data->rc))!=0)return r;
	regulator_put(data->supply);
	data->supply=NULL;
	spi->data=NULL;
	data->spi=NULL;
	free(data);
	return 0;
}

static const spi_device_id ir_spi_ids[]={
	{.name="ir-spi-led"},{}
};

static const of_match ir_spi_matches[]={
	{.compatible="ir-spi-led"},{}
};

static spi_driver ir_spi_driver={
	.name="ir-spi",
	.id_table=ir_spi_ids,
	.of_match_table=ir_spi_matches,
	.probe=ir_spi_probe,
	.remove=ir_spi_remove,
};

static void ir_spi_init(void){
	int r=spi_register_driver(&ir_spi_driver);
	if(r&&r!=EEXIST)log_warn("failed to register IR SPI driver: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(ir_spi_init);
