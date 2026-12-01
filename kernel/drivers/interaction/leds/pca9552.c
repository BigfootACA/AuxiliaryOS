/* SPDX-License-Identifier: GPL-2.0-or-later */
/* NXP PCA9552 16-channel I2C LED controller. */

#define TAG "pca9552"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/task/sync.h>
#include<kernel/connections/i2c.h>
#include<kernel/interaction/led.h>

#define PCA9552_LEDSEL_BASE 6U
#define PCA9552_LED_COUNT 16U
#define PCA9552_LED_ON 0U
#define PCA9552_LED_OFF 1U

typedef struct pca9552_data pca9552_data;

typedef struct pca9552_led{
	pca9552_data*chip;
	unsigned index;
	led_device led;
	char name[32];
}pca9552_led;

struct pca9552_data{
	i2c_client*client;
	device dev;
	mutex lock;
	pca9552_led leds[PCA9552_LED_COUNT];
	unsigned registered;
};

static int pca9552_read_reg(pca9552_data*chip,uint8_t reg,uint8_t*value){
	uint8_t command=reg;
	i2c_msg msgs[2];
	int done,r;
	if(unlikely(!chip||!chip->client||!chip->client->adapter||!value))return EINVAL;
	msgs[0]=(i2c_msg){
		.addr=chip->client->addr,
		.flags=chip->client->flags&I2C_M_TEN,
		.len=1,
		.buf=&command,
	};
	msgs[1]=(i2c_msg){
		.addr=chip->client->addr,
		.flags=(chip->client->flags&I2C_M_TEN)|I2C_M_RD,
		.len=1,
		.buf=value,
	};
	r=i2c_transfer(chip->client->adapter,msgs,ARRAY_SIZE(msgs),&done);
	if(r)return r;
	return done==ARRAY_SIZE(msgs)?0:EIO;
}

static int pca9552_write_reg(pca9552_data*chip,uint8_t reg,uint8_t value){
	uint8_t bytes[2]={reg,value};
	i2c_msg msg={
		.addr=chip->client->addr,
		.flags=chip->client->flags&I2C_M_TEN,
		.len=sizeof(bytes),
		.buf=bytes,
	};
	int done,r;
	if(unlikely(!chip||!chip->client||!chip->client->adapter))return EINVAL;
	r=i2c_transfer(chip->client->adapter,&msg,1,&done);
	if(r)return r;
	return done==1?0:EIO;
}

static int pca9552_set(led_device*led,unsigned brightness){
	pca9552_led*entry=led?led->private:NULL;
	pca9552_data*chip=entry?entry->chip:NULL;
	unsigned bank,shift;
	uint8_t value,state;
	int r;
	if(unlikely(!entry||!chip||brightness>1))return EINVAL;
	bank=entry->index/4U;
	shift=(entry->index%4U)*2U;
	if((r=mutex_lock(&chip->lock))!=0)return r;
	r=pca9552_read_reg(chip,(uint8_t)(PCA9552_LEDSEL_BASE+bank),&value);
	if(!r){
		state=brightness?PCA9552_LED_ON:PCA9552_LED_OFF;
		value=(uint8_t)((value&~(3U<<shift))|(state<<shift));
		r=pca9552_write_reg(chip,(uint8_t)(PCA9552_LEDSEL_BASE+bank),value);
	}
	mutex_unlock(&chip->lock);
	return r;
}

static int pca9552_get(led_device*led,unsigned*brightness){
	pca9552_led*entry=led?led->private:NULL;
	pca9552_data*chip=entry?entry->chip:NULL;
	unsigned bank,shift;
	uint8_t value;
	int r;
	if(unlikely(!entry||!chip||!brightness))return EINVAL;
	bank=entry->index/4U;
	shift=(entry->index%4U)*2U;
	if((r=mutex_lock(&chip->lock))!=0)return r;
	r=pca9552_read_reg(chip,(uint8_t)(PCA9552_LEDSEL_BASE+bank),&value);
	mutex_unlock(&chip->lock);
	if(!r)*brightness=((value>>shift)&3U)==PCA9552_LED_ON;
	return r;
}

static const led_ops pca9552_led_ops={
	.set_brightness=pca9552_set,
	.get_brightness=pca9552_get,
};

// Stops at the first LED that will not unregister; it stays counted.
static int pca9552_unregister_leds(pca9552_data*chip){
	int r;
	while(chip&&chip->registered){
		r=led_device_unregister(&chip->leds[chip->registered-1].led);
		if(r&&r!=ENOENT)return r;
		chip->registered--;
	}
	return 0;
}

static int pca9552_probe(i2c_client*client,const i2c_device_id*id){
	pca9552_data*chip;
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter))return EINVAL;
	if(unlikely(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C)))return ENOTSUP;
	if(unlikely(!(chip=zalloc(sizeof(*chip)))))return ENOMEM;
	chip->client=client;
	mutex_init(&chip->lock,"pca9552");
	chip->dev=(device){
		.id="pca9552",
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	for(unsigned index=0;index<PCA9552_LED_COUNT;index++){
		pca9552_led*entry=&chip->leds[index];
		snprintf(entry->name,sizeof(entry->name),"pca9552:%u",index);
		entry->chip=chip;
		entry->index=index;
		entry->led=(led_device){
			.name=entry->name,
			.dev=&chip->dev,
			.ops=&pca9552_led_ops,
			.private=entry,
			.max_brightness=1,
		};
		if((r=led_device_register(&entry->led))!=0){
			if(pca9552_unregister_leds(chip)!=0){
				/*
				 * A failed probe unbinds the client, and an adapter
				 * teardown then frees it under the LEDs still
				 * registered. Stay bound with those LEDs instead:
				 * remove, which the adapter teardown calls first,
				 * finishes the unwind or refuses.
				 */
				client->data=chip;
				dev_err(&chip->dev,"LED %u: %s; %u LEDs will not unregister, kept bound",
					index,strerror(r),chip->registered);
				return 0;
			}
			free(chip);
			return r;
		}
		chip->registered++;
	}
	client->data=chip;
	dev_info(&chip->dev,"PCA9552 LED controller at 0x%02x",client->addr);
	return 0;
}

static int pca9552_remove(i2c_client*client){
	pca9552_data*chip=client?client->data:NULL;
	int r;
	if(!chip)return 0;
	if((r=pca9552_unregister_leds(chip))!=0)return r;
	client->data=NULL;
	free(chip);
	return 0;
}

static const i2c_device_id pca9552_ids[]={
	{"pca9552",0},
	{{0},0},
};

static const of_match pca9552_of_matches[]={
	{"nxp,pca9552",NULL},
	{"ibm,pca9552",NULL},
	{NULL,NULL},
};

static i2c_driver pca9552_driver={
	.name="pca9552",
	.id_table=pca9552_ids,
	.of_match_table=pca9552_of_matches,
	.probe=pca9552_probe,
	.remove=pca9552_remove,
};

static void pca9552_init(void){
	int r=i2c_register_driver(&pca9552_driver);
	if(r&&r!=EEXIST)log_warn("PCA9552 driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(pca9552_init);
