/* SPDX-License-Identifier: GPL-2.0-only */
/* PMI8998 haptics, adapted from Linux qcom-spmi-haptics.c. */

#define TAG "qcom-haptics"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/core/irq.h>
#include<kernel/soc/spmi.h>
#include<kernel/soc/qcom/pmic.h>
#include<kernel/interaction/input/input.h>
#include<kernel/time/timer.h>
#include"qcom-spmi-haptics.h"

static int hap_write(qcom_haptics*h,unsigned reg,uint8_t value){
	return spmi_write(&h->spmi,h->base+reg,&value,1);
}

static int hap_update(qcom_haptics*h,unsigned reg,uint8_t mask,uint8_t value){
	int r;
	if(reg>=0xd0&&(r=hap_write(h,0xd0,0xa5))!=0)return r;
	return spmi_update_bits(&h->spmi,h->base+reg,mask,value);
}

static int hap_stop(qcom_haptics*h){
	int first=hap_write(h,0x70,0),r;
	if((r=hap_update(h,0xe3,BIT(7),0))!=0)first=first?:r;
	if((r=hap_update(h,0x46,BIT(7),0))!=0)first=first?:r;
	if(!first)h->playing=0;
	return first;
}

static int hap_play(qcom_haptics*h,unsigned strength){
	int r;
	unsigned voltage=MAX(116U,(unsigned)h->vmax*strength/65535U);
	if((r=hap_update(h,0x4e,0x30,h->active.buffered?0x10:0))!=0)return r;
	if(h->active.buffered){
		if((r=spmi_write(&h->spmi,h->base+0x60,h->active.samples,8))!=0)return r;
		if((r=hap_update(h,0x5e,0x73,h->repeat))!=0)return r;
	}
	if((r=hap_update(h,0x51,0x7e,MIN((voltage+58)/116,31U)<<1))!=0)return r;
	if((r=hap_update(h,0xe3,BIT(7),0))!=0)return r;
	if((r=hap_update(h,0x46,BIT(7),BIT(7)))!=0)return r;
	if((r=hap_write(h,0x70,BIT(7)))!=0)return r;
	if((r=hap_update(h,0xe3,BIT(7),BIT(7)))!=0)return r;
	h->playing=strength;
	return 0;
}

int hap_upload(input_dev*input,input_ff_effect*effect,const input_ff_effect*old){
	qcom_haptics*h=input->driver_data;
	hap_effect data={0};
	(void)old;
	if(effect->id<0||effect->id>=HAP_EFFECTS||effect->replay.length>h->max_play_ms||
		effect->replay.delay>h->max_play_ms||effect->trigger.button||effect->trigger.interval)return EINVAL;
	if(effect->type==FF_RUMBLE){
		data.strength=MAX(effect->u.rumble.strong_magnitude,effect->u.rumble.weak_magnitude);
		data.buffered=h->mode!=0;
		memcpy(data.samples,h->samples,8);
		data.duration_ms=effect->replay.length?:MIN(h->max_play_ms,1000U);
	}else if(effect->type==FF_PERIODIC){
		input_ff_periodic_effect*p=&effect->u.periodic;
		if(p->waveform!=FF_CUSTOM||!p->custom_data||p->magnitude<0||p->offset||p->phase||
			p->envelope.attack_length||p->envelope.fade_length||p->period)return EINVAL;
		data.strength=(unsigned)p->magnitude*65535/32767;
		data.buffered=true;
		if(p->custom_len==3){
			int index=p->custom_data[0];
			if(index<0||(unsigned)index>=h->effect_count)return ERANGE;
			memcpy(data.samples,h->predefined+index*8,8);
		}else if(p->custom_len==8){
			for(unsigned i=0;i<8;i++){
				int sample=p->custom_data[i];
				unsigned magnitude=sample<0?-sample:sample;
				data.samples[i]=(MIN(magnitude,32767U)*31/32767)<<1;
				if(sample<0)data.samples[i]|=BIT(7);
			}
		}else return EINVAL;
		data.duration_ms=effect->replay.length?:MIN(h->wave_ms,h->max_play_ms);
	}else return EINVAL;
	mutex_lock_uninterruptible(&h->lock);
	if(h->stopping){mutex_unlock(&h->lock);return ENODEV;}
	h->effects[effect->id]=data;
	mutex_unlock(&h->lock);
	return 0;
}

