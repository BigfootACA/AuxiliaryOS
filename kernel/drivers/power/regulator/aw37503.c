/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Awinic AW37503 LCD bias (positive and negative outputs), adapted from
 * Linux drivers/regulator/aw37503-regulator.c.
 *
 * Besides "awinic,aw37503", the chip binds to the downstream "bias" node,
 * which names no chip: the vendor display driver tells its candidates apart
 * by an id field and powers the panel through it by name, so no consumer
 * references the outputs. There each output is switched by the node's
 * enp/enn pin states, the vendor's voltage table is written first, and both
 * outputs stay on as the vendor leaves them while the panel is in use.
 */

#define TAG "aw37503"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/power/regulator.h>

#define AW37503_REG_VPOS           0x00U
#define AW37503_REG_VNEG           0x01U
#define AW37503_REG_APPS           0x03U
#define AW37503_REG_CONTROL        0x04U

#define AW37503_VOUT_MASK          0x1fU
#define AW37503_VOUT_N_VOLTAGE     0x15U
#define AW37503_VOUT_VMIN          4000000U
#define AW37503_VOUT_STEP          100000U

#define AW37503_REGULATOR_ID_VPOS  0
#define AW37503_REGULATOR_ID_VNEG  1
#define AW37503_MAX_REGULATORS     2

/* The vendor's id field and voltage table for the downstream binding. */
#define AW37503_DOWNSTREAM_ID_MASK 0x03U
#define AW37503_DOWNSTREAM_ID      0x01U
static const uint8_t aw37503_downstream_tbl[][2]={
	{AW37503_REG_VPOS,0x15},
	{AW37503_REG_VNEG,0x12},
	{AW37503_REG_APPS,0x43},
	{AW37503_REG_CONTROL,0x09},
};

/* The vendor waits this long between the positive and the negative enable. */
#define AW37503_DOWNSTREAM_ENABLE_MS 5U

typedef struct aw37503_regulator aw37503_regulator;

typedef struct aw37503_reg_pdata{
	aw37503_regulator*chip;
	gpio_desc*en_gpiod;
	bool gpio_requested;
	int ena_gpio_state;
	const char*active_state;
	const char*sleep_state;
	regulator_desc desc;
	regulator_dev*rdev;
	of_node node;
	char name[48];
}aw37503_reg_pdata;

struct aw37503_regulator{
	i2c_client*client;
	device dev;
	aw37503_reg_pdata reg_pdata[AW37503_MAX_REGULATORS];
	bool downstream;
};

static int aw37503_regulator_enable(regulator_dev*rdev){
	aw37503_reg_pdata*rpdata=regulator_get_drvdata(rdev);
	int r;
	if(rpdata->active_state){
		r=pinctrl_select_state(&rpdata->chip->dev,rpdata->active_state);
		if(r)return r;
		rpdata->ena_gpio_state=1;
		msleep(AW37503_DOWNSTREAM_ENABLE_MS);
		return 0;
	}
	if(rpdata->en_gpiod){
		r=gpiod_direction_output(rpdata->en_gpiod,true);
		if(r)return r;
		rpdata->ena_gpio_state=1;
	}
	return 0;
}

static int aw37503_regulator_disable(regulator_dev*rdev){
	aw37503_reg_pdata*rpdata=regulator_get_drvdata(rdev);
	int r;
	if(rpdata->sleep_state){
		r=pinctrl_select_state(&rpdata->chip->dev,rpdata->sleep_state);
		if(r)return r;
		rpdata->ena_gpio_state=0;
		return 0;
	}
	if(rpdata->en_gpiod){
		r=gpiod_direction_output(rpdata->en_gpiod,false);
		if(r)return r;
		rpdata->ena_gpio_state=0;
	}
	return 0;
}

static int aw37503_regulator_is_enabled(regulator_dev*rdev){
	aw37503_reg_pdata*rpdata=regulator_get_drvdata(rdev);
	if(rpdata->en_gpiod||rpdata->active_state)return rpdata->ena_gpio_state;
	return 1;
}

static uint8_t aw37503_vsel_reg(aw37503_reg_pdata*rpdata){
	return rpdata==&rpdata->chip->reg_pdata[AW37503_REGULATOR_ID_VPOS]?AW37503_REG_VPOS:AW37503_REG_VNEG;
}

