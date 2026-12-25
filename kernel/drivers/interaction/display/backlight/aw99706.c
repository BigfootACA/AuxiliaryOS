/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Awinic AW99706 backlight, adapted from Linux drivers/video/backlight/aw99706.c.
 *
 * Besides "awinic,aw99706", the chip binds to the downstream "i2c-backlight"
 * node, which names no chip: the vendor display driver tells its candidates
 * apart by chip id, so this driver takes the node only when the id is the
 * AW99706's and leaves any other chip at that address alone. Downstream drives
 * HWEN through the node's default pin state and programs a fixed table.
 */

#define TAG "aw99706"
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
#include<kernel/interaction/display/backlight.h>

#define AW99706_MAX_BRT_LVL        4095U
#define AW99706_ID                 0x07U
/* The chip answers as soon as HWEN rises, then loads its defaults over what was written. */
#define AW99706_POWER_UP_MS        10U

#define AW99706_CFG0_REG           0x00U
#define AW99706_DIM_MODE_MASK      0x03U
#define AW99706_CFG1_REG           0x01U
#define AW99706_SW_FREQ_MASK       0x0fU
#define AW99706_SW_ILMT_MASK       0x30U
#define AW99706_CFG2_REG           0x02U
#define AW99706_ILED_MAX_MASK      0x7fU
#define AW99706_UVLOSEL_MASK       0x80U
#define AW99706_CFG4_REG           0x04U
#define AW99706_BRT_MSB_MASK       0x0fU
#define AW99706_CFG5_REG           0x05U
#define AW99706_BRT_LSB_MASK       0xffU
#define AW99706_CFG6_REG           0x06U
#define AW99706_RAMP_CTL_MASK      0xc0U
#define AW99706_CFG7_REG           0x07U
#define AW99706_CFGC_REG           0x0cU
#define AW99706_CFGD_REG           0x0dU
#define AW99706_BACKLIGHT_EN_MASK  0x80U
#define AW99706_CHIPID_REG         0x11U

#define RESV UINT32_MAX

/* Boost switching frequency table, in Hz */
static const uint32_t aw99706_sw_freq_tbl[]={
	RESV,RESV,RESV,RESV,300000,400000,500000,600000,
	660000,750000,850000,1000000,1200000,1330000,1500000,1700000,
};

/* Switching current limitation table, in uA */
static const uint32_t aw99706_sw_ilmt_tbl[]={
	1500000,2000000,2500000,3000000,
};

/* ULVO threshold table, in uV */
static const uint32_t aw99706_ulvo_thres_tbl[]={
	2200000,5000000,
};

typedef struct aw99706_dt_prop aw99706_dt_prop;
struct aw99706_dt_prop{
	const char*name;
	int(*lookup)(const aw99706_dt_prop*prop,uint32_t dt_val,uint8_t*val);
	const uint32_t*lookup_tbl;
	uint8_t tbl_size;
	uint8_t reg;
	uint8_t mask;
	uint32_t def_val;
};

static int aw99706_dt_property_lookup(const aw99706_dt_prop*prop,uint32_t dt_val,uint8_t*val){
	unsigned i;
	if(!prop->lookup_tbl){
		if(dt_val>(uint32_t)(prop->mask>>__builtin_ctz(prop->mask)))return EINVAL;
		*val=(uint8_t)dt_val;
		return 0;
	}
	for(i=0;i<prop->tbl_size;i++)
		if(prop->lookup_tbl[i]!=RESV&&prop->lookup_tbl[i]==dt_val)break;
	*val=(uint8_t)i;
	return i==prop->tbl_size?EINVAL:0;
}

#define MIN_ILED_MAX  5000U
#define MAX_ILED_MAX  50000U
#define STEP_ILED_MAX 500U

static int aw99706_dt_property_iled_max_convert(const aw99706_dt_prop*prop,uint32_t dt_val,uint8_t*val){
	(void)prop;
	if(dt_val>MAX_ILED_MAX||dt_val<MIN_ILED_MAX)return EINVAL;
	if((dt_val-MIN_ILED_MAX)%STEP_ILED_MAX)return EINVAL;
	*val=(uint8_t)((dt_val-MIN_ILED_MAX)/STEP_ILED_MAX);
	return 0;
}

