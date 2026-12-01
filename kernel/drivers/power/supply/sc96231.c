/* SPDX-License-Identifier: GPL-2.0-only */
/* Southchip SC96231 wireless power transmitter, adapted from Linux mainline. */

#define TAG "sc96231"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/connections/i2c.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/power/power_supply.h>
#include<kernel/soc/qcom/pmic-glink.h>

#define SC96231_REG_CHIP_ID         0x0000
#define SC96231_REG_FW_VERSION      0x0004
#define SC96231_REG_CMD             0x0100
#define SC96231_REG_IRQ_FLAG        0x0108
#define SC96231_REG_IRQ_CLR         0x010c
#define SC96231_REG_MODE            0x0114
#define SC96231_REG_VOUT            0x0160
#define SC96231_REG_IOUT            0x0164
#define SC96231_REG_TX_POWER        0x0172
#define SC96231_REG_T_DIE           0x0178
#define SC96231_REG_IIC_CHECK       0x01cc
#define SC96231_REG_PEN_INFO        0x01d0
#define SC96231_REG_PEN_MAC         0x01dc
#define SC96231_CHIP_ID             0x6231
#define SC96231_IIC_CHECK_PATTERN   0x55
#define SC96231_CMD_TX_DISABLE      BIT(18)
#define SC96231_CMD_TX_ENABLE       BIT(19)
#define SC96231_MODE_RUNNING        (BIT(0)|BIT(1)|BIT(2))
#define SC96231_MODE_TX             BIT(2)
#define SC96231_MODE_POWER_TRANSFER BIT(15)
#define SC96231_WINDOW              16U
#define SC96231_WAKE_POLL_MS        20U
#define SC96231_WAKE_TIMEOUT_MS     2000U
#define SC96231_IIC_CHECK_DELAY_MS  20U
#define SC96231_TX_SETTLE_MS        50U
#define SC96231_POLL_MS             2000U

#define SC96231_HALLS               6U

/* Magnet sensors around the accessory dock, with the pull-up state each needs. */
static const struct{const char*id,*state;}sc96231_halls[SC96231_HALLS]={
	{"hall3-int","hall3_int_pull_up"},
	{"hall4-int","hall4_int_pull_up"},
	{"hall-ppe-int","hall_ppe_int_pull_up"},
	{"hall3-s-int","hall3_s_int_pull_up"},
	{"hall4-s-int","hall4_s_int_pull_up"},
	{"hall-ppe-s-int","hall_ppe_s_int_pull_up"},
};

typedef struct sc96231_hall{
	gpio_desc*gpio;
	unsigned irq;
	bool irq_registered;
}sc96231_hall;

typedef struct sc96231_device{
	device dev;
	i2c_client*client;
	power_supply*psy;
	power_supply_desc desc;
	gpio_desc*txon;
	gpio_desc*boost;
	gpio_desc*lpnen;
	gpio_desc*irq_gpio;
	sc96231_hall halls[SC96231_HALLS];
	unsigned hall_levels;
	task*worker;
	completion event;
	mutex lock;
	unsigned irq;
	unsigned reenables;
	uint32_t mode;
	uint8_t pen_mac[6];
	bool powered;
	bool tx_enabled;
	bool reverse;
	bool irq_registered;
	bool worker_started;
	bool stopping;
}sc96231_device;

/* The firmware maps its registers as 32-bit words; transfers stay word aligned. */
static int sc96231_read(sc96231_device*sc,uint16_t reg,void*value,size_t length){
	uint16_t start=(uint16_t)(reg&~3U);
	size_t span=((size_t)(reg-start)+length+3U)&~(size_t)3U;
	uint8_t address[2]={(uint8_t)(start>>8),(uint8_t)start};
	uint8_t window[SC96231_WINDOW];
	i2c_msg messages[2];
	int done=0,r;
	if(span>sizeof(window))return EINVAL;
	messages[0]=(i2c_msg){.addr=sc->client->addr,.flags=0,.len=sizeof(address),.buf=address};
	messages[1]=(i2c_msg){.addr=sc->client->addr,.flags=I2C_M_RD,.len=(uint16_t)span,.buf=window};
	if((r=i2c_transfer(sc->client->adapter,messages,2,&done))!=0)return r;
	memcpy(value,window+(reg-start),length);
	return 0;
}