int hap_playback(input_dev*input,unsigned id,int value){
	qcom_haptics*h=input->driver_data;
	if(id>=HAP_EFFECTS||value<0)return EINVAL;
	input_ff_effect*effect=&input->ff->effects[id];
	int r=mutex_lock(&h->lock);
	if(r)return r;
	if(__atomic_load_n(&h->stopping,__ATOMIC_ACQUIRE)||h->fault)r=ENODEV;
	else if(!value&&h->active_id!=(int)id)r=0;
	else{
		if((r=hap_stop(h))!=0){h->fault=true;complete(&h->event);goto out;}
		h->active=h->effects[id];
		h->active_id=value?(int)id:-1;
		h->strength=value?h->active.strength:0;
		h->dirty=true;
		h->start=timer_read_milliseconds()+effect->replay.delay;
		h->next_wave=h->start;
		h->end=h->start+MIN((uint64_t)h->active.duration_ms*(unsigned)value,h->max_play_ms);
		complete(&h->event);
	}
out:
	mutex_unlock(&h->lock);
	return r;
}

int hap_step(qcom_haptics*h,uint64_t now){
	uint8_t status=0;
	int r=spmi_read(&h->spmi,h->base+0x0a,&status,1);
	if(r||(status&(BIT(3)|BIT(4))))h->fault=true;
	if(status&BIT(3))(void)hap_write(h,0x59,1);
	unsigned strength=!h->fault&&now>=h->start&&now<h->end?h->strength:0;
	if(h->dirty||strength!=h->playing||(strength&&h->active.buffered&&now>=h->next_wave)){
		if(h->playing&&(r=hap_stop(h))!=0)return r;
		r=strength?hap_play(h,strength):hap_stop(h);
		if(r){h->fault=true;(void)hap_stop(h);return r;}
		if(strength)h->next_wave=now+h->wave_ms;
		h->dirty=false;
	}
	return r;
}

static bool hap_short(unsigned irq,void*argument){
	qcom_haptics*h=argument;
	irq_disable(irq);
	complete(&h->event);
	return true;
}

static int hap_worker(void*argument){
	qcom_haptics*h=argument;
	bool active=false;
	unsigned delay=20;
	for(;;){
		int r=active?wait_for_completion_timeout(&h->event,delay):wait_for_completion_handoff(&h->event);
		if(__atomic_load_n(&h->stopping,__ATOMIC_ACQUIRE))break;
		if(r&&r!=ETIMEDOUT)continue;
		if(mutex_lock(&h->lock))continue;
		uint64_t now=timer_read_milliseconds();
		(void)hap_step(h,now);
		active=h->playing||(!h->fault&&h->strength&&now<h->end);
		delay=20;
		if(active&&!h->fault){
			uint64_t next=now<h->start?h->start:h->end;
			if(h->playing&&h->active.buffered)next=MIN(next,h->next_wave);
			if(next>now)delay=MIN(next-now,20U);
		}
		mutex_unlock(&h->lock);
		if(!__atomic_load_n(&h->stopping,__ATOMIC_ACQUIRE)&&!h->fault)irq_enable(h->irq);
	}
	return 0;
}

static int hap_remove(device*dev){
	qcom_haptics*h=dev->data;
	int r;
	__atomic_store_n(&h->stopping,true,__ATOMIC_RELEASE);
	if(h->irq_registered){
		irq_disable(h->irq);
		if((r=irq_unregister_handler(h->irq,hap_short,h))!=0&&r!=ENOENT)return r;
		h->irq_registered=false;
	}
	if(h->worker){
		if(h->worker_started){
			complete_all(&h->event);
			do{r=task_join(h->worker,NULL);}while(r==EINTR);
			if(r)return r;
		}else task_free(h->worker);
		h->worker=NULL;
		h->worker_started=false;
	}
	if(h->configured&&(r=hap_stop(h))!=0)return r;
	if(h->input.registered){
		if((r=input_unregister_device(&h->input))!=0)return r;
	}else input_ff_destroy(&h->input);
	free(h->predefined);h->predefined=NULL;
	return 0;
}