static int aw37503_get_voltage_sel(regulator_dev*rdev){
	aw37503_reg_pdata*rpdata=regulator_get_drvdata(rdev);
	uint8_t value;
	int r;
	r=i2c_smbus_read_byte_data(rpdata->chip->client,aw37503_vsel_reg(rpdata),&value);
	if(r)return -r;
	return value&AW37503_VOUT_MASK;
}

static int aw37503_set_voltage_sel(regulator_dev*rdev,unsigned selector){
	aw37503_reg_pdata*rpdata=regulator_get_drvdata(rdev);
	uint8_t reg=aw37503_vsel_reg(rpdata);
	uint8_t value;
	int r;
	if(selector>=AW37503_VOUT_N_VOLTAGE)return EINVAL;
	r=i2c_smbus_read_byte_data(rpdata->chip->client,reg,&value);
	if(r)return r;
	value=(uint8_t)((value&~AW37503_VOUT_MASK)|selector);
	return i2c_smbus_write_byte_data(rpdata->chip->client,reg,value);
}

static const regulator_ops aw37503_regulator_ops={
	.enable=aw37503_regulator_enable,
	.disable=aw37503_regulator_disable,
	.is_enabled=aw37503_regulator_is_enabled,
	.get_voltage_sel=aw37503_get_voltage_sel,
	.set_voltage_sel=aw37503_set_voltage_sel,
};

static const char*const aw37503_of_names[AW37503_MAX_REGULATORS]={"outp","outn"};
static const char*const aw37503_active_states[AW37503_MAX_REGULATORS]={"enp_active","enn_active"};
static const char*const aw37503_sleep_states[AW37503_MAX_REGULATORS]={"enp_sleep","enn_sleep"};

static int aw37503_of_parse_cb(aw37503_regulator*chip,aw37503_reg_pdata*rpdata,int id){
	fdt tree=of_node_get_fdt(&chip->client->of_node);
	device child;
	int node;
	int r;
	if(chip->downstream){
		/* No consumer can name a downstream output: give them no node. */
		rpdata->active_state=aw37503_active_states[id];
		rpdata->sleep_state=aw37503_sleep_states[id];
		return 0;
	}
	if(!tree)return ENODEV;
	node=fdt_subnode_offset(tree,chip->client->of_node.node,aw37503_of_names[id]);
	if(node<0)return ENOENT;
	rpdata->node=chip->client->of_node;
	rpdata->node.node=node;
	rpdata->node.match=NULL;
	child=(device){.parent=chip->dev.parent,.of=rpdata->node,.status=DEVICE_STARTED};
	snprintf(child.id,sizeof(child.id),"%s-%s",chip->dev.id,aw37503_of_names[id]);
	errno=0;
	rpdata->en_gpiod=gpiod_get_optional(&child,"enable",0);
	if(!rpdata->en_gpiod){
		r=errno;
		/* Ignore the error other than probe defer */
		if(r==EPROBE_DEFER)return r;
		return 0;
	}
	r=gpiod_request(rpdata->en_gpiod,"aw37503-enable");
	if(r)return r;
	rpdata->gpio_requested=true;
	return gpiod_direction_output(rpdata->en_gpiod,false);
}

static int aw37503_downstream_setup(aw37503_regulator*chip){
	uint8_t id;
	int r;
	r=i2c_smbus_read_byte_data(chip->client,AW37503_REG_CONTROL,&id);
	if(r||(id&AW37503_DOWNSTREAM_ID_MASK)!=AW37503_DOWNSTREAM_ID){
		if(!r)dev_dbg(&chip->dev,"Unknown bias id 0x%02x",id);
		return ENODEV;
	}
	for(size_t i=0;i<ARRAY_SIZE(aw37503_downstream_tbl);i++){
		r=i2c_smbus_write_byte_data(chip->client,aw37503_downstream_tbl[i][0],aw37503_downstream_tbl[i][1]);
		if(r)return r;
	}
	return 0;
}

/*
 * A downstream bias is bound once its outputs are on, as the panel relies on
 * them without naming them: until the enp/enn pins can be switched, the probe
 * defers instead of publishing outputs the regulator core would only mark as
 * deferred.
 */
static int aw37503_downstream_switch_on(aw37503_regulator*chip){
	int r;
	for(int id=0;id<AW37503_MAX_REGULATORS;id++){
		r=pinctrl_select_state(&chip->dev,aw37503_active_states[id]);
		if(r)return r;
		msleep(AW37503_DOWNSTREAM_ENABLE_MS);
	}
	return 0;
}

