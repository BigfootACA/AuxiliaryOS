/* SPDX-License-Identifier: GPL-2.0-only */
/* Southchip SC8541 charge pump, adapted from Linux mainline. */

#define TAG "sc8541"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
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
#include<kernel/power/sc8541.h>

#define SC8541_REG_VBAT_OVP   0x00
#define SC8541_REG_IBAT_OCP   0x02
#define SC8541_REG_VBUS_OVP   0x06
#define SC8541_REG_IBUS_OCP   0x08
#define SC8541_REG_CONVERTER  0x0f
#define SC8541_REG_STAT1      0x17
#define SC8541_REG_FLAG1      0x18
#define SC8541_REG_DEVICE_ID  0x22
#define SC8541_REG_ADC        0x25
#define SC8541_REG_ACDRV      0x40
#define SC8541_FLAG_COUNT     5U
#define SC8541_DEVICE_ID      0x41
#define SC8541_RESET          BIT(7)
#define SC8541_CHG_EN         BIT(4)
#define SC8541_CP_SWITCHING   BIT(6)
#define SC8541_ACDRV_MANUAL   BIT(6)
#define SC8541_ACDRV_OVPGATE  BIT(5)
#define SC8541_RESET_MS       10U
#define SC8541_VBAT_OVP_MIN_MV  3840
#define SC8541_VBAT_OVP_MAX_MV  5110
#define SC8541_VBAT_OVP_STEP_MV 10
#define SC8541_IBAT_OCP_MAX_MA  12700
#define SC8541_IBAT_OCP_STEP_MA 100
#define SC8541_VBUS_OVP_MIN_MV  7000
#define SC8541_VBUS_OVP_MAX_MV  13350
#define SC8541_VBUS_OVP_STEP_MV 50
#define SC8541_IBUS_OCP_MIN_MA  1000
#define SC8541_IBUS_OCP_MAX_MA  8000
#define SC8541_IBUS_OCP_STEP_MA 250

enum sc8541_adc_channel{
	SC8541_ADC_IBUS,SC8541_ADC_VBUS,SC8541_ADC_VAC1,SC8541_ADC_VAC2,SC8541_ADC_VOUT,
	SC8541_ADC_VBAT,SC8541_ADC_IBAT,SC8541_ADC_TSBUS,SC8541_ADC_TSBAT,SC8541_ADC_TDIE,
	SC8541_ADC_COUNT,
};

static const struct{int mul,div;}sc8541_adc_scale[SC8541_ADC_COUNT]={
	[SC8541_ADC_IBUS]={25,10},
	[SC8541_ADC_VBUS]={375,100},
	[SC8541_ADC_VAC1]={5,1},
	[SC8541_ADC_VAC2]={5,1},
	[SC8541_ADC_VOUT]={125,100},
	[SC8541_ADC_VBAT]={125,100},
	[SC8541_ADC_IBAT]={3125,1000},
	[SC8541_ADC_TSBUS]={9766,100000},
	[SC8541_ADC_TSBAT]={9766,100000},
	[SC8541_ADC_TDIE]={5,1},
};

typedef struct sc8541_field{
	uint8_t reg,mask,value;
}sc8541_field;

/* Protections armed at 4.8 V/13 V/7 A, watchdog off, converter stopped, ADC running. */
static const sc8541_field sc8541_defaults[]={
	{0x00,0xff,0x60},{0x01,0xff,0xcc},{0x02,0x80,0x00},{0x03,0x80,0x80},
	{0x05,0x80,0x00},{0x06,0x7f,0x78},{0x07,0x80,0x80},{0x08,0x9f,0x18},
	{0x0a,0x8c,0x0c},{0x0e,0xfc,0x6c},{0x12,0x80,0x00},{0x10,0x04,0x04},
	{0x0f,0x30,0x00},{0x23,0xc0,0x80},
};

typedef struct sc8541_flag{
	uint8_t index,mask;
	const char*name;
}sc8541_flag;

static const sc8541_flag sc8541_flags[]={
	{0,BIT(1),"VBUS OVP"},{0,BIT(4),"IBAT OCP"},{0,BIT(5),"VOUT OVP"},{0,BIT(7),"VBAT OVP"},
	{1,BIT(5),"IBUS UCP"},{1,BIT(7),"IBUS OCP"},{2,BIT(6),"VAC2 OVP"},{2,BIT(7),"VAC1 OVP"},
	{3,BIT(0),"watchdog timeout"},{3,BIT(2),"thermal shutdown"},{3,BIT(6),"soft start timeout"},
};

