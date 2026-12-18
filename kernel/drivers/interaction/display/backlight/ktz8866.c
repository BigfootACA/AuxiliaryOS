/* SPDX-License-Identifier: GPL-2.0-only */
/* Kinetic KTZ8866 six-string backlight with optional follower device. */

#define TAG "ktz8866"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<assert.h>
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
#include<kernel/power/regulator.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/interaction/display/backlight.h>

#define KTZ_DEVICE_ID              0x01U
#define KTZ_BL_CFG1                0x02U
#define KTZ_BL_CFG2                0x03U
#define KTZ_BL_BRT_LSB             0x04U
#define KTZ_BL_BRT_MSB             0x05U
#define KTZ_BL_ENABLE              0x08U
#define KTZ_LCD_BIAS_CFG1          0x09U
#define KTZ_BL_DIMMING             0x14U

#define KTZ_PWM_ENABLE             BIT(0)
#define KTZ_BL_MODULE_ENABLE       BIT(6)
#define KTZ_LCD_BIAS_ENABLE        0x9fU
#define KTZ_PWM_HYSTERESIS         0x05U
#define KTZ_DEFAULT_BRIGHTNESS     1500U
#define KTZ_MAX_BRIGHTNESS         2047U

#include "ktz8866-private.h"
#include <limits.h>

static mutex ktz8866_lock=mutex_initiator("ktz8866-registry");
static ktz8866_data*ktz8866_devices;

static bool ktz_node_equal(const of_node*a,const of_node*b){
	return a&&b&&a->fdt==b->fdt&&a->node==b->node;
}

static bool ktz_property_present(const of_node*node,const char*name){
	fdt tree=node?of_node_get_fdt((of_node*)node):NULL;
	return tree&&fdt_getprop(tree,node->node,name,NULL);
}

static int ktz_read(ktz8866_data*ktz,uint8_t reg,uint8_t*value){
	if(ktz&&ktz->client&&value)
		return i2c_smbus_read_byte_data(ktz->client,reg,value);
	return EINVAL;
}

static int ktz_write(ktz8866_data*ktz,uint8_t reg,uint8_t value){
	if(ktz&&ktz->client)
		return i2c_smbus_write_byte_data(ktz->client,reg,value);
	return EINVAL;
}

static int ktz_update(ktz8866_data*ktz,uint8_t reg,uint8_t mask,uint8_t value){
	uint8_t current,next;
	int r;
	if((r=ktz_read(ktz,reg,&current))!=0)return r;
	next=(uint8_t)((current&~mask)|(value&mask));
	/* Rewriting a live bias or enable register restarts its ramp under a running panel. */
	return next==current?0:ktz_write(ktz,reg,next);
}

static int ktz_write_changed(ktz8866_data*ktz,uint8_t reg,uint8_t value){
	return ktz_update(ktz,reg,0xffU,value);
}

static unsigned ktz_ilog2(unsigned value){
	return value?(unsigned)(31U-__builtin_clz(value)):0;
}

