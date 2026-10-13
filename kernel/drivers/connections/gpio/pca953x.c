/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * PCA953x/PCA955x I2C GPIO expanders, based on Linux gpio-pca953x.c.
 */

#define TAG "pca953x"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/i2c.h>

#define PCA953X_INPUT 0x00U
#define PCA953X_OUTPUT 0x01U
#define PCA953X_INVERT 0x02U
#define PCA953X_DIRECTION 0x03U
#define PCA953X_MAX_BANKS 2U

typedef struct pca953x_chip pca953x_chip;

struct pca953x_chip{
	i2c_client*client;
	device dev;
	gpio_chip gpio;
	mutex lock;
	unsigned banks;
};

static int pca953x_read_bank(pca953x_chip*chip,unsigned reg,unsigned bank,uint8_t*value){
	if(unlikely(!chip||!value||bank>=chip->banks||reg>PCA953X_DIRECTION))return EINVAL;
	return i2c_smbus_read_byte_data(
		chip->client,(uint8_t)(reg+bank),value
	);
}

static int pca953x_write_bank(pca953x_chip*chip,unsigned reg,unsigned bank,uint8_t value){
	if(unlikely(!chip||bank>=chip->banks||reg>PCA953X_DIRECTION))return EINVAL;
	return i2c_smbus_write_byte_data(chip->client,(uint8_t)(reg+bank),value);
}

static int pca953x_get_direction(gpio_chip*gpio,unsigned offset){
	pca953x_chip*chip=gpiochip_get_data(gpio);
	unsigned bank=offset/8U;
	uint8_t direction;
	int r;
	if(unlikely(!chip||offset>=chip->gpio.ngpio))return EINVAL;
	if((r=mutex_lock(&chip->lock))!=0)return r;
	r=pca953x_read_bank(chip,PCA953X_DIRECTION,bank,&direction);
	mutex_unlock(&chip->lock);
	if(r)return r;
	return direction&BIT(offset%8U)?GPIO_DIRECTION_INPUT:GPIO_DIRECTION_OUTPUT;
}

static int pca953x_direction_input(gpio_chip*gpio,unsigned offset){
	pca953x_chip*chip=gpiochip_get_data(gpio);
	unsigned bank=offset/8U;
	uint8_t direction;
	int r;
	if(unlikely(!chip||offset>=chip->gpio.ngpio))return EINVAL;
	if((r=mutex_lock(&chip->lock))!=0)return r;
	r=pca953x_read_bank(chip,PCA953X_DIRECTION,bank,&direction);
	if(!r)r=pca953x_write_bank(
		chip,PCA953X_DIRECTION,bank,direction|BIT(offset%8U)
	);
	mutex_unlock(&chip->lock);
	return r;
}

static int pca953x_direction_output(gpio_chip*gpio,unsigned offset,bool value){
	pca953x_chip*chip=gpiochip_get_data(gpio);
	unsigned bank=offset/8U;
	uint8_t direction,output;
	int r;
	if(unlikely(!chip||offset>=chip->gpio.ngpio))return EINVAL;
	if((r=mutex_lock(&chip->lock))!=0)return r;
	r=pca953x_read_bank(chip,PCA953X_OUTPUT,bank,&output);
	if(!r){
		output=(uint8_t)((output&~BIT(offset%8U))|(value?BIT(offset%8U):0));
		r=pca953x_write_bank(chip,PCA953X_OUTPUT,bank,output);
	}
	if(!r)r=pca953x_read_bank(chip,PCA953X_DIRECTION,bank,&direction);
	if(!r)r=pca953x_write_bank(
		chip,PCA953X_DIRECTION,bank,direction&~BIT(offset%8U)
	);
	mutex_unlock(&chip->lock);
	return r;
}

static int pca953x_get(gpio_chip*gpio,unsigned offset){
	pca953x_chip*chip=gpiochip_get_data(gpio);
	unsigned bank=offset/8U;
	uint8_t input;
	int r;
	if(unlikely(!chip||offset>=chip->gpio.ngpio))return EINVAL;
	if((r=mutex_lock(&chip->lock))!=0)return r;
	r=pca953x_read_bank(chip,PCA953X_INPUT,bank,&input);
	mutex_unlock(&chip->lock);
	if(r)return r;
	return !!(input&BIT(offset%8U));
}