typedef struct sc8541_device{
	device dev;
	i2c_client*client;
	power_supply*psy;
	power_supply_desc desc;
	gpio_desc*irq_gpio;
	task*worker;
	completion irq_event;
	mutex lock;
	unsigned irq;
	uint8_t saved_acdrv;
	bool irq_registered;
	bool worker_started;
	bool stopping;
	bool gate_on;
}sc8541_device;

static mutex sc8541_registry_lock=mutex_initiator("sc8541-registry");
static sc8541_device*sc8541_pump;

static int sc8541_read_block(sc8541_device*sc,uint8_t reg,uint8_t*buffer,uint16_t length){
	i2c_msg messages[2]={
		{.addr=sc->client->addr,.flags=0,.len=1,.buf=&reg},
		{.addr=sc->client->addr,.flags=I2C_M_RD,.len=length,.buf=buffer},
	};
	int done=0;
	return i2c_transfer(sc->client->adapter,messages,2,&done);
}

static int sc8541_read(sc8541_device*sc,uint8_t reg,uint8_t*value){
	return i2c_smbus_read_byte_data(sc->client,reg,value);
}

static int sc8541_update(sc8541_device*sc,uint8_t reg,uint8_t mask,uint8_t value){
	uint8_t current;
	int r;
	if(mask==0xff)return i2c_smbus_write_byte_data(sc->client,reg,value);
	if((r=sc8541_read(sc,reg,&current))!=0)return r;
	return i2c_smbus_write_byte_data(sc->client,reg,(uint8_t)((current&~mask)|(value&mask)));
}

static int sc8541_adc_read(sc8541_device*sc,enum sc8541_adc_channel channel,int*value){
	uint8_t raw[2];
	int r;
	if((r=sc8541_read_block(sc,(uint8_t)(SC8541_REG_ADC+channel*2U),raw,sizeof(raw)))!=0)return r;
	*value=(((int)raw[0]<<8)|raw[1])*sc8541_adc_scale[channel].mul/sc8541_adc_scale[channel].div;
	return 0;
}

static int sc8541_health(sc8541_device*sc,int*health){
	uint8_t flags[SC8541_FLAG_COUNT];
	int r;
	if((r=sc8541_read_block(sc,SC8541_REG_FLAG1,flags,sizeof(flags)))!=0)return r;
	if(flags[3]&BIT(2))*health=POWER_SUPPLY_HEALTH_OVERHEAT;
	else if(flags[0]&(BIT(1)|BIT(7)))*health=POWER_SUPPLY_HEALTH_OVERVOLTAGE;
	else if(flags[0]&BIT(4))*health=POWER_SUPPLY_HEALTH_OVERCURRENT;
	else *health=POWER_SUPPLY_HEALTH_GOOD;
	return 0;
}

static const enum power_supply_property sc8541_properties[]={
	POWER_SUPPLY_PROP_MANUFACTURER,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_CHARGE_TYPE,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
};

static unsigned sc8541_value_to_reg(int value,int minimum,int maximum,int step){
	value/=1000;
	if(value<minimum)value=minimum;
	if(value>maximum)value=maximum;
	return (unsigned)((value-minimum)/step);
}