static int ktz_configure(ktz8866_data*ktz){
	uint32_t value;
	uint8_t id;
	int r;
	if((r=ktz_read(ktz,KTZ_DEVICE_ID,&id))!=0)return r;
	if((r=ktz_update(ktz,KTZ_BL_CFG1,KTZ_PWM_ENABLE,0))!=0)return r;
	if(of_read_u32(&ktz->client->of_node,"current-num-sinks",&value)!=0)
		value=6;
	if(value<1||value>6)return EINVAL;
	/* Only the sink bits: the module enable bit belongs to the brightness state. */
	if((r=ktz_update(ktz,KTZ_BL_ENABLE,(uint8_t)(BIT(6)-1U),(uint8_t)(BIT(value)-1U)))!=0)
		return r;
	if(!of_read_u32(
		&ktz->client->of_node,"kinetic,current-ramp-delay-ms",&value
	)){
		if(!value||value>640||(value<=128&&(value&(value-1U)))||(value>128&&(value<192||value%64U)))return EINVAL;
		value=value<=128?ktz_ilog2(value):5U+value/64U;
		r=ktz_write_changed(
			ktz,KTZ_BL_CFG2,
			(uint8_t)(BIT(7)|(value<<3)|KTZ_PWM_HYSTERESIS)
		);
		if(r)return r;
	}
	if(!of_read_u32(
		&ktz->client->of_node,"kinetic,led-enable-ramp-delay-ms",&value
	)){
		if(value>16384||(value&&(value&(value-1U))))return EINVAL;
		value=value?ktz_ilog2(value)+1U:0;
		r=ktz_write_changed(
			ktz,KTZ_BL_DIMMING,(uint8_t)((value<<4)|value)
		);
		if(r)return r;
	}
	if(ktz_property_present(&ktz->client->of_node,"kinetic,enable-lcd-bias")&&(r=ktz_write_changed(ktz,KTZ_LCD_BIAS_CFG1,KTZ_LCD_BIAS_ENABLE))!=0)return r;
	/* Start from the brightness firmware left running instead of overriding it. */
	{
		uint8_t enable,lsb,msb;
		if((r=ktz_read(ktz,KTZ_BL_ENABLE,&enable))!=0)return r;
		if((r=ktz_read(ktz,KTZ_BL_BRT_LSB,&lsb))!=0)return r;
		if((r=ktz_read(ktz,KTZ_BL_BRT_MSB,&msb))!=0)return r;
		ktz->brightness=(enable&KTZ_BL_MODULE_ENABLE)?(((unsigned)msb<<3)|(lsb&7U)):0;
	}
	ktz->configured=true;
	dev_info(
		&ktz->dev,"KTZ8866 device 0x%02x configured%s",
		id,ktz->follower_mode?" as follower":""
	);
	return 0;
}

static ktz8866_data *ktz_find_locked(const of_node *node)
{
	for (ktz8866_data *iter = ktz8866_devices; iter; iter = iter->next)
		if (iter->listed && !iter->retiring &&
		    ktz_node_equal(&iter->client->of_node, node))
			return iter;
	return NULL;
}

int ktz8866_publish(ktz8866_data *ktz)
{
	ktz8866_data *follower = NULL;
	int r;

	if (!ktz || !ktz->client || !ktz->configured || ktz->retiring)
		return EINVAL;
	r = mutex_lock(&ktz8866_lock);
	if (r)
		return r;
	if (ktz->listed || ktz_find_locked(&ktz->client->of_node)) {
		r = EEXIST;
		goto out;
	}
	if (ktz->has_follower) {
		follower = ktz_find_locked(&ktz->follower_node);
		if (!follower || !follower->follower_mode) {
			r = EPROBE_DEFER;
			goto out;
		}
		if (follower->users == UINT_MAX) {
			r = EOVERFLOW;
			goto out;
		}
		follower->users++;
		ktz->follower = follower;
	}
	ktz->next = ktz8866_devices;
	ktz8866_devices = ktz;
	ktz->listed = true;
	r = 0;
out:
	mutex_unlock(&ktz8866_lock);
	return r;
}

static int ktz_program_one(ktz8866_data*ktz,unsigned previous,unsigned brightness){
	int r;
	if(!previous&&brightness){
		r=ktz_update(
			ktz,KTZ_BL_ENABLE,KTZ_BL_MODULE_ENABLE,KTZ_BL_MODULE_ENABLE
		);
		if(r)return r;
	}else if(!brightness){
		if((r=ktz_update(ktz,KTZ_BL_ENABLE,KTZ_BL_MODULE_ENABLE,0))!=0)
		return r;
	}
	if((r=ktz_write(ktz,KTZ_BL_BRT_LSB,(uint8_t)(brightness&7U)))!=0)return r;
	if((r=ktz_write(ktz,KTZ_BL_BRT_MSB,(uint8_t)(brightness>>3)))!=0)return r;
	return 0;
}

