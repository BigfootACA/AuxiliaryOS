/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PMIC WLED interrupt, lifecycle, and registration support. */

#define TAG "qcom-wled"
#include"qcom-wled.h"
#include<errno.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/time/timer.h>
#include<kernel/soc/qcom/pmic.h>

static bool wled_short_irq(unsigned irq,void*arg){
	qcom_wled*wled=arg;
	uint64_t now=timer_is_initialized()?timer_read_milliseconds():0;
	(void)irq;
	if(!wled||mutex_lock(&wled->lock)!=0)return true;
	if(now&&wled->last_short_ms&&now-wled->last_short_ms>WLED_FAULT_WINDOW_MS)wled->short_count=0;
	wled->last_short_ms=now;
	wled->short_count++;
	(void)wled_module_set(wled,false);
	if(wled->short_count>WLED_SHORT_COUNT_MAX){
		wled->disabled_by_short=true;
		dev_err(wled->dev,"repeated short circuit; WLED disabled");
	}else if(wled->brightness){
		msleep(WLED_SHORT_DELAY_MS);
		if(wled_module_set(wled,true)!=0)dev_err(wled->dev,"failed to recover after short circuit");
	}
	mutex_unlock(&wled->lock);
	return true;
}

static bool wled_ovp_irq(unsigned irq,void*arg){
	qcom_wled*wled=arg;
	uint64_t now=timer_is_initialized()?timer_read_milliseconds():0;
	uint8_t interrupt;
	uint8_t fault;
	bool detect=false;
	(void)irq;
	if(!wled)return true;
	if(wled_read(wled,wled->ctrl_base,WLED_CTRL_INT_RT_STS,&interrupt)!=0)return true;
	if(wled_read(wled,wled->ctrl_base,WLED_CTRL_FAULT_STATUS,&fault)!=0)return true;
	if(!(fault&(WLED_FAULT_OVP|WLED_FAULT_ILIM|WLED5_FAULT_OVP_PREALARM))&&!(interrupt&WLED_INT_OVP))return true;
	if(!wled->config.auto_detection_enabled||!(fault&WLED_FAULT_OVP))return true;
	if(wled->version==5)detect=true;
	else if(!wled->ovp_count||(now&&wled->ovp_window_ms&&now-wled->ovp_window_ms>WLED_FAULT_WINDOW_MS)){
		wled->ovp_window_ms=now;
		wled->ovp_count=1;
	}else if(++wled->ovp_count>=WLED_AUTO_DETECT_OVP_COUNT){
		wled->ovp_count=0;
		detect=true;
	}
	if(detect&&mutex_lock(&wled->lock)==0){
		if(wled_auto_detect_locked(wled)!=0)dev_warn(wled->dev,"automatic WLED string detection failed");
		mutex_unlock(&wled->lock);
	}
	return true;
}

static void wled_short_thread(unsigned irq,void*arg){(void)wled_short_irq(irq,arg);}
static void wled_ovp_thread(unsigned irq,void*arg){(void)wled_ovp_irq(irq,arg);}

static int wled_register_irq(qcom_wled*wled,const char*name,irq_thread_fn handler,
	unsigned*irq,bool*registered,irq_thread**thread){
	fdt tree=device_get_fdt(wled->dev);
	irq_type type;
	int index;
	int r;
	if(!tree)return 0;
	index=fdt_stringlist_search(tree,wled->dev->of.node,"interrupt-names",name);
	if(index<0)return 0;
	if((r=of_irq_get(&wled->dev->of,index,irq,&type))!=0)return r;
	*thread=irq_request_threaded(*irq,NULL,handler,wled,name,TASK_PRIORITY_DEFAULT);
	if(!*thread)return errno?:ENOMEM;
	*registered=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(*irq,type))!=0){
		irq_free_threaded(*thread);
		*thread=NULL;
		*registered=false;
		return r;
	}
	irq_disable(*irq);
	return 0;
}

static int wled_cleanup(qcom_wled*wled){
	int r;
	if(!wled)return EINVAL;
	if(wled->backlight.registered){
		if((r=backlight_device_unregister(&wled->backlight))!=0)return r;
	}
	(void)wled_update(wled,wled->ctrl_base,WLED_CTRL_MODULE_ENABLE,WLED_MODULE_ENABLE,0);
	wled->module_enabled=false;
	if(wled->ovp_irq_registered){
		irq_disable(wled->ovp_irq);
		irq_free_threaded(wled->ovp_thread);
		wled->ovp_thread=NULL;
		wled->ovp_irq_registered=false;
	}
	if(wled->short_irq_registered){
		irq_disable(wled->short_irq);
		irq_free_threaded(wled->short_thread);
		wled->short_thread=NULL;
		wled->short_irq_registered=false;
	}
	free(wled->name);
	wled->name=NULL;
	return 0;
}