static int sc8541_get_property(power_supply*psy,enum power_supply_property property,union power_supply_propval*value){
	sc8541_device*sc=power_supply_get_drvdata(psy);
	uint8_t reg;
	int raw,r;
	if(unlikely(!sc||!value))return EINVAL;
	switch(property){
		case POWER_SUPPLY_PROP_MANUFACTURER:
			value->strval="Southchip";
			return 0;
		case POWER_SUPPLY_PROP_MODEL_NAME:
			value->strval="SC8541";
			return 0;
		case POWER_SUPPLY_PROP_ONLINE:
		case POWER_SUPPLY_PROP_STATUS:
		case POWER_SUPPLY_PROP_CHARGE_TYPE:
			if((r=sc8541_read(sc,SC8541_REG_STAT1,&reg))!=0)return r;
			reg&=SC8541_CP_SWITCHING;
			if(property==POWER_SUPPLY_PROP_ONLINE)value->intval=!!reg;
			else if(property==POWER_SUPPLY_PROP_STATUS)
				value->intval=reg?POWER_SUPPLY_STATUS_CHARGING:POWER_SUPPLY_STATUS_NOT_CHARGING;
			else value->intval=reg?POWER_SUPPLY_CHARGE_TYPE_FAST:POWER_SUPPLY_CHARGE_TYPE_NONE;
			return 0;
		case POWER_SUPPLY_PROP_HEALTH:
			return sc8541_health(sc,&value->intval);
		case POWER_SUPPLY_PROP_TEMP:
			return sc8541_adc_read(sc,SC8541_ADC_TDIE,&value->intval);
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:
			if((r=sc8541_adc_read(sc,SC8541_ADC_VBUS,&raw))==0)value->intval=raw*1000;
			return r;
		case POWER_SUPPLY_PROP_CURRENT_NOW:
			if((r=sc8541_adc_read(sc,SC8541_ADC_IBUS,&raw))==0)value->intval=raw*1000;
			return r;
		case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
			if((r=sc8541_read(sc,SC8541_REG_VBUS_OVP,&reg))==0)
				value->intval=(SC8541_VBUS_OVP_MIN_MV+(reg&0x7f)*SC8541_VBUS_OVP_STEP_MV)*1000;
			return r;
		case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
			if((r=sc8541_read(sc,SC8541_REG_IBUS_OCP,&reg))==0)
				value->intval=(SC8541_IBUS_OCP_MIN_MA+(reg&0x1f)*SC8541_IBUS_OCP_STEP_MA)*1000;
			return r;
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX:
			if((r=sc8541_read(sc,SC8541_REG_VBAT_OVP,&reg))==0)
				value->intval=(SC8541_VBAT_OVP_MIN_MV+(reg&0x7f)*SC8541_VBAT_OVP_STEP_MV)*1000;
			return r;
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
			if((r=sc8541_read(sc,SC8541_REG_IBAT_OCP,&reg))==0)
				value->intval=(reg&0x7f)*SC8541_IBAT_OCP_STEP_MA*1000;
			return r;
		default:return ENOTSUP;
	}
}

static int sc8541_set_locked(sc8541_device*sc,enum power_supply_property property,int value){
	switch(property){
		case POWER_SUPPLY_PROP_ONLINE:
			return sc8541_update(sc,SC8541_REG_CONVERTER,SC8541_CHG_EN,value?SC8541_CHG_EN:0);
		case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
			return sc8541_update(sc,SC8541_REG_VBUS_OVP,0x7f,(uint8_t)sc8541_value_to_reg(
				value,SC8541_VBUS_OVP_MIN_MV,SC8541_VBUS_OVP_MAX_MV,SC8541_VBUS_OVP_STEP_MV
			));
		case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
			return sc8541_update(sc,SC8541_REG_IBUS_OCP,0x1f,(uint8_t)sc8541_value_to_reg(
				value,SC8541_IBUS_OCP_MIN_MA,SC8541_IBUS_OCP_MAX_MA,SC8541_IBUS_OCP_STEP_MA
			));
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
			return sc8541_update(sc,SC8541_REG_VBAT_OVP,0x7f,(uint8_t)sc8541_value_to_reg(
				value,SC8541_VBAT_OVP_MIN_MV,SC8541_VBAT_OVP_MAX_MV,SC8541_VBAT_OVP_STEP_MV
			));
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
			return sc8541_update(sc,SC8541_REG_IBAT_OCP,0x7f,(uint8_t)sc8541_value_to_reg(
				value,0,SC8541_IBAT_OCP_MAX_MA,SC8541_IBAT_OCP_STEP_MA
			));
		default:return ENOTSUP;
	}
}

static int sc8541_set_property(power_supply*psy,enum power_supply_property property,const union power_supply_propval*value){
	sc8541_device*sc=power_supply_get_drvdata(psy);
	int r;
	if(unlikely(!sc||!value))return EINVAL;
	if((r=mutex_lock(&sc->lock))!=0)return r;
	r=sc8541_set_locked(sc,property,value->intval);
	mutex_unlock(&sc->lock);
	if(!r)power_supply_changed(psy);
	return r;
}

static int sc8541_property_is_writeable(power_supply*psy,enum power_supply_property property){
	(void)psy;
	switch(property){
		case POWER_SUPPLY_PROP_ONLINE:
		case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
		case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
			return 1;
		default:return 0;
	}
}

static void sc8541_report_flags(sc8541_device*sc){
	uint8_t flags[SC8541_FLAG_COUNT];
	int r;
	if((r=sc8541_read_block(sc,SC8541_REG_FLAG1,flags,sizeof(flags)))!=0){
		dev_warn(&sc->dev,"flag read failed: %s",strerror(r));
		return;
	}
	for(size_t i=0;i<ARRAY_SIZE(sc8541_flags);i++)
		if(flags[sc8541_flags[i].index]&sc8541_flags[i].mask)
			dev_warn(&sc->dev,"%s",sc8541_flags[i].name);
	if(sc->psy)power_supply_changed(sc->psy);
}

