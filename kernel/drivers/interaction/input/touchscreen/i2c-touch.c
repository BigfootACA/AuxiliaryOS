/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "i2c-touch"
#include"i2c-touch.h"
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/core/of-tree.h>

int touch_read(i2c_touch*ts,const uint8_t*command,size_t length,void*data,size_t size){
	i2c_client*client=ts->bus.client;
	int done=0,r;
	if(!client||!command||!length||length>UINT16_MAX||!data||!size||size>UINT16_MAX)return EINVAL;
	i2c_msg msgs[]={
		{.addr=client->addr,.len=length,.buf=(uint8_t*)command},
		{.addr=client->addr,.flags=I2C_M_RD,.len=size,.buf=data},
	};
	r=i2c_transfer(client->adapter,msgs,2,&done);
	return r?r:(done==2?0:EIO);
}

int touch_write(i2c_touch*ts,const uint8_t*data,size_t size){
	i2c_client*client=ts->bus.client;
	int done=0,r;
	if(!client||!data||!size||size>UINT16_MAX)return EINVAL;
	i2c_msg msg={.addr=client->addr,.len=size,.buf=(uint8_t*)data};
	r=i2c_transfer(client->adapter,&msg,1,&done);
	return r?r:(done==1?0:EIO);
}

int touch_read8(i2c_touch*ts,uint8_t reg,void*data,size_t size){
	return touch_read(ts,&reg,1,data,size);
}

int touch_write8(i2c_touch*ts,uint8_t reg,uint8_t value){
	const uint8_t data[]={reg,value};
	return touch_write(ts,data,sizeof(data));
}

int touch_detect(i2c_touch*ts){
	int r=ts->protocol->identify(ts);
	return r==ENXIO||r==EREMOTEIO?ENODEV:r;
}

void touch_contact(i2c_touch*ts,unsigned slot,bool active,unsigned x,unsigned y,unsigned pressure){
	if(slot>=ts->slots)return;
	ts->contacts[slot].active=active;
	ts->contacts[slot].x=MIN(x,ts->prop.max_x);
	ts->contacts[slot].y=MIN(y,ts->prop.max_y);
	ts->contacts[slot].pressure=MIN(pressure,255U);
}

static void touch_report(i2c_touch*ts){
	for(unsigned i=0;i<ts->slots;i++){
		input_mt_slot(&ts->input,i);
		input_mt_report_slot_state(&ts->input,MT_TOOL_FINGER,ts->contacts[i].active);
		if(!ts->contacts[i].active)continue;
		touchscreen_report_pos(&ts->input,&ts->prop,ts->contacts[i].x,ts->contacts[i].y,true);
		input_report_abs(&ts->input,ABS_MT_PRESSURE,ts->contacts[i].pressure);
	}
	input_mt_sync_frame(&ts->input);
	input_sync(&ts->input);
}

static bool touch_irq(unsigned irq,void*arg){
	i2c_touch*ts=arg;
	if(__atomic_load_n(&ts->stopping,__ATOMIC_ACQUIRE))return false;
	irq_disable(irq);
	complete(&ts->event);
	return true;
}

static int touch_worker(void*arg){
	i2c_touch*ts=arg;
	unsigned errors=0;
	bool first=true;
	for(;;){
		int r=wait_for_completion_handoff(&ts->event);
		if(__atomic_load_n(&ts->stopping,__ATOMIC_ACQUIRE))break;
		if(r)continue;
		if(first){
			dev_debug(ts->dev,"IRQ %u received, reading touch data",ts->irq);
			first=false;
		}
		r=ts->protocol->read(ts);
		if(!r)touch_report(ts);
		else{
			errors++;
			if(!(errors&(errors-1)))dev_warn(ts->dev,"touch read failed: %s, count %u",strerror(r),errors);
			memzero(ts->contacts,sizeof(ts->contacts));
			touch_report(ts);
			msleep(20);
			complete(&ts->event);
			continue;
		}
		if(!__atomic_load_n(&ts->stopping,__ATOMIC_ACQUIRE))irq_enable(ts->irq);
	}
	return 0;
}