static int sc96231_write32(sc96231_device*sc,uint16_t reg,uint32_t value){
	uint8_t data[6]={
		(uint8_t)(reg>>8),(uint8_t)reg,
		(uint8_t)value,(uint8_t)(value>>8),(uint8_t)(value>>16),(uint8_t)(value>>24),
	};
	i2c_msg message={.addr=sc->client->addr,.flags=0,.len=sizeof(data),.buf=data};
	int done=0;
	return i2c_transfer(sc->client->adapter,&message,1,&done);
}

static int sc96231_read_u16(sc96231_device*sc,uint16_t reg,uint16_t*value){
	uint8_t raw[2];
	int r;
	if((r=sc96231_read(sc,reg,raw,sizeof(raw)))==0)*value=(uint16_t)(raw[0]|(raw[1]<<8));
	return r;
}

static int sc96231_read_u32(sc96231_device*sc,uint16_t reg,uint32_t*value){
	uint8_t raw[4];
	int r;
	if((r=sc96231_read(sc,reg,raw,sizeof(raw)))==0)
		*value=(uint32_t)raw[0]|((uint32_t)raw[1]<<8)|((uint32_t)raw[2]<<16)|((uint32_t)raw[3]<<24);
	return r;
}

static int sc96231_check_firmware(sc96231_device*sc){
	uint32_t word;
	uint8_t readback;
	int r;
	if((r=sc96231_read_u32(sc,SC96231_REG_IIC_CHECK,&word))!=0)return r;
	word=(word&0x00ffffffU)|((uint32_t)SC96231_IIC_CHECK_PATTERN<<24);
	if((r=sc96231_write32(sc,SC96231_REG_IIC_CHECK,word))!=0)return r;
	msleep(SC96231_IIC_CHECK_DELAY_MS);
	if((r=sc96231_read(sc,SC96231_REG_IIC_CHECK+3U,&readback,1))!=0)return r;
	return readback==SC96231_IIC_CHECK_PATTERN?0:EAGAIN;
}

static int sc96231_wait_ready(sc96231_device*sc,uint16_t*chip){
	int r=ETIMEDOUT;
	*chip=0;
	for(unsigned waited=0;waited<=SC96231_WAKE_TIMEOUT_MS;waited+=SC96231_WAKE_POLL_MS){
		msleep(SC96231_WAKE_POLL_MS);
		r=sc96231_read_u16(sc,SC96231_REG_CHIP_ID,chip);
		if(!r&&*chip!=SC96231_CHIP_ID)r=ENODEV;
		if(!r)r=sc96231_check_firmware(sc);
		if(!r)r=sc96231_read_u32(sc,SC96231_REG_MODE,&sc->mode);
		if(!r&&!(sc->mode&SC96231_MODE_RUNNING))r=EAGAIN;
		if(!r)return 0;
	}
	return r;
}

static int sc96231_set_tx(sc96231_device*sc,bool enable){
	int r;
	if(sc->tx_enabled==enable)return 0;
	if(enable){
		if((r=sc96231_write32(sc,SC96231_REG_CMD,SC96231_CMD_TX_ENABLE))!=0)return r;
		msleep(SC96231_TX_SETTLE_MS);
	}else if((r=sc96231_write32(sc,SC96231_REG_CMD,SC96231_CMD_TX_DISABLE))!=0)return r;
	sc->tx_enabled=enable;
	return 0;
}

static void sc96231_reverse_supply(sc96231_device*sc,bool enable){
	int r=qcom_pmic_glink_mca_set_reverse_supply(enable);
	if(r&&r!=ENODEV)dev_warn(&sc->dev,"reverse supply request failed: %s",strerror(r));
	sc->reverse=enable&&!r;
}

static void sc96231_power_off(sc96231_device*sc){
	if(sc->tx_enabled)(void)sc96231_set_tx(sc,false);
	sc->tx_enabled=false;
	(void)gpiod_set_value(sc->txon,false);
	if(sc->lpnen)(void)gpiod_set_value(sc->lpnen,false);
	if(sc->reverse)sc96231_reverse_supply(sc,false);
	sc->powered=false;
	sc->mode=0;
	memset(sc->pen_mac,0,sizeof(sc->pen_mac));
}