static bool sc8541_irq_handler(unsigned irq,void*argument){
	sc8541_device*sc=argument;
	if(!sc||irq!=sc->irq)return false;
	complete(&sc->irq_event);
	return true;
}

static int sc8541_worker(void*argument){
	sc8541_device*sc=argument;
	for(;;){
		int r;
		do{
			r=wait_for_completion_handoff(&sc->irq_event);
		}while(r==EINTR);
		if(__atomic_load_n(&sc->stopping,__ATOMIC_ACQUIRE))break;
		if(r)continue;
		if(mutex_lock(&sc->lock)!=0)continue;
		sc8541_report_flags(sc);
		mutex_unlock(&sc->lock);
	}
	return 0;
}

int sc8541_set_reverse_gate(bool enable){
	sc8541_device*sc;
	int r;
	if((r=mutex_lock(&sc8541_registry_lock))!=0)return r;
	if(!(sc=sc8541_pump)){
		mutex_unlock(&sc8541_registry_lock);
		return ENODEV;
	}
	if((r=mutex_lock(&sc->lock))!=0){
		mutex_unlock(&sc8541_registry_lock);
		return r;
	}
	if(enable!=sc->gate_on){
		if(enable){
			if((r=sc8541_read(sc,SC8541_REG_ACDRV,&sc->saved_acdrv))==0&&
				(r=sc8541_update(sc,SC8541_REG_ACDRV,SC8541_ACDRV_MANUAL,SC8541_ACDRV_MANUAL))==0&&
				(r=sc8541_update(sc,SC8541_REG_ACDRV,SC8541_ACDRV_OVPGATE,SC8541_ACDRV_OVPGATE))==0
			)sc->gate_on=true;
			else (void)sc8541_update(sc,SC8541_REG_ACDRV,SC8541_ACDRV_MANUAL|SC8541_ACDRV_OVPGATE,sc->saved_acdrv);
		}else if((r=sc8541_update(sc,SC8541_REG_ACDRV,SC8541_ACDRV_MANUAL|SC8541_ACDRV_OVPGATE,sc->saved_acdrv))==0)
			sc->gate_on=false;
	}
	mutex_unlock(&sc->lock);
	mutex_unlock(&sc8541_registry_lock);
	return r;
}

static int sc8541_hw_init(sc8541_device*sc){
	int r;
	if((r=sc8541_update(sc,SC8541_REG_CONVERTER,SC8541_RESET,SC8541_RESET))!=0)return r;
	msleep(SC8541_RESET_MS);
	for(size_t i=0;i<ARRAY_SIZE(sc8541_defaults);i++){
		const sc8541_field*field=&sc8541_defaults[i];
		if((r=sc8541_update(sc,field->reg,field->mask,field->value))!=0)return r;
	}
	return 0;
}

static int sc8541_get_irq(sc8541_device*sc){
	irq_type type=IRQ_TYPE_EDGE_FALLING;
	int r;
	if(!of_irq_get(&sc->dev.of,0,&sc->irq,&type)){
		if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(sc->irq,type))!=0&&r!=ENOTSUP)return r;
		return 0;
	}
	errno=0;
	if(!(sc->irq_gpio=gpiod_get_optional(&sc->dev,"cp-int",0)))return errno&&errno!=ENOENT&&errno!=ENODEV?errno:ENOENT;
	if((r=gpiod_request(sc->irq_gpio,"sc8541-irq"))!=0){
		gpiod_put(sc->irq_gpio);
		sc->irq_gpio=NULL;
		return r;
	}
	if((r=gpiod_direction_input(sc->irq_gpio))!=0||(r=gpiod_to_irq(sc->irq_gpio,&sc->irq))!=0)return r;
	if((r=irq_set_type(sc->irq,IRQ_TYPE_EDGE_FALLING))!=0&&r!=ENOTSUP)return r;
	return 0;
}