static int ktz_set_one(ktz8866_data*ktz,unsigned brightness){
	unsigned previous;
	int r;
	if(unlikely(!ktz||!ktz->configured||brightness>KTZ_MAX_BRIGHTNESS))
		return EINVAL;
	previous=ktz->brightness;
	if((r=ktz_program_one(ktz,previous,brightness))!=0){
		(void)ktz_program_one(ktz,brightness,previous);
		return r;
	}
	ktz->brightness=brightness;
	return 0;
}

static int ktz_set_pair_locked(ktz8866_data*ktz,unsigned brightness){
	ktz8866_data*follower=NULL;
	unsigned previous,follower_previous=0;
	int r;
	if(ktz->has_follower){
		follower = ktz->follower;
		if (!follower || !follower->listed || follower->retiring)
			return EPROBE_DEFER;
	}
	previous=ktz->brightness;
	if(follower)follower_previous=follower->brightness;
	if((r=ktz_set_one(ktz,brightness))!=0)return r;
	if(follower&&(r=ktz_set_one(follower,brightness))!=0){
		(void)ktz_set_one(follower,follower_previous);
		(void)ktz_set_one(ktz,previous);
		return r;
	}
	return 0;
}

static int ktz_backlight_set(backlight_device*backlight,unsigned brightness){
	ktz8866_data*ktz=backlight?backlight->private:NULL;
	int r;
	if(unlikely(!ktz))return EINVAL;
	if((r=mutex_lock(&ktz8866_lock))!=0)return r;
	r=ktz_set_pair_locked(ktz,brightness);
	mutex_unlock(&ktz8866_lock);
	return r;
}

static int ktz_backlight_get(backlight_device*backlight,unsigned*brightness){
	ktz8866_data*ktz=backlight?backlight->private:NULL;
	int r;
	if(unlikely(!ktz||!brightness))return EINVAL;
	if((r=mutex_lock(&ktz8866_lock))!=0)return r;
	*brightness=ktz->brightness;
	mutex_unlock(&ktz8866_lock);
	return 0;
}

const backlight_ops ktz_backlight_ops = {
	.set_brightness=ktz_backlight_set,
	.get_brightness=ktz_backlight_get,
};

static backlight_scale ktz8866_scale(void){
	return BACKLIGHT_SCALE_LINEAR;
}

#ifdef CONFIG_FULL_SELFTEST
backlight_scale ktz8866_test_scale(void){
	return ktz8866_scale();
}

static ktz8866_cleanup_test_hook ktz8866_cleanup_test_callback;
static void *ktz8866_cleanup_test_context;

void ktz8866_test_set_cleanup_hook(ktz8866_cleanup_test_hook hook, void *context)
{
	ktz8866_cleanup_test_callback = hook;
	ktz8866_cleanup_test_context = context;
}

static void ktz8866_cleanup_test_checkpoint(ktz8866_cleanup_test_point point)
{
	if (ktz8866_cleanup_test_callback)
		ktz8866_cleanup_test_callback(ktz8866_cleanup_test_context, point);
}

int ktz8866_test_lock_registry(void)
{
	return mutex_lock_uninterruptible(&ktz8866_lock);
}

void ktz8866_test_unlock_registry(void)
{
	mutex_unlock(&ktz8866_lock);
}
#endif

static int ktz_release(ktz8866_data *ktz)
{
	int r;

	if (ktz->hw_enabled) {
		r = gpiod_direction_output(ktz->enable_gpio, false);
		if (r)
			return r;
		ktz->hw_enabled = false;
	}
	if (ktz->vddneg_enabled) {
		r = regulator_disable(ktz->vddneg);
		if (r)
			return r;
		ktz->vddneg_enabled = false;
	}
	if (ktz->vddpos_enabled) {
		r = regulator_disable(ktz->vddpos);
		if (r)
			return r;
		ktz->vddpos_enabled = false;
	}
	r = regulator_put_checked(ktz->vddneg);
	if (r)
		return r;
	ktz->vddneg = NULL;
	r = regulator_put_checked(ktz->vddpos);
	if (r)
		return r;
	ktz->vddpos = NULL;
	if (ktz->gpio_requested)
		gpiod_free(ktz->enable_gpio);
	gpiod_put(ktz->enable_gpio);
	ktz->enable_gpio = NULL;
	ktz->gpio_requested = false;
	return 0;
}