/*
 * A rail that cannot unregister (an always-on output still counts its own
 * enable) stays with its pin and the chip: its regulator points into them.
 */
static int aw37503_release(aw37503_regulator*chip){
	int first=0;
	for(int id=AW37503_MAX_REGULATORS-1;id>=0;id--){
		aw37503_reg_pdata*rpdata=&chip->reg_pdata[id];
		int r=rpdata->rdev?regulator_unregister(rpdata->rdev):0;
		if(r){
			if(!first)first=r;
			continue;
		}
		rpdata->rdev=NULL;
		if(rpdata->gpio_requested)gpiod_free(rpdata->en_gpiod);
		if(rpdata->en_gpiod)gpiod_put(rpdata->en_gpiod);
		rpdata->en_gpiod=NULL;
		rpdata->gpio_requested=false;
	}
	return first;
}

static int aw37503_probe(i2c_client*client,const i2c_device_id*id_entry){
	static const of_node no_node;
	aw37503_regulator*chip;
	regulator_config config;
	int r;
	(void)id_entry;
	if(unlikely(!client||client->data||!client->adapter||!client->adapter->dev))return EINVAL;
	chip=zalloc(sizeof(*chip));
	if(unlikely(!chip))return ENOMEM;
	chip->client=client;
	chip->dev=(device){
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	snprintf(chip->dev.id,sizeof(chip->dev.id),"aw37503-%d-%02x",client->adapter->nr,client->addr);
	chip->downstream=of_is_compatible(&client->of_node,"bias");
	if(chip->downstream){
		r=aw37503_downstream_setup(chip);
		if(r)goto fail;
		r=aw37503_downstream_switch_on(chip);
		if(r)goto fail;
	}
	for(int id=0;id<AW37503_MAX_REGULATORS;++id){
		aw37503_reg_pdata*rpdata=&chip->reg_pdata[id];
		rpdata->chip=chip;
		r=aw37503_of_parse_cb(chip,rpdata,id);
		if(r==ENOENT)continue;
		if(r)goto fail;
		snprintf(rpdata->name,sizeof(rpdata->name),"aw37503-%d-%02x-%s",client->adapter->nr,client->addr,aw37503_of_names[id]);
		rpdata->desc=(regulator_desc){
			.name=rpdata->name,
			.ops=&aw37503_regulator_ops,
			.n_voltages=AW37503_VOUT_N_VOLTAGE,
			.min_uV=AW37503_VOUT_VMIN,
			.uV_step=AW37503_VOUT_STEP,
		};
		config=(regulator_config){
			.dev=&chip->dev,
			.of_node=chip->downstream?&no_node:&rpdata->node,
			.supply_of_node=&client->of_node,
			.driver_data=rpdata,
			.constraints.always_on=chip->downstream,
		};
		errno=0;
		rpdata->rdev=regulator_register(&rpdata->desc,&config);
		if(!rpdata->rdev){
			r=errno?:EIO;
			dev_err(&chip->dev,"Failed to register regulator %s: %s",rpdata->name,strerror(r));
			goto fail;
		}
	}
	client->data=chip;
	dev_info(&chip->dev,"AW37503 LCD bias%s",chip->downstream?", outputs on":"");
	return 0;
fail:
	/* a rail left registered still points into the chip: keep it */
	if(!aw37503_release(chip))free(chip);
	return r;
}

static int aw37503_remove(i2c_client*client){
	aw37503_regulator*chip=client?client->data:NULL;
	int r;
	if(!chip)return 0;
	if((r=aw37503_release(chip))!=0)return r;
	client->data=NULL;
	free(chip);
	return 0;
}

static const of_match aw37503_of_match[]={
	{"awinic,aw37503",NULL},
	{"bias",NULL},
	{NULL,NULL},
};

static const i2c_device_id aw37503_id[]={
	{"aw37503",0},
	{{0},0},
};

static i2c_driver aw37503_i2c_driver={
	.name="aw37503",
	.id_table=aw37503_id,
	.of_match_table=aw37503_of_match,
	.probe=aw37503_probe,
	.remove=aw37503_remove,
};

static void aw37503_init(void){
	int r=i2c_register_driver(&aw37503_i2c_driver);
	if(r&&r!=EEXIST)log_warn("driver registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(aw37503_init);
INITDATA(aw37503_i2c_driver,INITDATA_I2C_DRIVER,&aw37503_i2c_driver);