static int sc8541_cleanup(sc8541_device*sc){
	int r;
	if(sc->irq_registered){
		if((r=irq_unregister_handler(sc->irq,sc8541_irq_handler,sc))!=0&&r!=ENOENT)return r;
		sc->irq_registered=false;
	}
	if(sc->worker){
		__atomic_store_n(&sc->stopping,true,__ATOMIC_RELEASE);
		complete_all(&sc->irq_event);
		if(sc->worker_started){
			do{
				r=task_join(sc->worker,NULL);
			}while(r==EINTR);
			if(r)return r;
		}else task_free(sc->worker);
		sc->worker=NULL;
		sc->worker_started=false;
	}
	if((r=mutex_lock(&sc8541_registry_lock))!=0)return r;
	if(sc8541_pump==sc)sc8541_pump=NULL;
	mutex_unlock(&sc8541_registry_lock);
	if(sc->psy){
		if((r=power_supply_unregister(sc->psy))!=0)return r;
		sc->psy=NULL;
	}
	if(sc->irq_gpio){
		gpiod_free(sc->irq_gpio);
		gpiod_put(sc->irq_gpio);
		sc->irq_gpio=NULL;
	}
	return 0;
}

static int sc8541_probe(i2c_client*client,const i2c_device_id*id){
	power_supply_config config;
	sc8541_device*sc;
	uint8_t device_id;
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
	snprintf(sc->dev.id,sizeof(sc->dev.id),"sc8541-%d-%02x",client->adapter->nr,client->addr);
	mutex_init(&sc->lock,"sc8541");
	completion_init(&sc->irq_event,"sc8541-irq");
	if((r=pinctrl_apply_default(&sc->dev))!=0&&r!=ENOENT)goto fail;
	if((r=sc8541_read(sc,SC8541_REG_DEVICE_ID,&device_id))!=0)goto fail;
	if(device_id!=SC8541_DEVICE_ID){
		dev_warn(&sc->dev,"unexpected device ID %#x",device_id);
		r=ENODEV;
		goto fail;
	}
	if((r=sc8541_hw_init(sc))!=0)goto fail;
	sc->desc=(power_supply_desc){
		.name="sc8541-charge-pump",
		.type=POWER_SUPPLY_TYPE_MAINS,
		.properties=sc8541_properties,
		.num_properties=ARRAY_SIZE(sc8541_properties),
		.get_property=sc8541_get_property,
		.set_property=sc8541_set_property,
		.property_is_writeable=sc8541_property_is_writeable,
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
	if((r=sc8541_get_irq(sc))==0){
		sc->worker=task_create_kernel_ex("sc8541-irq",sc8541_worker,sc,TASK_PRIORITY_DEFAULT,false);
		if(!sc->worker){
			r=errno?:ENOMEM;
			goto fail;
		}
		if((r=irq_register(sc->irq,sc8541_irq_handler,sc,"sc8541"))!=0)goto fail;
		sc->irq_registered=true;
		if((r=task_start(sc->worker))!=0)goto fail;
		sc->worker_started=true;
		irq_enable(sc->irq);
	}else if(r!=ENOENT)goto fail;
	if((r=mutex_lock(&sc8541_registry_lock))!=0)goto fail;
	if(!sc8541_pump)sc8541_pump=sc;
	mutex_unlock(&sc8541_registry_lock);
	client->data=sc;
	dev_info(&sc->dev,"Southchip SC8541 charge pump%s",sc->irq_registered?" with IRQ":"");
	return 0;
fail:
	if(sc8541_cleanup(sc)!=0){
		client->data=sc;
		return 0;
	}
	free(sc);
	return r;
}

static int sc8541_remove(i2c_client*client){
	sc8541_device*sc=client?client->data:NULL;
	int r;
	if(!sc)return 0;
	(void)sc8541_set_reverse_gate(false);
	if(mutex_lock(&sc->lock)==0){
		(void)sc8541_update(sc,SC8541_REG_CONVERTER,SC8541_CHG_EN,0);
		mutex_unlock(&sc->lock);
	}
	if((r=sc8541_cleanup(sc))!=0)return r;
	client->data=NULL;
	free(sc);
	return 0;
}

static const i2c_device_id sc8541_ids[]={
	{"sc8541",0},
	{{0},0},
};
static const of_match sc8541_matches[]={
	{"southchip,sc8541",NULL},
	{"sc8541_master",NULL},
	{NULL,NULL},
};
static i2c_driver sc8541_driver={
	.name="sc8541-charger",
	.id_table=sc8541_ids,
	.of_match_table=sc8541_matches,
	.probe=sc8541_probe,
	.remove=sc8541_remove,
};

static void sc8541_init(void){
	int r=i2c_register_driver(&sc8541_driver);
	if(r&&r!=EEXIST)log_warn("I2C registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(sc8541_init);