static int wled_probe(device*dev){
	qcom_wled*wled;
	uint32_t value;
	bool ovp;
	bool downstream;
	int r;
	if(unlikely(!dev||!(wled=dev->data)||!dev->of.match||!dev->of.match->data))return EINVAL;
	wled->dev=dev;
	wled->version=*(const unsigned*)dev->of.match->data;
	downstream=of_is_compatible(&dev->of,"qcom,qpnp-wled");
	mutex_init(&wled->lock,"qcom-wled");
	if((r=spmi_device_init(dev,&wled->spmi))!=0)return r;
	if(downstream){
		const qcom_spmi_pmic*pmic=qcom_pmic_get(dev);
		if(!pmic)return errno?:EPROBE_DEFER;
		if(pmic->subtype!=PMI8998_SUBTYPE)return ENODEV;
	}
	if((r=wled_parse_config(wled))!=0)return r;
	wled->name=of_read_string(&dev->of,"label",NULL);
	if(!wled->name&&downstream)wled->name=of_read_string(&dev->of,"linux,name",NULL);
	if(!wled->name)wled->name=of_get_name(&dev->of,NULL);
	if(!wled->name)return ENOMEM;
	wled->max_brightness=WLED3_BRIGHTNESS_MAX;
	if(wled_property_present(wled,"max-brightness")){
		if(of_read_u32(&dev->of,"max-brightness",&value)!=0||!value){
			r=EINVAL;
			goto fail;
		}
		wled->max_brightness=value;
	}
	if(wled->version<5&&wled->max_brightness>WLED3_BRIGHTNESS_MAX){
		r=ERANGE;
		goto fail;
	}
	if(wled->version==5){
		unsigned limit=wled->config.cabc_sel?WLED5_BRIGHTNESS_MAX_12BIT:WLED5_BRIGHTNESS_MAX_15BIT;
		if(wled->max_brightness>limit){
			r=ERANGE;
			goto fail;
		}
	}
	if((r=wled_setup(wled))!=0)goto fail;
	if(wled->version>=4){
		if((r=wled_update(wled,wled->ctrl_base,WLED4_CTRL_SHORT_PROTECT,WLED4_SHORT_ENABLE,WLED4_SHORT_ENABLE))!=0)goto fail;
		r=wled_register_irq(wled,downstream?"sc-irq":"short",wled_short_thread,
			&wled->short_irq,&wled->short_irq_registered,&wled->short_thread);
		if(r)goto fail;
	}
	r=wled_register_irq(wled,downstream?"ovp-irq":"ovp",wled_ovp_thread,
		&wled->ovp_irq,&wled->ovp_irq_registered,&wled->ovp_thread);
	if(r)goto fail;
	if(wled->config.auto_detection_enabled&&(r=wled_fault_status(wled,&ovp))!=0)goto fail;
	if(wled->config.auto_detection_enabled&&ovp&&(r=mutex_lock(&wled->lock))==0){
		r=wled_auto_detect_locked(wled);
		mutex_unlock(&wled->lock);
		if(r)goto fail;
	}
	if((r=wled_module_set(wled,false))!=0)goto fail;
	value=MIN(WLED_DEFAULT_BRIGHTNESS,wled->max_brightness);
	if(wled_property_present(wled,"default-brightness")){
		if(of_read_u32(&dev->of,"default-brightness",&value)!=0||value>wled->max_brightness){
			r=EINVAL;
			goto fail;
		}
	}
	wled->brightness=value;
	wled->backlight=(backlight_device){
		.name=wled->name,
		.dev=dev,
		.ops=&wled_backlight_ops,
		.type=BACKLIGHT_RAW,
		.private=wled,
		.brightness=value,
		.max_brightness=wled->max_brightness,
	};
	if((r=backlight_device_register(&wled->backlight))!=0)goto fail;
	dev_info(
		dev,
		"WLED%u backlight with %u string%s, max brightness %u",
		wled->version,wled->config.num_strings,wled->config.num_strings==1?"":"s",wled->max_brightness
	);
	return 0;
fail:
	{
		int failure=r;
		int cleanup=wled_cleanup(wled);
		if(cleanup){
		dev->remove_pending=true;
			return cleanup;
		}
		return failure;
	}
}

static int wled_remove(device*dev){
	qcom_wled*wled=dev?dev->data:NULL;
	if(!wled)return 0;
	return wled_cleanup(wled);
}

static const unsigned wled3_version=3;
static const unsigned wled4_version=4;
static const unsigned wled5_version=5;

static of_match wled_matches[]={
	{"qcom,qpnp-wled",&wled4_version},
	{"qcom,pm8941-wled",&wled3_version},
	{"qcom,pmi8950-wled",&wled4_version},
	{"qcom,pmi8994-wled",&wled4_version},
	{"qcom,pmi8998-wled",&wled4_version},
	{"qcom,pm660l-wled",&wled4_version},
	{"qcom,pm6150l-wled",&wled5_version},
	{"qcom,pm8150l-wled",&wled5_version},
	{NULL,NULL},
};

static driver wled_driver={
	.id="qcom-wled",
	.name="Qualcomm PMIC WLED backlight",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_wled),
	.probe=wled_probe,
	.remove=wled_remove,
	.of=wled_matches,
	.features={.irq=true},
};
REGISTER_DRIVER(wled_driver);