static int sc96231_power_on(sc96231_device*sc){
	uint32_t firmware=0;
	uint16_t chip;
	int r;
	if(sc->powered)return 0;
	sc->powered=true;
	sc96231_reverse_supply(sc,true);
	if(sc->lpnen&&(r=gpiod_set_value(sc->lpnen,true))!=0)goto fail;
	if((r=gpiod_set_value(sc->txon,true))!=0)goto fail;
	if((r=sc96231_wait_ready(sc,&chip))!=0){
		dev_warn(&sc->dev,"chip did not start: %s (ID %#x, mode %#x)",strerror(r),chip,sc->mode);
		goto fail;
	}
	(void)sc96231_read_u32(sc,SC96231_REG_FW_VERSION,&firmware);
	if((r=sc96231_set_tx(sc,true))!=0)goto fail;
	dev_info(&sc->dev,"chip %#x, firmware %#x, transmitter on%s",chip,firmware,sc->reverse?" with reverse supply":"");
	return 0;
fail:
	sc96231_power_off(sc);
	return r;
}

static void sc96231_poll(sc96231_device*sc){
	uint32_t mode,flags;
	uint8_t mac[8];
	bool changed=false;
	int r;
	if(!sc->powered)return;
	if(!sc96231_read_u32(sc,SC96231_REG_IRQ_FLAG,&flags)&&flags)
		(void)sc96231_write32(sc,SC96231_REG_IRQ_CLR,flags);
	if(!sc->tx_enabled)return;
	if((r=sc96231_read_u32(sc,SC96231_REG_MODE,&mode))!=0){
		dev_warn(&sc->dev,"mode read failed: %s",strerror(r));
		return;
	}
	if(!(mode&SC96231_MODE_TX)){
		sc96231_reverse_supply(sc,true);
		r=sc96231_write32(sc,SC96231_REG_CMD,SC96231_CMD_TX_ENABLE);
		sc->reenables++;
		dev_debug(&sc->dev,"transmitter dropped out (mode %#x), re-enabled: %s",mode,strerror(r));
	}
	if((mode^sc->mode)&SC96231_MODE_POWER_TRANSFER){
		dev_debug(&sc->dev,"accessory %s",mode&SC96231_MODE_POWER_TRANSFER?"charging":"removed");
		changed=true;
	}
	sc->mode=mode;
	if(!sc96231_read(sc,SC96231_REG_PEN_MAC,mac,sizeof(mac))&&memcmp(sc->pen_mac,mac+2,sizeof(sc->pen_mac))){
		memcpy(sc->pen_mac,mac+2,sizeof(sc->pen_mac));
		dev_debug(
			&sc->dev,"accessory %02x:%02x:%02x:%02x:%02x:%02x",
			mac[2],mac[3],mac[4],mac[5],mac[6],mac[7]
		);
		changed=true;
	}
	if(changed&&sc->psy)power_supply_changed(sc->psy);
}

/* Raw levels, one bit per sensor; the sensors pull low with a magnet over them. */
static unsigned sc96231_read_halls(sc96231_device*sc){
	unsigned levels=0;
	for(unsigned i=0;i<SC96231_HALLS;i++)
		if(sc->halls[i].gpio&&gpiod_get_value(sc->halls[i].gpio)>0)levels|=BIT(i);
	return levels;
}

static void sc96231_check_halls(sc96231_device*sc){
	unsigned levels=sc96231_read_halls(sc);
	if(levels==sc->hall_levels)return;
	dev_debug(&sc->dev,"dock sensors %#x -> %#x",sc->hall_levels,levels);
	sc->hall_levels=levels;
	if(sc->psy)power_supply_changed(sc->psy);
}

static bool sc96231_hall_irq(unsigned irq,void*argument){
	sc96231_device*sc=argument;
	if(!sc)return false;
	for(unsigned i=0;i<SC96231_HALLS;i++)if(sc->halls[i].irq_registered&&sc->halls[i].irq==irq){
		complete(&sc->event);
		return true;
	}
	return false;
}