static const aw99706_dt_prop aw99706_dt_props[]={
	{
		"awinic,dim-mode",aw99706_dt_property_lookup,
		NULL,0,
		AW99706_CFG0_REG,AW99706_DIM_MODE_MASK,1,
	},
	{
		"awinic,sw-freq-hz",aw99706_dt_property_lookup,
		aw99706_sw_freq_tbl,ARRAY_SIZE(aw99706_sw_freq_tbl),
		AW99706_CFG1_REG,AW99706_SW_FREQ_MASK,750000,
	},
	{
		"awinic,sw-ilmt-microamp",aw99706_dt_property_lookup,
		aw99706_sw_ilmt_tbl,ARRAY_SIZE(aw99706_sw_ilmt_tbl),
		AW99706_CFG1_REG,AW99706_SW_ILMT_MASK,3000000,
	},
	{
		"awinic,iled-max-microamp",aw99706_dt_property_iled_max_convert,
		NULL,0,
		AW99706_CFG2_REG,AW99706_ILED_MAX_MASK,20000,
	},
	{
		"awinic,uvlo-thres-microvolt",aw99706_dt_property_lookup,
		aw99706_ulvo_thres_tbl,ARRAY_SIZE(aw99706_ulvo_thres_tbl),
		AW99706_CFG2_REG,AW99706_UVLOSEL_MASK,2200000,
	},
	{
		"awinic,ramp-ctl",aw99706_dt_property_lookup,
		NULL,0,
		AW99706_CFG6_REG,AW99706_RAMP_CTL_MASK,2,
	},
};

typedef struct reg_init_data{
	uint8_t reg;
	uint8_t mask;
	uint8_t val;
}reg_init_data;

/*
 * The vendor display driver's table for the downstream binding: boost and
 * dimming setup, then CFGD bits 6:0 as it leaves them (LED strings on, bits
 * 2:0 clear); the enable bit and the level follow the brightness, as in Linux.
 */
static const reg_init_data aw99706_downstream_tbl[]={
	{AW99706_CFGC_REG,0xff,0x48},
	{AW99706_CFG6_REG,0xff,0x99},
	{AW99706_CFG7_REG,0xff,0x05},
	{AW99706_CFGD_REG,0x7f,0x78},
};

typedef struct aw99706_device{
	i2c_client*client;
	device dev;
	backlight_device backlight;
	gpio_desc*hwen_gpio;
	reg_init_data init_tbl[ARRAY_SIZE(aw99706_dt_props)];
	const reg_init_data*table;
	size_t table_size;
	char name[48];
	bool bl_enable;
	bool gpio_requested;
	bool backlight_registered;
}aw99706_device;

static int aw99706_i2c_read(aw99706_device*aw,uint8_t reg,uint8_t*val){
	return i2c_smbus_read_byte_data(aw->client,reg,val);
}

static int aw99706_i2c_write(aw99706_device*aw,uint8_t reg,uint8_t val){
	return i2c_smbus_write_byte_data(aw->client,reg,val);
}

static int aw99706_i2c_update_bits(aw99706_device*aw,uint8_t reg,uint8_t mask,uint8_t val){
	uint8_t current;
	uint8_t next;
	int r;
	if(mask==0xffU)return aw99706_i2c_write(aw,reg,val);
	r=aw99706_i2c_read(aw,reg,&current);
	if(r)return r;
	next=(uint8_t)((current&~mask)|(val&mask));
	if(next==current)return 0;
	return aw99706_i2c_write(aw,reg,next);
}