static int pca953x_set(gpio_chip*gpio,unsigned offset,bool value){
	pca953x_chip*chip=gpiochip_get_data(gpio);
	unsigned bank=offset/8U;
	uint8_t output;
	int r;
	if(unlikely(!chip||offset>=chip->gpio.ngpio))return EINVAL;
	if((r=mutex_lock(&chip->lock))!=0)return r;
	r=pca953x_read_bank(chip,PCA953X_OUTPUT,bank,&output);
	if(!r){
		output=(uint8_t)((output&~BIT(offset%8U))|(value?BIT(offset%8U):0));
		r=pca953x_write_bank(chip,PCA953X_OUTPUT,bank,output);
	}
	mutex_unlock(&chip->lock);
	return r;
}

static int pca953x_set_config(gpio_chip*gpio,unsigned offset,unsigned flags){
	if(unlikely(!gpio||offset>=gpio->ngpio))return EINVAL;
	if(flags&(GPIO_SINGLE_ENDED|GPIO_PULL_UP|GPIO_PULL_DOWN|GPIO_BIAS_DISABLED))return ENOTSUP;
	return 0;
}

static const gpio_ops pca953x_gpio_ops={
	.get_direction=pca953x_get_direction,
	.direction_input=pca953x_direction_input,
	.direction_output=pca953x_direction_output,
	.get=pca953x_get,
	.set=pca953x_set,
	.set_config=pca953x_set_config,
};

static int pca953x_probe(i2c_client*client,const i2c_device_id*id){
	pca953x_chip*chip;
	uint8_t value;
	uintptr_t data=client->of_match?((uintptr_t)client->of_match->data):(id?id->driver_data:0);
	int r;
	if(unlikely(!client||client->data||!client->adapter||!data))return EINVAL;
	if(unlikely(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C)))return ENOTSUP;
	if(unlikely(!(chip=zalloc(sizeof(*chip)))))return ENOMEM;
	chip->client=client;
	chip->banks=((unsigned)data+7U)/8U;
	if(unlikely(!chip->banks||chip->banks>PCA953X_MAX_BANKS)){
		r=EINVAL;
		goto fail;
	}
	mutex_init(&chip->lock,"pca953x");
	chip->dev=(device){
		.id="pca953x",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	chip->gpio=(gpio_chip){
		.label=client->name,
		.dev=&chip->dev,
		.of_fdt=of_node_get_fdt(&client->of_node),
		.of_node=client->of_node.node,
		.ops=&pca953x_gpio_ops,
		.driver_data=chip,
		.ngpio=(unsigned)data,
		.base=-1,
		.of_node_valid=of_node_get_fdt(&client->of_node)!=NULL&&client->of_node.node>=0,
	};
	for(unsigned bank=0;bank<chip->banks;bank++)
		if((r=pca953x_read_bank(chip,PCA953X_DIRECTION,bank,&value))!=0)goto fail;
	client->data=chip;
	if((r=gpiochip_add(&chip->gpio))!=0){
		client->data=NULL;
		goto fail;
	}
	dev_info(
		&chip->dev,"%s at 0x%02x: registered %u GPIOs",
		client->name,client->addr,chip->gpio.ngpio
	);
	return 0;
fail:
	free(chip);
	return r;
}

static int pca953x_remove(i2c_client*client){
	pca953x_chip*chip=client?client->data:NULL;
	int r;
	if(!chip)return 0;
	if((r=gpiochip_remove(&chip->gpio))!=0)return r;
	client->data=NULL;
	free(chip);
	return 0;
}

static const i2c_device_id pca953x_ids[]={
	{"pca9534",8},
	{"pca9554",8},
	{"tca9554",8},
	{"pca9555",16},
	{{0},0},
};

static const of_match pca953x_of_matches[]={
	{"nxp,pca9534",(void*)(uintptr_t)8},
	{"nxp,pca9554",(void*)(uintptr_t)8},
	{"ti,tca9554",(void*)(uintptr_t)8},
	{"nxp,pca9555",(void*)(uintptr_t)16},
	{NULL,NULL},
};

static i2c_driver pca953x_driver={
	.name="pca953x",
	.id_table=pca953x_ids,
	.of_match_table=pca953x_of_matches,
	.probe=pca953x_probe,
	.remove=pca953x_remove,
};

static void pca953x_init(void){
	int r=i2c_register_driver(&pca953x_driver);
	if(r&&r!=EEXIST)log_warn("PCA953x GPIO driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(pca953x_init);