static int sc96231_get_halls(sc96231_device*sc){
	bool downstream=of_is_compatible(&sc->dev.of,"sc,sc96231-wireless-charger");
	int r;
	for(unsigned i=0;i<SC96231_HALLS;i++){
		sc96231_hall*hall=&sc->halls[i];
		if(!downstream&&i>=2U)break;
		if(downstream&&(r=pinctrl_select_state(&sc->dev,sc96231_halls[i].state))!=0&&r!=ENOENT)return r;
		errno=0;
		hall->gpio=downstream?
			gpiod_get_optional(&sc->dev,sc96231_halls[i].id,0):
			gpiod_get_index_optional(&sc->dev,"pen-hall",i,0);
		if(!hall->gpio){
			if(errno&&errno!=ENOENT&&errno!=ENODEV)return errno;
			continue;
		}
		if((r=gpiod_request(hall->gpio,sc96231_halls[i].id))!=0){
			gpiod_put(hall->gpio);
			hall->gpio=NULL;
			return r;
		}
		if((r=gpiod_direction_input(hall->gpio))!=0)return r;
		if(gpiod_to_irq(hall->gpio,&hall->irq)!=0)continue;
		if((r=irq_set_type(hall->irq,IRQ_TYPE_EDGE_BOTH))!=0&&r!=ENOTSUP)return r;
		if((r=irq_register(hall->irq,sc96231_hall_irq,sc,sc96231_halls[i].id))!=0)return r;
		hall->irq_registered=true;
	}
	sc->hall_levels=sc96231_read_halls(sc);
	return 0;
}

static bool sc96231_irq_handler(unsigned irq,void*argument){
	sc96231_device*sc=argument;
	if(!sc||irq!=sc->irq)return false;
	complete(&sc->event);
	return true;
}

static int sc96231_worker(void*argument){
	sc96231_device*sc=argument;
	for(;;){
		int r;
		do{
			r=wait_for_completion_handoff_timeout(&sc->event,SC96231_POLL_MS);
		}while(r==EINTR);
		if(__atomic_load_n(&sc->stopping,__ATOMIC_ACQUIRE))break;
		if(mutex_lock(&sc->lock)!=0)continue;
		sc96231_check_halls(sc);
		sc96231_poll(sc);
		mutex_unlock(&sc->lock);
	}
	return 0;
}

static const enum power_supply_property sc96231_properties[]={
	POWER_SUPPLY_PROP_MANUFACTURER,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_POWER_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_CAPACITY,
};

static int sc96231_get_locked(sc96231_device*sc,enum power_supply_property property,union power_supply_propval*value){
	uint32_t mode;
	uint16_t raw;
	uint8_t info[2];
	int r;
	if(property==POWER_SUPPLY_PROP_ONLINE){
		value->intval=sc->tx_enabled;
		return 0;
	}
	if(!sc->powered){
		if(property!=POWER_SUPPLY_PROP_PRESENT)return ENODATA;
		value->intval=0;
		return 0;
	}
	switch(property){
		case POWER_SUPPLY_PROP_PRESENT:
			if((r=sc96231_read_u32(sc,SC96231_REG_MODE,&mode))==0)
				value->intval=!!(mode&SC96231_MODE_POWER_TRANSFER);
			return r;
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:
			if((r=sc96231_read_u16(sc,SC96231_REG_VOUT,&raw))==0)value->intval=raw*1000;
			return r;
		case POWER_SUPPLY_PROP_CURRENT_NOW:
			if((r=sc96231_read_u16(sc,SC96231_REG_IOUT,&raw))==0)value->intval=raw*1000;
			return r;
		case POWER_SUPPLY_PROP_POWER_NOW:
			if((r=sc96231_read_u16(sc,SC96231_REG_TX_POWER,&raw))==0)value->intval=raw*1000;
			return r;
		case POWER_SUPPLY_PROP_TEMP:
			if((r=sc96231_read_u16(sc,SC96231_REG_T_DIE,&raw))==0)value->intval=(int16_t)raw;
			return r;
		case POWER_SUPPLY_PROP_CAPACITY:
			if((r=sc96231_read_u32(sc,SC96231_REG_MODE,&mode))!=0)return r;
			if(!(mode&SC96231_MODE_POWER_TRANSFER))return ENODATA;
			if((r=sc96231_read(sc,SC96231_REG_PEN_INFO,info,sizeof(info)))!=0)return r;
			if(info[0]>100)return ENODATA;
			value->intval=info[0];
			return 0;
		default:return ENOTSUP;
	}
}

static int sc96231_get_property(power_supply*psy,enum power_supply_property property,union power_supply_propval*value){
	sc96231_device*sc=power_supply_get_drvdata(psy);
	int r;
	if(unlikely(!sc||!value))return EINVAL;
	if(property==POWER_SUPPLY_PROP_MANUFACTURER){
		value->strval="Southchip";
		return 0;
	}
	if(property==POWER_SUPPLY_PROP_MODEL_NAME){
		value->strval="SC96231";
		return 0;
	}
	if((r=mutex_lock(&sc->lock))!=0)return r;
	r=sc96231_get_locked(sc,property,value);
	mutex_unlock(&sc->lock);
	return r;
}