static int hap_property(of_node*node,const char*name,uint32_t*value){
	uint32_t parsed;
	int r=of_read_u32(node,name,&parsed);
	if(!r)*value=parsed;
	return r==-FDT_ERR_NOTFOUND?0:(r?EINVAL:0);
}

int hap_configure(qcom_haptics*h){
	of_node*node=&h->dev->of;
	bool downstream=of_is_compatible(node,"qcom,qpnp-haptics");
	uint32_t value=0,rate=0,mode=1,shape=0,current=400,vmax=3596,calibration=32;
	uint32_t repeats=1,sample_repeats=1,count=0,max_time=15000;
	int r;
	if((r=hap_property(node,"qcom,actuator-type",&value))!=0)return r;
	if(value)return ENOTSUP;
	if(of_read_u32(node,"qcom,wave-play-rate-us",&rate)||rate<5||rate>20475)return EINVAL;
	if((r=hap_property(node,"qcom,vmax-mv",&vmax))!=0)return r;
	if(vmax<116||vmax>3596)return ERANGE;
	h->vmax=vmax;
	if((r=hap_property(node,"qcom,ilim-ma",&current))!=0)return r;
	if(current!=400&&current!=800)return EINVAL;
	if(downstream){
		char*text=of_read_string(node,"qcom,play-mode",NULL);
		if(text){
			if(!strcmp(text,"direct"))mode=0;
			else if(strcmp(text,"buffer")){free(text);return ENOTSUP;}
			free(text);
		}
		text=of_read_string(node,"qcom,wave-shape",NULL);
		if(text){
			if(!strcmp(text,"square"))shape=1;
			else if(strcmp(text,"sine")){free(text);return EINVAL;}
			free(text);
		}
		if((r=hap_property(node,"qcom,lra-res-cal-period",&calibration))!=0)return r;
	}else{
		if((r=hap_property(node,"qcom,play-mode",&mode))!=0)return r;
		if((r=hap_property(node,"qcom,wave-shape",&shape))!=0)return r;
	}
	if(mode>1||shape>1||calibration<4||calibration>32||(calibration&(calibration-1)))return EINVAL;
	if((r=hap_property(node,"qcom,max-play-time-ms",&max_time))!=0||!max_time)return r?:EINVAL;
	if((r=hap_property(node,"qcom,wave-rep-cnt",&repeats))!=0||
		(r=hap_property(node,"qcom,wave-samp-rep-cnt",&sample_repeats))!=0)return r;
	if(!repeats||repeats>128||(repeats&(repeats-1))||!sample_repeats||sample_repeats>8||
		(sample_repeats&(sample_repeats-1)))return EINVAL;
	h->repeat=((31U-__builtin_clz(repeats))<<4)|(31U-__builtin_clz(sample_repeats));
	h->mode=mode;h->rate_us=rate/5*5;h->max_play_ms=max_time;h->active_id=-1;
	h->wave_ms=((uint64_t)h->rate_us*8*repeats*sample_repeats+999)/1000;
	memset(h->samples,0x3e,8);
	int samples=of_count_u32(node,"qcom,wave-samples");
	if(samples>8)return E2BIG;
	if(samples>0){
		memzero(h->samples,8);
		for(int i=0;i<samples;i++){
			if(of_read_u32_index(node,"qcom,wave-samples",i,&value)||value>255||(value&1))return EINVAL;
			h->samples[i]=value;
		}
	}
	if((r=hap_property(node,"qcom,effect-max",&count))!=0)return r;
	if(count>128)return E2BIG;
	if(count){
		int length;
		const uint8_t*effects=fdt_getprop(of_node_get_fdt(node),node->node,"qcom,effect-arry",&length);
		if(!effects||length!=(int)count*8)return EINVAL;
		for(int i=0;i<length;i++)if(effects[i]&1)return EINVAL;
		if(!(h->predefined=memdup(effects,length)))return ENOMEM;
		h->effect_count=count;
	}
	h->configured=true;
	if((r=hap_stop(h))!=0)return r;
	if((r=hap_update(h,0x4c,1,0))!=0)return r;
	value=((downstream?2U:4U)<<4)|BIT(2)|(31U-__builtin_clz(calibration/4));
	if((r=hap_update(h,0x4f,0x7f,value))!=0)return r;
	if((r=hap_update(h,0x4e,0x30,mode<<4))!=0)return r;
	if((r=hap_update(h,0x4d,1,shape))!=0)return r;
	if((r=hap_update(h,0x52,1,current==800))!=0)return r;
	if((r=hap_update(h,0x53,7,3))!=0)return r;
	rate/=5;
	if((r=hap_write(h,0x54,rate&255))!=0)return r;
	if((r=hap_update(h,0x55,15,rate>>8))!=0)return r;
	if((r=hap_update(h,0x48,1,1))!=0)return r;
	if((r=hap_write(h,0x5c,0x6f))!=0)return r;
	if((r=hap_update(h,0x5e,0x73,h->repeat))!=0)return r;
	return spmi_write(&h->spmi,h->base+0x60,h->samples,8);
}