int ktz8866_cleanup(ktz8866_data *ktz)
{
	ktz8866_data **at;
	bool restore_backlight = false;
	int r;

	if (!ktz)
		return EINVAL;
	r = mutex_lock(&ktz8866_lock);
	if (r)
		return r;
	if (ktz->users) {
		mutex_unlock(&ktz8866_lock);
		return EBUSY;
	}
	ktz->retiring = true;
	mutex_unlock(&ktz8866_lock);
	if (ktz->backlight_registered) {
		r = backlight_device_unregister(&ktz->backlight);
		if (r) {
			if (!mutex_lock_uninterruptible(&ktz8866_lock)) {
				ktz->retiring = false;
				mutex_unlock(&ktz8866_lock);
			}
			return r;
		}
		ktz->backlight_registered = false;
		restore_backlight = true;
	}
	if (ktz->configured && !ktz->quiesced) {
#ifdef CONFIG_FULL_SELFTEST
		ktz8866_cleanup_test_checkpoint(KTZ8866_CLEANUP_TEST_QUIESCE);
#endif
		r = mutex_lock_uninterruptible(&ktz8866_lock);
		if (r)
			return r;
		r = ktz->follower ? ktz_set_pair_locked(ktz, 0) : ktz_set_one(ktz, 0);
		if (!r)
			ktz->quiesced = true;
		mutex_unlock(&ktz8866_lock);
		if (r) {
			if (restore_backlight) {
				int restore = backlight_device_register(&ktz->backlight);

				if (!restore) {
					ktz->backlight_registered = true;
#ifdef CONFIG_FULL_SELFTEST
					ktz8866_cleanup_test_checkpoint(KTZ8866_CLEANUP_TEST_RESTORE);
#endif
					if (!mutex_lock_uninterruptible(&ktz8866_lock)) {
						ktz->retiring = false;
						mutex_unlock(&ktz8866_lock);
					}
				} else {
					dev_warn(&ktz->dev,
						 "backlight restore after stop failure failed: %s",
						 strerror(restore));
				}
			}
			return r;
		}
	}
	r = ktz_release(ktz);
	if (r)
		return r;
	r = mutex_lock_uninterruptible(&ktz8866_lock);
	if (r)
		return r;
	if (ktz->follower) {
		ktz->follower->users--;
		ktz->follower = NULL;
	}
	for (at = &ktz8866_devices; *at && *at != ktz; at = &(*at)->next)
		;
	if (*at)
		*at = ktz->next;
	ktz->next = NULL;
	ktz->listed = false;
	ktz->configured = false;
	mutex_unlock(&ktz8866_lock);
	return 0;
}

static int ktz_parse_follower(ktz8866_data*ktz){
	of_phandle_args args;
	int r;
	r=of_parse_phandle_with_fixed_args(
		&ktz->client->of_node,"kinetic,follower",0,0,&args
	);
	if(r==ENOENT)return 0;
	if(r)return r;
	if(!ktz_property_present(&args.node,"kinetic,follower-mode"))return EINVAL;
	ktz->follower_node=args.node;
	ktz->has_follower=true;
	return 0;
}

/*
 * The downstream binding numbers the chips instead of linking them: chip 0
 * owns HWEN and the backlight, the enabled chip numbered 1 follows it.
 */