static void aw99706_dt_parse(aw99706_device*aw,unsigned*brightness,unsigned*max_brightness){
	const aw99706_dt_prop*prop;
	uint32_t dt_val;
	uint8_t val;
	for(size_t i=0;i<ARRAY_SIZE(aw99706_dt_props);i++){
		prop=&aw99706_dt_props[i];
		if(of_read_u32(&aw->client->of_node,prop->name,&dt_val))dt_val=prop->def_val;
		if(prop->lookup(prop,dt_val,&val)){
			dev_warn(
				&aw->dev,"invalid value %u for property %s, using default value %u",
				dt_val,prop->name,prop->def_val
			);
			prop->lookup(prop,prop->def_val,&val);
		}
		aw->init_tbl[i].reg=prop->reg;
		aw->init_tbl[i].mask=prop->mask;
		aw->init_tbl[i].val=(uint8_t)(val<<__builtin_ctz(prop->mask));
	}
	aw->table=aw->init_tbl;
	aw->table_size=ARRAY_SIZE(aw->init_tbl);
	*brightness=AW99706_MAX_BRT_LVL>>1;
	*max_brightness=AW99706_MAX_BRT_LVL;
	/* of_read_u32() clears its output when the property is absent. */
	if(!of_read_u32(&aw->client->of_node,"default-brightness",&dt_val))*brightness=dt_val;
	if(!of_read_u32(&aw->client->of_node,"max-brightness",&dt_val))*max_brightness=dt_val;
	if(*max_brightness>AW99706_MAX_BRT_LVL)*max_brightness=AW99706_MAX_BRT_LVL;
	if(*brightness>*max_brightness)*brightness=*max_brightness;
}

static int aw99706_hw_init(aw99706_device*aw){
	int r;
	if(aw->hwen_gpio){
		r=gpiod_direction_output(aw->hwen_gpio,true);
		if(r)return r;
		msleep(AW99706_POWER_UP_MS);
	}
	for(size_t i=0;i<aw->table_size;i++){
		r=aw99706_i2c_update_bits(aw,aw->table[i].reg,aw->table[i].mask,aw->table[i].val);
		if(r){
			dev_err(&aw->dev,"Failed to write init data: %s",strerror(r));
			return r;
		}
	}
	return 0;
}

static int aw99706_bl_enable(aw99706_device*aw,bool en){
	int r;
	r=aw99706_i2c_update_bits(aw,AW99706_CFGD_REG,AW99706_BACKLIGHT_EN_MASK,en?AW99706_BACKLIGHT_EN_MASK:0);
	if(r)dev_err(&aw->dev,"Failed to enable backlight: %s",strerror(r));
	return r;
}

static int aw99706_update_brightness(aw99706_device*aw,unsigned brt_lvl){
	bool bl_enable_now=brt_lvl!=0;
	int r;
	r=aw99706_i2c_write(aw,AW99706_CFG4_REG,(uint8_t)((brt_lvl>>8)&AW99706_BRT_MSB_MASK));
	if(r)return r;
	r=aw99706_i2c_write(aw,AW99706_CFG5_REG,(uint8_t)(brt_lvl&AW99706_BRT_LSB_MASK));
	if(r)return r;
	if(aw->bl_enable!=bl_enable_now){
		r=aw99706_bl_enable(aw,bl_enable_now);
		if(!r)aw->bl_enable=bl_enable_now;
	}
	return r;
}

static int aw99706_bl_set(backlight_device*backlight,unsigned brightness){
	aw99706_device*aw=backlight?backlight->private:NULL;
	if(unlikely(!aw||brightness>AW99706_MAX_BRT_LVL))return EINVAL;
	return aw99706_update_brightness(aw,brightness);
}

static backlight_scale aw99706_scale(void){
	return BACKLIGHT_SCALE_LINEAR;
}

#ifdef CONFIG_FULL_SELFTEST
backlight_scale aw99706_test_scale(void){
	return aw99706_scale();
}
#endif

static const backlight_ops aw99706_bl_ops={
	.set_brightness=aw99706_bl_set,
};

static int aw99706_chip_id_read(aw99706_device*aw,uint8_t*id){
	return aw99706_i2c_read(aw,AW99706_CHIPID_REG,id);
}

/* A backlight still registered (a user holds it) keeps its data and GPIO. */
static int aw99706_release(aw99706_device*aw){
	if(aw->backlight_registered){
		int r=backlight_device_unregister(&aw->backlight);
		if(r)return r;
		aw->backlight_registered=false;
	}
	if(aw->gpio_requested)gpiod_free(aw->hwen_gpio);
	if(aw->hwen_gpio)gpiod_put(aw->hwen_gpio);
	aw->hwen_gpio=NULL;
	aw->gpio_requested=false;
	return 0;
}