static int hap_probe(device*dev){
	qcom_haptics*h=dev->data;
	const qcom_spmi_pmic*pmic;
	uint32_t base;
	irq_type type;
	int index,r,cleanup;
	h->dev=dev;
	mutex_init(&h->lock,"haptics");
	completion_init(&h->event,"haptics");
	if(of_read_u32_index(&dev->of,"reg",0,&base)||base>0xff00)return EINVAL;
	h->base=base;
	if((r=spmi_device_init(dev,&h->spmi))!=0)return r;
	if(!(pmic=qcom_pmic_get(dev)))return errno?:EPROBE_DEFER;
	if(pmic->subtype!=PMI8998_SUBTYPE)return ENODEV;
	if((r=hap_configure(h))!=0)goto fail;
	memzero(&h->input,sizeof(h->input));
	h->input.name="Qualcomm SPMI haptics";
	h->input.phys="input/haptics";
	h->input.dev=dev;
	h->input.driver_data=h;
	h->input.id.bustype=BUS_HOST;
	if((r=input_set_capability(&h->input,EV_FF,FF_RUMBLE))!=0)goto fail;
	if((r=input_set_capability(&h->input,EV_FF,FF_PERIODIC))!=0)goto fail;
	if((r=input_set_capability(&h->input,EV_FF,FF_CUSTOM))!=0)goto fail;
	if((r=input_ff_create(&h->input,HAP_EFFECTS))!=0)goto fail;
	h->input.ff->upload=hap_upload;
	h->input.ff->playback=hap_playback;
	index=fdt_stringlist_search(device_get_fdt(dev),dev->of.node,"interrupt-names",
		of_is_compatible(&dev->of,"qcom,qpnp-haptics")?"hap-sc-irq":"short");
	if(index<0){r=EINVAL;goto fail;}
	if((r=of_irq_get(&dev->of,index,&h->irq,&type))!=0)goto fail;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(h->irq,type))!=0)goto fail;
	if((r=irq_register(h->irq,hap_short,h,"haptics-short"))!=0)goto fail;
	h->irq_registered=true;
	irq_disable(h->irq);
	h->worker=task_create_kernel_ex("haptics",hap_worker,h,TASK_PRIORITY_DEFAULT,false);
	if(!h->worker){r=errno?:ENOMEM;goto fail;}
	if((r=task_start(h->worker))!=0)goto fail;
	h->worker_started=true;
	if((r=input_register_device(&h->input))!=0)goto fail;
	irq_enable(h->irq);
	return 0;
fail:
	cleanup=hap_remove(dev);
	if(cleanup)dev->remove_pending=true;
	return cleanup?:r;
}

static of_match hap_matches[]={{"qcom,qpnp-haptics",NULL},{"qcom,spmi-haptics",NULL},{NULL,NULL}};
static driver qcom_haptics_driver={
	.id="qcom-spmi-haptics",.name="Qualcomm SPMI haptics",.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_haptics),.probe=hap_probe,.remove=hap_remove,.of=hap_matches,
};
REGISTER_DRIVER(qcom_haptics_driver);