static int ktz_parse_downstream(ktz8866_data*ktz){
	of_node*self=&ktz->client->of_node;
	fdt tree=of_node_get_fdt(self);
	uint32_t id=0;
	int node;
	if(!tree)return ENODEV;
	(void)of_read_u32(self,"ktz8866,id",&id);
	ktz->follower_mode=id!=0;
	if(ktz->follower_mode)return 0;
	for(node=fdt_node_offset_by_compatible(tree,-1,"ktz,ktz8866");node>=0;node=fdt_node_offset_by_compatible(tree,node,"ktz,ktz8866")){
		of_node other={.fdt=self->fdt,.node=node};
		if(node==self->node||!fdt_is_enabled(tree,node)||of_read_u32(&other,"ktz8866,id",&id)||id!=1U)continue;
		ktz->follower_node=other;
		ktz->has_follower=true;
		break;
	}
	return 0;
}

/* Defer before touching the chip: a failed probe drops HWEN and blanks a live boot display. */
static int ktz_follower_ready(ktz8866_data*ktz){
	ktz8866_data*follower;
	int r;
	if(!ktz->has_follower)return 0;
	if((r=mutex_lock(&ktz8866_lock))!=0)return r;
	follower=ktz_find_locked(&ktz->follower_node);
	r=follower&&follower->follower_mode?0:EPROBE_DEFER;
	mutex_unlock(&ktz8866_lock);
	return r;
}