static int sc96231_set_property(power_supply*psy,enum power_supply_property property,const union power_supply_propval*value){
	sc96231_device*sc=power_supply_get_drvdata(psy);
	int r;
	if(unlikely(!sc||!value))return EINVAL;
	if(property!=POWER_SUPPLY_PROP_ONLINE)return ENOTSUP;
	if((r=mutex_lock(&sc->lock))!=0)return r;
	if(value->intval)r=sc96231_power_on(sc);
	else sc96231_power_off(sc);
	mutex_unlock(&sc->lock);
	if(!r)power_supply_changed(psy);
	return r;
}

static int sc96231_property_is_writeable(power_supply*psy,enum power_supply_property property){
	(void)psy;
	return property==POWER_SUPPLY_PROP_ONLINE;
}

static int sc96231_output(sc96231_device*sc,gpio_desc**desc,const char*id,const char*label,bool value,bool required){
	int r;
	errno=0;
	if(!(*desc=gpiod_get_optional(&sc->dev,id,0))){
		if(errno&&errno!=ENOENT&&errno!=ENODEV)return errno;
		return required?EINVAL:0;
	}
	if((r=gpiod_request(*desc,label))!=0){
		gpiod_put(*desc);
		*desc=NULL;
		return r;
	}
	return gpiod_direction_output(*desc,value);
}

static void sc96231_release_gpio(gpio_desc**desc){
	if(!*desc)return;
	gpiod_free(*desc);
	gpiod_put(*desc);
	*desc=NULL;
}

static int sc96231_get_irq(sc96231_device*sc){
	irq_type type=IRQ_TYPE_EDGE_FALLING;
	int r;
	if(!of_irq_get(&sc->dev.of,0,&sc->irq,&type)){
		if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(sc->irq,type))!=0&&r!=ENOTSUP)return r;
		return 0;
	}
	errno=0;
	if(!(sc->irq_gpio=gpiod_get_optional(&sc->dev,"rx-int",0)))return errno&&errno!=ENOENT&&errno!=ENODEV?errno:ENOENT;
	if((r=gpiod_request(sc->irq_gpio,"sc96231-irq"))!=0){
		gpiod_put(sc->irq_gpio);
		sc->irq_gpio=NULL;
		return r;
	}
	if((r=gpiod_direction_input(sc->irq_gpio))!=0||(r=gpiod_to_irq(sc->irq_gpio,&sc->irq))!=0)return r;
	if((r=irq_set_type(sc->irq,IRQ_TYPE_EDGE_FALLING))!=0&&r!=ENOTSUP)return r;
	return 0;
}

static int sc96231_cleanup(sc96231_device*sc){
	int r;
	if(sc->irq_registered){
		if((r=irq_unregister_handler(sc->irq,sc96231_irq_handler,sc))!=0&&r!=ENOENT)return r;
		sc->irq_registered=false;
	}
	for(unsigned i=0;i<SC96231_HALLS;i++)if(sc->halls[i].irq_registered){
		if((r=irq_unregister_handler(sc->halls[i].irq,sc96231_hall_irq,sc))!=0&&r!=ENOENT)return r;
		sc->halls[i].irq_registered=false;
	}
	if(sc->worker){
		__atomic_store_n(&sc->stopping,true,__ATOMIC_RELEASE);
		complete_all(&sc->event);
		if(sc->worker_started){
			do{
				r=task_join(sc->worker,NULL);
			}while(r==EINTR);
			if(r)return r;
		}else task_free(sc->worker);
		sc->worker=NULL;
		sc->worker_started=false;
	}
	if(sc->psy){
		if((r=power_supply_unregister(sc->psy))!=0)return r;
		sc->psy=NULL;
	}
	if(sc->txon)sc96231_power_off(sc);
	for(unsigned i=0;i<SC96231_HALLS;i++)sc96231_release_gpio(&sc->halls[i].gpio);
	sc96231_release_gpio(&sc->irq_gpio);
	sc96231_release_gpio(&sc->txon);
	sc96231_release_gpio(&sc->boost);
	sc96231_release_gpio(&sc->lpnen);
	return 0;
}