static int touch_cleanup(i2c_touch*ts){
	int r;
	__atomic_store_n(&ts->stopping,true,__ATOMIC_RELEASE);
	if(ts->irq_registered){
		irq_disable(ts->irq);
		r=irq_unregister_handler(ts->irq,touch_irq,ts);
		if(r&&r!=ENOENT)return r;
		ts->irq_registered=false;
	}
	if(ts->worker){
		if(ts->worker_started){
			complete_all(&ts->event);
			do{r=task_join(ts->worker,NULL);}while(r==EINTR);
			if(r)return r;
		}else task_free(ts->worker);
		ts->worker=NULL;
		ts->worker_started=false;
	}
	if(ts->running){
		if(ts->protocol->stop&&(r=ts->protocol->stop(ts))!=0)return r;
		ts->running=false;
	}
	if(ts->input_registered){
		if((r=input_unregister_device(&ts->input))!=0)return r;
		ts->input_registered=false;
	}
	if(ts->reset){
		gpiod_free(ts->reset);
		gpiod_put(ts->reset);
		ts->reset=NULL;
	}
	while(ts->enabled){
		if((r=regulator_disable(ts->supplies[ts->enabled-1]))!=0)return r;
		ts->enabled--;
	}
	for(unsigned i=0;i<ARRAY_SIZE(ts->supplies);i++){
		if(ts->supplies[i])regulator_put(ts->supplies[i]);
		ts->supplies[i]=NULL;
	}
	if(ts->bus.client&&(r=i2c_device_release(&ts->bus))!=0)return r;
	free(ts->chip);
	ts->chip=NULL;
	return 0;
}

int touch_power(i2c_touch*ts){
	static const char*const names[]={
		"vdd","avdd","vddio","vcc_i2c","lab","ibb","disp","vio","vdda"
	};
	char property[32];
	unsigned count=0;
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		snprintf(property,sizeof(property),"%s-supply",names[i]);
		if(!fdt_getprop(device_get_fdt(ts->dev),ts->dev->of.node,property,NULL))continue;
		if(count>=ARRAY_SIZE(ts->supplies))return E2BIG;
		ts->supplies[count]=regulator_get(ts->dev,names[i]);
		if(!ts->supplies[count])return errno?:EPROBE_DEFER;
		count++;
	}
	for(unsigned i=0;i<count;i++){
		if((r=regulator_enable(ts->supplies[i]))!=0)return r;
		ts->enabled++;
	}
	msleep(20);
	return 0;
}

/*
 * The pinctrl state a controller runs in, named by its node and never in
 * code: the one pinctrl-names entry ending in "_active" (downstream nodes
 * name theirs pmx_ts_active, pmx_sec_ts_active, ...), else "default". More
 * than one such entry is EINVAL.
 */
int i2c_touch_active_state(of_node*node,char*out,size_t size){
	static const char suffix[]="_active";
	int count=of_count_string(node,"pinctrl-names");
	bool found=false;
	for(int i=0;i<count;i++){
		char*name=of_read_string_index(node,"pinctrl-names",i,NULL);
		size_t len=name?strlen(name):0;
		if(len>sizeof(suffix)-1&&!strcmp(name+len-(sizeof(suffix)-1),suffix)){
			if(found){free(name);return EINVAL;}
			found=true;
			strlcpy(out,name,size);
		}
		free(name);
	}
	if(!found)strlcpy(out,"default",size);
	return 0;
}

static int touch_reset(i2c_touch*ts){
	char name[48];
	int r;
	if(ts->protocol->prefix)snprintf(name,sizeof(name),"%s,reset",ts->protocol->prefix);
	else strcpy(name,"reset");
	errno=0;
	ts->reset=gpiod_get_optional(ts->dev,name,0);
	if(!ts->reset&&errno)return errno;
	if(ts->reset){
		r=gpiod_request(ts->reset,ts->protocol->name);
		if(r){
			gpiod_put(ts->reset);
			ts->reset=NULL;
			return r==EBUSY?ENODEV:r;
		}
	}
	char state[64];
	if((r=i2c_touch_active_state(&ts->dev->of,state,sizeof(state)))!=0)return r;
	r=pinctrl_select_state(ts->dev,state);
	if(r&&r!=ENOENT)return r;
	if(!ts->reset){msleep(200);return 0;}
	bool low=!!(gpiod_get_flags(ts->reset)&GPIO_ACTIVE_LOW);
	if((r=gpiod_direction_output(ts->reset,low))!=0)return r;
	msleep(10);
	if((r=gpiod_set_value(ts->reset,!low))!=0)return r;
	msleep(200);
	return 0;
}