static int ktz_probe(i2c_client*client,const i2c_device_id*id){
	ktz8866_data*ktz;
	bool downstream;
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter||!client->adapter->dev))return EINVAL;
	if(unlikely(!(ktz=zalloc(sizeof(*ktz)))))return ENOMEM;
	ktz->client=client;
	ktz->dev=(device){
		.parent=client->adapter->dev,
		.of=client->of_node,
		.status=DEVICE_STARTED,
	};
	snprintf(
		ktz->dev.id,sizeof(ktz->dev.id),"ktz8866-%d-%02x",
		client->adapter->nr,client->addr
	);
	downstream=of_is_compatible(&client->of_node,"ktz,ktz8866");
	if(downstream)r=ktz_parse_downstream(ktz);
	else{
		ktz->follower_mode=ktz_property_present(
			&client->of_node,"kinetic,follower-mode"
		);
		if(ktz->follower_mode&&ktz_property_present(
			&client->of_node,"kinetic,follower"
		)){
			r=EINVAL;
			goto fail;
		}
		r=ktz_parse_follower(ktz);
	}
	if(r)goto fail;
	if((r=ktz_follower_ready(ktz))!=0)goto fail;
	if((r=pinctrl_apply_default(&ktz->dev))!=0&&r!=ENOENT)goto fail;
	/* Downstream describes no bias supplies: the panel's own rails feed the chip. */
	if(!downstream){
		errno=0;
		ktz->vddpos=regulator_get(&ktz->dev,"vddpos");
		if(!ktz->vddpos){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		errno=0;
		ktz->vddneg=regulator_get(&ktz->dev,"vddneg");
		if(!ktz->vddneg){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if((r=regulator_enable(ktz->vddpos))!=0)goto fail;
		ktz->vddpos_enabled=true;
		if((r=regulator_enable(ktz->vddneg))!=0)goto fail;
		ktz->vddneg_enabled=true;
	}
	errno=0;
	ktz->enable_gpio=gpiod_get_optional(&ktz->dev,downstream?"ktz8866,hwen":"enable",0);
	if(!ktz->enable_gpio&&errno&&errno!=ENODEV&&errno!=ENOENT){
		r=errno;
		goto fail;
	}
	if(!ktz->follower_mode&&!ktz->enable_gpio){
		r=EINVAL;
		goto fail;
	}
	if(ktz->enable_gpio){
		if((r=gpiod_request(ktz->enable_gpio,"ktz8866-enable"))!=0)goto fail;
		ktz->gpio_requested=true;
		ktz->hw_enabled = true;
		if((r=gpiod_direction_output(ktz->enable_gpio,true))!=0)goto fail;
	}
	if((r=ktz_configure(ktz))!=0)goto fail;
	r = ktz8866_publish(ktz);
	if (r)
		goto fail;
	if(!ktz->follower_mode){
		snprintf(
			ktz->name,sizeof(ktz->name),"ktz8866-backlight-%d-%02x",
			client->adapter->nr,client->addr
		);
		ktz->backlight=(backlight_device){
			.name=ktz->name,
			.dev=&ktz->dev,
			.ops=&ktz_backlight_ops,
			.type=BACKLIGHT_RAW,
			.scale=ktz8866_scale(),
			.private=ktz,
			.brightness=ktz->brightness?:KTZ_DEFAULT_BRIGHTNESS,
			.max_brightness=KTZ_MAX_BRIGHTNESS,
		};
		if((r=backlight_device_register(&ktz->backlight))!=0)goto fail;
		ktz->backlight_registered=true;
		/* A firmware-lit backlight keeps its level; otherwise light it at the default as Linux does. */
		if(!ktz->brightness&&(r=backlight_enable(&ktz->backlight))!=0)
			dev_warn(&ktz->dev,"initial backlight enable failed: %s",strerror(r));
	}
	client->data=ktz;
	return 0;
fail:
	{
		int cleanup = ktz8866_cleanup(ktz);

		if (cleanup) {
			client->data = ktz;
			dev_warn(&ktz->dev, "probe cleanup retained: %s", strerror(cleanup));
			return 0;
		}
	}
	free(ktz);
	return r;
}

static int ktz_remove(i2c_client *client)
{
	ktz8866_data *ktz = client ? client->data : NULL;
	int r;

	if (!ktz)
		return 0;
	r = ktz8866_cleanup(ktz);
	if (r)
		return r;
	client->data = NULL;
	ktz->client = NULL;
	free(ktz);
	return 0;
}

#endif
static const of_match ktz_matches[]={
	{"kinetic,ktz8866",NULL},{"ktz,ktz8866",NULL},{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(ktz8866_acpi,ktz_matches,false);
#else
static const i2c_device_id ktz_ids[]={
	{"ktz8866",0},{{0},0},
};

extern const struct driver_acpi_ops ktz8866_acpi;

static i2c_driver ktz_driver={
	.acpi=&ktz8866_acpi,
	.name="ktz8866",
	.id_table=ktz_ids,
	.of_match_table=ktz_matches,
	.probe=ktz_probe,
	.remove=ktz_remove,
};

/* A vendor tree lists every backlight variant as generic i2c-backlight; 0x11 is the KTZ8866 one. */
#define KTZ_GENERIC_ADDRESS 0x11U

static int ktz_presence_probe(i2c_client*client,const i2c_device_id*id){
	uint8_t chip_id;
	int r;
	(void)id;
	if(unlikely(!client))return EINVAL;
	r=i2c_smbus_read_byte_data(client,KTZ_DEVICE_ID,&chip_id);
	log_debug("presence probe 0x%02x: %s (id 0x%02x)",client->addr,strerror(r),r?0:chip_id);
	if(r==ENXIO||r==EREMOTEIO)return ENODEV;
	return ENOTSUP;
}

static const of_match ktz_presence_matches[]={
	{"i2c-backlight",NULL},{NULL,NULL},
};

static const i2c_device_id ktz_presence_ids[]={
	{"ktz8866-presence",0},{{0},0},
};

static i2c_driver ktz_presence_driver={
	.name="ktz8866-presence",
	.probe_addr=KTZ_GENERIC_ADDRESS,
	.id_table=ktz_presence_ids,
	.of_match_table=ktz_presence_matches,
	.probe=ktz_presence_probe,
};

static void ktz_init(void){
	int r=i2c_register_driver(&ktz_driver);
	if(r&&r!=EEXIST)log_warn("driver registration failed: %s",strerror(r));
	r=i2c_register_driver(&ktz_presence_driver);
	if(r&&r!=EEXIST)log_warn("presence driver registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(ktz_init);
INITDATA(ktz_driver,INITDATA_I2C_DRIVER,&ktz_driver);
#endif
