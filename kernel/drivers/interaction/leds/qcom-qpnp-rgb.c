/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "qcom-qpnp-rgb"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>
#include<kernel/connections/pwm.h>
#include<kernel/interaction/led.h>

typedef struct qpnp_rgb qpnp_rgb;
typedef struct qpnp_rgb_led{
	led_device led;
	pwm_device*pwm;
	qpnp_rgb*rgb;
	char*name;
	uint64_t period;
	uint8_t mask;
	led_pattern*pattern;
	uint8_t*raw_duty;
	unsigned duty_count,flags;
}qpnp_rgb_led;

struct qpnp_rgb{
	spmi_device spmi;
	uint16_t base;
	qpnp_rgb_led leds[3];
	unsigned count;
};

static int qpnp_rgb_set(led_device*led,unsigned brightness){
	qpnp_rgb_led*l=led->private;
	pwm_state state={.period_ns=l->period,.duty_cycle_ns=l->period*brightness/255U,.enabled=brightness!=0};
	int r;
	if(!brightness&&(r=spmi_update_bits(&l->rgb->spmi,l->rgb->base+0x46,l->mask,0))!=0)return r;
	if((r=pwm_apply_state(l->pwm,&state))!=0)return r;
	r=spmi_update_bits(&l->rgb->spmi,l->rgb->base+0x46,l->mask,brightness?l->mask:0);
	if(r&&brightness){state.enabled=false;pwm_apply_state(l->pwm,&state);}
	return r;
}

static int qpnp_rgb_pattern(led_device*led,const led_pattern*pattern,unsigned count,int repeat){
	qpnp_rgb_led*l=led->private;
	pwm_pattern_entry*steps;
	pwm_state state={.period_ns=l->period,.enabled=true};
	int r=EINVAL;
	if(count<4||(count&1)||count>128)return EINVAL;
	if(!(steps=zalloc(count/2*sizeof(*steps))))return ENOMEM;
	for(unsigned i=0;i<count;i+=2){
		if(pattern[i].brightness!=pattern[i+1].brightness||pattern[i+1].delta_t)goto out;
		steps[i/2]=(pwm_pattern_entry){
			.duty_cycle_ns=l->period*pattern[i].brightness/led->max_brightness,
			.raw_value=(l->flags&PWM_PATTERN_RAW)&&pattern==l->led.default_pattern&&
				l->raw_duty&&l->duty_count==count/2?
				l->raw_duty[i/2]:pattern[i].brightness*511/led->max_brightness,
			.duration_ms=pattern[i].delta_t,
		};
	}
	unsigned flags=l->flags&~PWM_PATTERN_LOOP;
	if(repeat==-1)flags|=PWM_PATTERN_LOOP;
	r=pwm_apply_pattern(l->pwm,&state,steps,count/2,flags);
	if(!r)r=spmi_update_bits(&l->rgb->spmi,l->rgb->base+0x46,l->mask,l->mask);
	if(r){state.enabled=false;(void)pwm_apply_state(l->pwm,&state);}
out:
	free(steps);
	return r;
}

static int qpnp_rgb_pattern_clear(led_device*led){
	return qpnp_rgb_set(led,0);
}

/* What qpnp_rgb_pattern() takes: up to 64 steps of one 1 to 511 ms tick, 255 tick pauses. */
static int qpnp_rgb_pattern_limits(led_device*led,led_pattern_limits*limits){
	(void)led;
	if(!limits)return EINVAL;
	*limits=(led_pattern_limits){
		.max_steps=64,.min_interval_ms=1,.max_interval_ms=511,
		.uniform_intervals=true,.max_pause_intervals=255,
	};
	return 0;
}

static const led_ops qpnp_rgb_ops={
	.set_brightness=qpnp_rgb_set,.pattern_set=qpnp_rgb_pattern,.pattern_clear=qpnp_rgb_pattern_clear,
	.pattern_limits=qpnp_rgb_pattern_limits,
};