static int aw99706_probe(i2c_client*client,const i2c_device_id*id){
	aw99706_device*aw;
	unsigned brightness;
	unsigned max_brightness;
	uint8_t chip_id;
	bool downstream;
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter||!client->adapter->dev))return EINVAL;
	aw=zalloc(sizeof(*aw));
	if(unlikely(!aw))return ENOMEM;
	aw->client=client;
	aw->dev=(device){
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	snprintf(aw->dev.id,sizeof(aw->dev.id),"aw99706-%d-%02x",client->adapter->nr,client->addr);
	downstream=of_is_compatible(&client->of_node,"i2c-backlight");
	/* Downstream: the default pin state raises HWEN, which the chip needs to answer. */
	if(downstream){
		r=pinctrl_apply_default(&aw->dev);
		if(r&&r!=ENOENT)goto fail;
		if(!r)msleep(AW99706_POWER_UP_MS);
	}
	r=aw99706_chip_id_read(aw,&chip_id);
	if(r||chip_id!=AW99706_ID){
		if(!r){
			dev_dbg(&aw->dev,"Unknown chip id 0x%02x",chip_id);
			r=ENOTSUP;
		}else if(r==ENXIO||r==EREMOTEIO){
			r=ENODEV;
		}
		goto fail;
	}
	aw99706_dt_parse(aw,&brightness,&max_brightness);
	if(downstream){
		aw->table=aw99706_downstream_tbl;
		aw->table_size=ARRAY_SIZE(aw99706_downstream_tbl);
	}else{
		errno=0;
		aw->hwen_gpio=gpiod_get(&aw->dev,"enable",0);
		if(!aw->hwen_gpio){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		r=gpiod_request(aw->hwen_gpio,"aw99706-enable");
		if(r)goto fail;
		aw->gpio_requested=true;
		r=gpiod_direction_output(aw->hwen_gpio,false);
		if(r)goto fail;
	}
	r=aw99706_hw_init(aw);
	if(r){
		dev_err(&aw->dev,"Failed to initialize the chip: %s",strerror(r));
		goto fail;
	}
	snprintf(aw->name,sizeof(aw->name),"aw99706-backlight-%d-%02x",client->adapter->nr,client->addr);
	aw->backlight=(backlight_device){
		.name=aw->name,
		.dev=&aw->dev,
		.ops=&aw99706_bl_ops,
		.type=BACKLIGHT_RAW,
		.scale=aw99706_scale(),
		.private=aw,
		.brightness=brightness,
		.max_brightness=max_brightness,
	};
	r=backlight_device_register(&aw->backlight);
	if(r){
		dev_err(&aw->dev,"Failed to register backlight: %s",strerror(r));
		goto fail;
	}
	aw->backlight_registered=true;
	/* As Linux backlight_device_register(): the device starts at its level. */
	r=backlight_enable(&aw->backlight);
	if(r)dev_warn(&aw->dev,"initial backlight enable failed: %s",strerror(r));
	client->data=aw;
	dev_info(&aw->dev,"AW99706 backlight, level %u of %u",brightness,max_brightness);
	return 0;
fail:
	/* a backlight left registered still points into aw: keep it */
	if(!aw99706_release(aw))free(aw);
	return r;
}

static int aw99706_remove(i2c_client*client){
	aw99706_device*aw=client?client->data:NULL;
	int r;
	if(!aw)return 0;
	/* nothing goes dark while a user still holds the backlight */
	if(aw->backlight_registered){
		if((r=backlight_device_unregister(&aw->backlight))!=0)return r;
		aw->backlight_registered=false;
	}
	(void)aw99706_update_brightness(aw,0);
	msleep(50);
	if(aw->hwen_gpio)(void)gpiod_direction_output(aw->hwen_gpio,false);
	(void)aw99706_release(aw);
	client->data=NULL;
	free(aw);
	return 0;
}

static const of_match aw99706_matches[]={
	{"awinic,aw99706",NULL},
	{"i2c-backlight",NULL},
	{NULL,NULL},
};

static const i2c_device_id aw99706_ids[]={
	{"aw99706",0},
	{{0},0},
};

static i2c_driver aw99706_driver={
	.name="aw99706",
	.id_table=aw99706_ids,
	.of_match_table=aw99706_matches,
	.probe=aw99706_probe,
	.remove=aw99706_remove,
};

static void aw99706_init(void){
	int r=i2c_register_driver(&aw99706_driver);
	if(r&&r!=EEXIST)log_warn("driver registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(aw99706_init);
INITDATA(aw99706_driver,INITDATA_I2C_DRIVER,&aw99706_driver);