static int sc96231_probe(i2c_client*client,const i2c_device_id*id){
	power_supply_config config;
	sc96231_device*sc;
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter||!client->adapter->dev))return EINVAL;
	if(unlikely(!(sc=zalloc(sizeof(*sc)))))return ENOMEM;
	sc->client=client;
	sc->dev=(device){
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	snprintf(sc->dev.id,sizeof(sc->dev.id),"sc96231-%d-%02x",client->adapter->nr,client->addr);
	mutex_init(&sc->lock,"sc96231");
	completion_init(&sc->event,"sc96231-event");
	r=of_is_compatible(&client->of_node,"sc,sc96231-wireless-charger")?
		pinctrl_select_state(&sc->dev,"wls_int_pull_up"):pinctrl_apply_default(&sc->dev);
	if(r&&r!=ENOENT)goto fail;
	/* The coil stays unpowered until asked for, as the firmware leaves it. */
	if((r=sc96231_output(sc,&sc->boost,"reverse-boost","sc96231-boost",false,false))!=0)goto fail;
	if((r=sc96231_output(sc,&sc->lpnen,"lp-nen","sc96231-lp-nen",false,false))!=0)goto fail;
	if((r=sc96231_output(sc,&sc->txon,"reverse-txon","sc96231-txon",false,true))!=0)goto fail;
	sc->desc=(power_supply_desc){
		.name="sc96231-wireless-tx",
		.type=POWER_SUPPLY_TYPE_WIRELESS,
		.properties=sc96231_properties,
		.num_properties=ARRAY_SIZE(sc96231_properties),
		.get_property=sc96231_get_property,
		.set_property=sc96231_set_property,
		.property_is_writeable=sc96231_property_is_writeable,
	};
	config=(power_supply_config){
		.dev=client->adapter->dev,
		.of_node=&client->of_node,
		.driver_data=sc,
	};
	if(!(sc->psy=power_supply_register(client->adapter->dev,&sc->desc,&config))){
		r=errno?:EIO;
		goto fail;
	}
	sc->worker=task_create_kernel_ex("sc96231",sc96231_worker,sc,TASK_PRIORITY_DEFAULT,false);
	if(!sc->worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=sc96231_get_irq(sc))==0){
		if((r=irq_register(sc->irq,sc96231_irq_handler,sc,"sc96231"))!=0)goto fail;
		sc->irq_registered=true;
	}else if(r!=ENOENT)goto fail;
	if((r=sc96231_get_halls(sc))!=0)goto fail;
	if((r=task_start(sc->worker))!=0)goto fail;
	sc->worker_started=true;
	if(sc->irq_registered)irq_enable(sc->irq);
	for(unsigned i=0;i<SC96231_HALLS;i++)if(sc->halls[i].irq_registered)irq_enable(sc->halls[i].irq);
	client->data=sc;
	dev_info(&sc->dev,"Southchip SC96231 wireless transmitter, dock sensors %#x",sc->hall_levels);
	return 0;
fail:
	if(sc96231_cleanup(sc)!=0){
		client->data=sc;
		return 0;
	}
	free(sc);
	return r;
}

static int sc96231_remove(i2c_client*client){
	sc96231_device*sc=client?client->data:NULL;
	int r;
	if(!sc)return 0;
	if((r=sc96231_cleanup(sc))!=0)return r;
	client->data=NULL;
	free(sc);
	return 0;
}

static const i2c_device_id sc96231_ids[]={
	{"sc96231",0},
	{{0},0},
};
#endif
static const of_match sc96231_matches[]={
	{"southchip,sc96231",NULL},
	{"sc,sc96231-wireless-charger",NULL},
	{NULL,NULL},
};
#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(sc96231_acpi,sc96231_matches,false);
#else
extern const struct driver_acpi_ops sc96231_acpi;

static i2c_driver sc96231_driver={
	.acpi=&sc96231_acpi,
	.name="sc96231-charger",
	.id_table=sc96231_ids,
	.of_match_table=sc96231_matches,
	.probe=sc96231_probe,
	.remove=sc96231_remove,
};

static void sc96231_init(void){
	int r=i2c_register_driver(&sc96231_driver);
	if(r&&r!=EEXIST)log_warn("I2C registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(sc96231_init);
INITDATA(sc96231_driver,INITDATA_I2C_DRIVER,&sc96231_driver);
#endif