static int qpnp_rgb_pattern_parse(qpnp_rgb_led*l,of_node*node){
	int length;
	const uint8_t*duty=fdt_getprop(of_node_get_fdt(node),node->node,"qcom,duty-pcts",&length);
	uint32_t step,flags=PWM_PATTERN_LOOP|PWM_PATTERN_RAMP_UP,pause_lo=0,pause_hi=0,value;
	if(!duty)return length==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(length<2||length>64||of_read_u32(node,"qcom,ramp-step-ms",&step)||!step||step>=512)return EINVAL;
	if(!of_read_u32(node,"qcom,idx-len",&value)&&value!=(unsigned)length)return EINVAL;
	if(!of_read_u32(node,"qcom,lut-flags",&value))flags=value;
	if(!of_read_u32(node,"qcom,pause-lo",&value))pause_lo=value;
	if(!of_read_u32(node,"qcom,pause-hi",&value))pause_hi=value;
	if(flags&~PWM_PATTERN_FLAGS_MASK||pause_lo>254*step||pause_hi>254*step)return ENOTSUP;
	for(int i=0;i<length;i++)if(duty[i]>(flags&PWM_PATTERN_RAW?255U:100U))return ERANGE;
	if(!(l->pattern=zalloc(length*2*sizeof(*l->pattern))))return ENOMEM;
	if((flags&PWM_PATTERN_RAW)&&!(l->raw_duty=malloc(length))){
		free(l->pattern);l->pattern=NULL;
		return ENOMEM;
	}
	l->flags=flags;l->duty_count=length;
	for(int i=0;i<length;i++){
		unsigned brightness=flags&PWM_PATTERN_RAW?duty[i]:duty[i]*255/100;
		if(flags&PWM_PATTERN_RAW)l->raw_duty[i]=duty[i];
		l->pattern[2*i]=(led_pattern){.brightness=brightness,.delta_t=step};
		l->pattern[2*i+1].brightness=l->pattern[2*i].brightness;
	}
	if((flags&PWM_PATTERN_PAUSE_LO)&&pause_lo)
		l->pattern[0].delta_t=step*(pause_lo/step+1);
	if((flags&PWM_PATTERN_PAUSE_HI)&&pause_hi)
		l->pattern[2*(length-1)].delta_t=step*(pause_hi/step+1);
	l->led.default_pattern=l->pattern;
	l->led.default_pattern_length=length*2;
	l->led.default_pattern_repeat=flags&PWM_PATTERN_LOOP?-1:1;
	return 0;
}

static int qpnp_rgb_remove(device*dev){
	qpnp_rgb*rgb=dev->data;
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(rgb->leds);i++){
		qpnp_rgb_led*l=&rgb->leds[i];
		if(l->led.registered){
			if((r=led_device_unregister(&l->led))!=0)return r;
		}
		if(l->pwm){pwm_put(l->pwm);l->pwm=NULL;}
		free(l->name);l->name=NULL;
		free(l->pattern);l->pattern=NULL;
		free(l->raw_duty);l->raw_duty=NULL;
	}
	return 0;
}

static int qpnp_rgb_probe(device*dev){
	qpnp_rgb*rgb=dev->data;
	fdt tree=device_get_fdt(dev);
	uint32_t base;
	uint8_t used=0;
	int child,r,cleanup;
	char*label=of_read_string(&dev->of,"label",NULL);
	if(!label||strcmp(label,"rgb")){free(label);return ENODEV;}
	free(label);
	if(of_read_u32_index(&dev->of,"reg",0,&base)||base>0xff00)return EINVAL;
	rgb->base=base;
	if((r=spmi_device_init(dev,&rgb->spmi))!=0)return r;
	if((r=spmi_update_bits(&rgb->spmi,base+0x45,3,1))!=0)return r;
	fdt_for_each_subnode(child,tree,dev->of.node){
		of_node node={.fdt=dev->of.fdt,.node=child};
		uint32_t id,period;
		if(!of_is_enabled(&node))continue;
		if(rgb->count>=ARRAY_SIZE(rgb->leds)){r=E2BIG;goto fail;}
		if(of_read_u32(&node,"qcom,id",&id)||id<3||id>5){r=EINVAL;goto fail;}
		if(used&BIT(id-3)){r=EEXIST;goto fail;}
		used|=BIT(id-3);
		qpnp_rgb_led*l=&rgb->leds[rgb->count++];
		l->rgb=rgb;
		l->mask=BIT(10-id);
		if(of_read_u32(&node,"qcom,pwm-us",&period)||!period||period>1000000){r=EINVAL;goto fail;}
		l->period=(uint64_t)period*1000;
		if(!(l->pwm=pwm_get_from_node(dev,&node,NULL))){r=errno?:EPROBE_DEFER;goto fail;}
		if(!(l->name=of_read_string(&node,"linux,name",NULL))){r=EINVAL;goto fail;}
		l->led=(led_device){.name=l->name,.dev=dev,.node=node,.ops=&qpnp_rgb_ops,.private=l,.max_brightness=255};
		if((r=qpnp_rgb_pattern_parse(l,&node))!=0)goto fail;
		if((r=qpnp_rgb_set(&l->led,0))!=0)goto fail;
		if((r=led_device_register(&l->led))!=0)goto fail;
	}
	return 0;
fail:
	cleanup=qpnp_rgb_remove(dev);
	if(cleanup)dev->remove_pending=true;
	return cleanup?:r;
}

static of_match qpnp_rgb_matches[]={{"qcom,leds-qpnp",NULL},{NULL,NULL}};
static driver qpnp_rgb_driver={
	.id="qcom-qpnp-rgb",.name="Qualcomm PMIC RGB LEDs",.type=DRIVER_GENERIC,
	.data_size=sizeof(qpnp_rgb),.probe=qpnp_rgb_probe,.remove=qpnp_rgb_remove,.of=qpnp_rgb_matches,
};
REGISTER_DRIVER(qpnp_rgb_driver);