int touch_geometry(i2c_touch*ts){
	of_node*node=&ts->dev->of;
	char name[48];
	uint32_t value;
	if(ts->protocol->prefix){
		snprintf(name,sizeof(name),"%s,x-max",ts->protocol->prefix);
		if(!of_read_u32(node,name,&value))ts->prop.max_x=value;
		snprintf(name,sizeof(name),"%s,y-max",ts->protocol->prefix);
		if(!of_read_u32(node,name,&value))ts->prop.max_y=value;
	}
	if(!of_read_u32_index(node,"focaltech,display-coords",2,&value)&&value)ts->prop.max_x=value-1U;
	if(!of_read_u32_index(node,"focaltech,display-coords",3,&value)&&value)ts->prop.max_y=value-1U;
	if(!of_read_u32(node,"touchscreen-size-x",&value)&&value)ts->prop.max_x=value-1U;
	if(!of_read_u32(node,"touchscreen-size-y",&value)&&value)ts->prop.max_y=value-1U;
	if(!ts->prop.max_x||!ts->prop.max_y||ts->prop.max_x>UINT16_MAX||ts->prop.max_y>UINT16_MAX)return EINVAL;
	if(!ts->slots||ts->slots>TOUCH_CONTACTS)return EINVAL;
	return 0;
}

static int touch_properties(i2c_touch*ts){
	int r=touch_geometry(ts);
	if(r)return r;
	if((r=input_set_abs_params(&ts->input,ABS_MT_POSITION_X,0,ts->prop.max_x,0,0,0))!=0)return r;
	if((r=input_set_abs_params(&ts->input,ABS_MT_POSITION_Y,0,ts->prop.max_y,0,0,0))!=0)return r;
	if((r=touchscreen_parse_properties(&ts->input,true,&ts->prop))!=0)return r;
	/*
	 * The vendor "<prefix>,swap-x/y" properties are not interpreted: whether
	 * they mirror, exchange or correct for the panel orientation is still to be
	 * measured (docs/design/panel-input-binding.md section 5).
	 */
	if((r=input_set_abs_params(&ts->input,ABS_MT_PRESSURE,0,255,0,0,0))!=0)return r;
	return input_mt_init_slots(&ts->input,ts->slots,INPUT_MT_DIRECT);
}

int touch_probe(device*dev){
	i2c_touch*ts=dev->data;
	irq_type type;
	int r,cleanup;
	ts->dev=dev;
	ts->protocol=dev->of.match->data;
	ts->chip=zalloc(ts->protocol->private_size?:1);
	if(!ts->chip)return ENOMEM;
	completion_init(&ts->event,"touch-irq");
	if((r=i2c_device_init(dev,&ts->bus))!=0)goto fail;
	if((r=touch_power(ts))!=0)goto fail;
	/* Reset ownership excludes other populated candidates sharing this line. */
	if((r=touch_reset(ts))!=0)goto fail;
	if((r=touch_detect(ts))!=0)goto fail;
	memzero(&ts->input,sizeof(ts->input));
	ts->input.name=ts->protocol->name;
	/* Each controller is named by its DT path, so two of them are told apart. */
	if(of_node_full_name(&dev->of,ts->phys,sizeof(ts->phys))<0)strlcpy(ts->phys,"input/ts",sizeof(ts->phys));
	ts->input.phys=ts->phys;
	ts->input.dev=dev;
	ts->input.id.bustype=BUS_I2C;
	ts->input.kind=INPUT_DEVICE_TOUCHSCREEN;
	if((r=touch_properties(ts))!=0)goto fail;
	if((r=of_irq_get(&dev->of,0,&ts->irq,&type))!=0)goto fail;
	if(type==IRQ_TYPE_NONE)type=IRQ_TYPE_EDGE_FALLING;
	if((r=irq_set_type(ts->irq,type))!=0&&r!=ENOTSUP)goto fail;
	if((r=input_register_device(&ts->input))!=0)goto fail;
	ts->input_registered=true;
	ts->worker=task_create_kernel_ex("touch-irq",touch_worker,ts,TASK_PRIORITY_DEFAULT,false);
	if(!ts->worker){r=errno?:ENOMEM;goto fail;}
	if((r=irq_register(ts->irq,touch_irq,ts,ts->protocol->name))!=0)goto fail;
	ts->irq_registered=true;
	irq_disable(ts->irq);
	ts->running=true;
	if(ts->protocol->start&&(r=ts->protocol->start(ts))!=0)goto fail;
	if((r=task_start(ts->worker))!=0)goto fail;
	ts->worker_started=true;
	irq_enable(ts->irq);
	dev_info(dev,"%s, %ux%u, %u contacts, IRQ %u type %#x registered",ts->protocol->name,ts->prop.max_x+1,ts->prop.max_y+1,ts->slots,ts->irq,type);
	return 0;
fail:
	cleanup=touch_cleanup(ts);
	if(cleanup)dev->remove_pending=true;
	return cleanup?:r;
}

int touch_remove(device*dev){
	return touch_cleanup(dev->data);
}
