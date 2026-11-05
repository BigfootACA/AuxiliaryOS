/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm three/four-channel SPMI flash and torch LED controller. */

#define TAG "qcom-spmi-flash"
#include"qcom-flash.h"

static const char*const qcom_led_colors[QCOM_LED_COLOR_COUNT]={
	"white","red","green","blue","amber","violet","yellow","ir",
	"multi","rgb","purple","orange","pink","cyan","lime",
};

int qcom_flash_read(qcom_flash_controller*flash,uint16_t offset,uint8_t*value){
	if(unlikely(!flash||!value||flash->base>UINT16_MAX-offset))return ERANGE;
	return spmi_read(&flash->spmi,(uint16_t)(flash->base+offset),value,1);
}

int qcom_flash_write(qcom_flash_controller*flash,uint16_t offset,uint8_t value){
	if(unlikely(!flash||flash->base>UINT16_MAX-offset))return ERANGE;
	return spmi_write(&flash->spmi,(uint16_t)(flash->base+offset),&value,1);
}

static int qcom_flash_update(qcom_flash_controller*flash,uint16_t offset,uint8_t mask,uint8_t value){
	if(unlikely(!flash||flash->base>UINT16_MAX-offset))return ERANGE;
	return spmi_update_bits(&flash->spmi,(uint16_t)(flash->base+offset),mask,value);
}

static uint8_t qcom_flash_led_mask(const qcom_flash_led*led){
	uint8_t mask=0;
	for(unsigned i=0;i<led->source_count;i++)mask|=BIT(led->sources[i]);
	return mask;
}

static int qcom_flash_fault_status(qcom_flash_led*led,unsigned*fault){
	qcom_flash_controller*flash=led->controller;
	uint8_t status1,status2,status3,short_mask=0,timeout_mask=0;
	int r;
	if(unlikely(!fault))return EINVAL;
	if((r=qcom_flash_read(flash,flash->registers.status1,&status1))!=0)return r;
	if((r=qcom_flash_read(flash,flash->registers.status2,&status2))!=0)return r;
	if((r=qcom_flash_read(flash,flash->registers.status3,&status3))!=0)return r;
	*fault=0;
	for(unsigned i=0;i<led->source_count;i++){
		short_mask|=BIT(led->sources[i]*2U);
		timeout_mask|=flash->kind==QCOM_FLASH_4CH?
			BIT(led->sources[i]*2U):BIT(led->sources[i]);
	}
	if(status1&short_mask)*fault|=LED_FLASH_FAULT_SHORT_CIRCUIT;
	if(status3&timeout_mask)*fault|=LED_FLASH_FAULT_TIMEOUT;
	if(flash->kind==QCOM_FLASH_4CH){
		if(status2&(BIT(6)|BIT(5)|BIT(4)))
			*fault|=LED_FLASH_FAULT_OVER_TEMPERATURE;
		if(status2&(BIT(3)|BIT(2)|BIT(1)))
			*fault|=LED_FLASH_FAULT_OVER_CURRENT;
		if(status2&BIT(0))*fault|=LED_FLASH_FAULT_INPUT_VOLTAGE;
	}else{
		if(status2&(BIT(3)|BIT(2)|BIT(1)|BIT(0)))
			*fault|=LED_FLASH_FAULT_OVER_TEMPERATURE;
		if(status2&(BIT(7)|BIT(6)|BIT(5)))
			*fault|=LED_FLASH_FAULT_OVER_CURRENT;
		if(status2&BIT(4))*fault|=LED_FLASH_FAULT_INPUT_VOLTAGE;
	}
	return 0;
}

static int qcom_flash_program_current(qcom_flash_led*led,uint32_t current_ua,bool flash_mode){
	qcom_flash_controller*flash=led->controller;
	uint32_t per_channel=(current_ua+led->source_count-1U)/led->source_count;
	uint32_t step=flash_mode?QCOM_FLASH_FLASH_STEP_UA:
		QCOM_FLASH_TORCH_STEP_UA;
	uint8_t ires_mask=0,ires_value=0;
	unsigned shift;
	int r;
	for(unsigned i=0;i<led->source_count;i++){
		uint8_t channel=led->sources[i];
		uint32_t steps=per_channel/step;
		uint8_t target=(uint8_t)MIN(steps?steps-1U:0U,0x7fU);
		if((r=qcom_flash_write(
			flash,
			(uint16_t)(flash->registers.itarget+channel),
			target
		))!=0)return r;
		uint8_t timer=0;
		if(flash_mode){
			timer=(uint8_t)MIN(led->led.flash_timeout_us/QCOM_FLASH_TIMEOUT_STEP_US,0x7fU);
			if(timer)timer|=QCOM_FLASH_TIMER_ENABLE;
		}
		if((r=qcom_flash_write(
			flash,
			(uint16_t)(flash->registers.timer+channel),
			timer
		))!=0)return r;
		if((r=qcom_flash_write(
			flash,
			(uint16_t)(flash->registers.strobe+channel),
			QCOM_FLASH_STROBE_ACTIVE_HIGH
		))!=0)return r;
		shift=flash->kind==QCOM_FLASH_4CH?channel:channel*2U;
		if(flash->kind==QCOM_FLASH_4CH){
			ires_mask|=BIT(shift);
			if(!flash_mode)ires_value|=BIT(shift);
		}else{
			ires_mask|=(uint8_t)(3U<<shift);
			if(!flash_mode)ires_value|=(uint8_t)(3U<<shift);
		}
	}
	return qcom_flash_update(flash,flash->registers.iresolution,ires_mask,ires_value);
}

int qcom_flash_commit_channels(qcom_flash_controller*flash){
	uint8_t mask=(uint8_t)(BIT(flash->registers.channels)-1U);
	int r=qcom_flash_update(flash,flash->registers.channel_enable,mask,flash->enabled_channels);
	if(r)return r;
	return qcom_flash_update(
		flash,
		QCOM_FLASH_MODULE_ENABLE,
		QCOM_FLASH_MODULE_ENABLE_BIT,
		flash->enabled_channels?QCOM_FLASH_MODULE_ENABLE_BIT:0
	);
}

static int qcom_flash_enable_locked(qcom_flash_led*led,uint32_t requested,bool flash_mode){
	qcom_flash_controller*flash=led->controller;
	uint32_t available;
	uint8_t channels=qcom_flash_led_mask(led);
	unsigned fault;
	int r;
	for(unsigned index=0;index<flash->count;index++){
		qcom_flash_led*other=&flash->leds[index];
		if(other!=led&&other->current_ua&&(qcom_flash_led_mask(other)&channels))
			return requested?EBUSY:0;
	}
	if(flash->total_current_ua>=led->current_ua)
		flash->total_current_ua-=led->current_ua;
	else flash->total_current_ua=0;
	led->current_ua=0;
	flash->enabled_channels&=(uint8_t)~channels;
	if((r=qcom_flash_commit_channels(flash))!=0)return r;
	if(!requested)return 0;
	available=QCOM_FLASH_TOTAL_MAX_UA-flash->total_current_ua;
	if(requested>available)return EBUSY;
	if((r=qcom_flash_fault_status(led,&fault))!=0)return r;
	if(fault&~LED_FLASH_FAULT_TIMEOUT)return EIO;
	if((r=qcom_flash_program_current(led,requested,flash_mode))!=0)return r;
	flash->enabled_channels|=channels;
	if((r=qcom_flash_commit_channels(flash))!=0){
		flash->enabled_channels&=(uint8_t)~channels;
		(void)qcom_flash_commit_channels(flash);
		return r;
	}
	led->current_ua=requested,flash->total_current_ua+=requested;
	return 0;
}

static int qcom_flash_set(led_device*device,unsigned brightness){
	qcom_flash_led*led=device?device->private:NULL;
	qcom_flash_controller*flash=led?led->controller:NULL;
	uint32_t requested;
	int r;
	if(unlikely(!flash||brightness>device->max_brightness))return EINVAL;
	requested=(uint32_t)(((uint64_t)brightness*led->torch_max_ua+
		device->max_brightness-1U)/device->max_brightness);
	if((r=mutex_lock(&flash->lock))!=0)return r;
	r=qcom_flash_enable_locked(led,requested,false);
	mutex_unlock(&flash->lock);
	return r;
}

static int qcom_flash_get(led_device*device,unsigned*brightness){
	qcom_flash_led*led=device?device->private:NULL;
	qcom_flash_controller*flash=led?led->controller:NULL;
	uint8_t enabled;
	int r;
	if(unlikely(!flash||!brightness))return EINVAL;
	if((r=mutex_lock(&flash->lock))!=0)return r;
	r=qcom_flash_read(flash,flash->registers.channel_enable,&enabled);
	if(!r&&!(enabled&qcom_flash_led_mask(led)))*brightness=0;
	else if(!r)*brightness=(unsigned)MIN(
		(uint64_t)led->current_ua*device->max_brightness/led->torch_max_ua,
		device->max_brightness
	);
	mutex_unlock(&flash->lock);
	return r;
}

static const led_ops qcom_flash_led_ops={
	.set_brightness=qcom_flash_set,
	.get_brightness=qcom_flash_get,
};

static int qcom_flash_set_flash_brightness(led_device*device,unsigned microamp){
	(void)device,(void)microamp;
	/* The setting is committed atomically when software strobe is enabled. */
	return 0;
}

static int qcom_flash_set_flash_timeout(led_device*device,unsigned microseconds){
	(void)device;
	if(microseconds%QCOM_FLASH_TIMEOUT_STEP_US)return EINVAL;
	return 0;
}

static int qcom_flash_strobe_set(led_device*device,bool enable){
	qcom_flash_led*led=device?device->private:NULL;
	qcom_flash_controller*flash=led?led->controller:NULL;
	int r;
	if(unlikely(!flash))return EINVAL;
	if((r=mutex_lock(&flash->lock))!=0)return r;
	r=qcom_flash_enable_locked(led,enable?device->flash_brightness_ua:0,true);
	mutex_unlock(&flash->lock);
	return r;
}

static int qcom_flash_strobe_get(led_device*device,bool*enable){
	qcom_flash_led*led=device?device->private:NULL;
	qcom_flash_controller*flash=led?led->controller:NULL;
	uint8_t channels;
	int r;
	if(unlikely(!flash||!enable))return EINVAL;
	if((r=mutex_lock(&flash->lock))!=0)return r;
	r=qcom_flash_read(flash,flash->registers.channel_enable,&channels);
	if(!r)*enable=(channels&qcom_flash_led_mask(led))==
		qcom_flash_led_mask(led);
	mutex_unlock(&flash->lock);
	return r;
}

static int qcom_flash_get_fault(led_device*device,unsigned*fault){
	qcom_flash_led*led=device?device->private:NULL;
	qcom_flash_controller*flash=led?led->controller:NULL;
	int r;
	if(unlikely(!flash||!fault))return EINVAL;
	if((r=mutex_lock(&flash->lock))!=0)return r;
	r=qcom_flash_fault_status(led,fault);
	mutex_unlock(&flash->lock);
	return r;
}

static const led_flash_ops qcom_flash_ops={
	.set_flash_brightness=qcom_flash_set_flash_brightness,
	.set_flash_timeout=qcom_flash_set_flash_timeout,
	.set_strobe=qcom_flash_strobe_set,
	.get_strobe=qcom_flash_strobe_get,
	.get_fault=qcom_flash_get_fault,
};

static int qcom_flash_make_name(qcom_flash_led*led){
	char buffer[192];
	char*label=NULL,*function=NULL,*node_name=NULL;
	const char*color_name=NULL;
	uint32_t color,enumerator;
	int written,r=0;
	label=of_read_string(&led->node,"label",NULL);
	if(label){
		led->name=label;
		return 0;
	}
	function=of_read_string(&led->node,"function",NULL);
	if(of_read_u32(&led->node,"color",&color)==0&&color<ARRAY_SIZE(qcom_led_colors))color_name=qcom_led_colors[color];
	if(function){
		if(of_read_u32(&led->node,"function-enumerator",&enumerator)==0)
			written=snprintf(buffer,sizeof(buffer),"%s%s%s-%u",color_name?:"",color_name?":":"",function,enumerator);
		else written=snprintf(buffer,sizeof(buffer),"%s%s%s",color_name?:"",color_name?":":"",function);
	}else{
		node_name=of_get_name(&led->node,NULL);
		if(!node_name){
			r=ENOMEM;
			goto done;
		}
		written=snprintf(buffer,sizeof(buffer),"%s%s%s",color_name?:"",color_name?":":"",node_name);
	}
	if(written<=0||written>=(int)sizeof(buffer))r=ENAMETOOLONG;
	else if(!(led->name=strdup(buffer)))r=ENOMEM;
done:
	free(function),free(node_name);
	return r;
}

static int qcom_flash_parse_trigger(qcom_flash_led*led){
	char*name=of_read_string(&led->node,"linux,default-trigger",NULL);
	int r=0;
	if(!name)return 0;
	r=led_trigger_from_name(name,&led->default_trigger);
	if(r==ENOTSUP){
		dev_warn(led->controller->dev,"LED %s trigger %s is unavailable",led->name,name);
		r=0;
	}
	free(name);
	return r;
}

static int qcom_flash_parse_initial(qcom_flash_led*led){
	char*state=of_read_string(&led->node,"default-state",NULL);
	uint32_t value;
	if(!state||!strcmp(state,"off"))led->initial_brightness=0;
	else if(!strcmp(state,"on")){
		if(of_read_u32(&led->node,"default-brightness",&value)!=0)
			value=led->led.max_brightness;
		led->initial_brightness=MIN(value,led->led.max_brightness);
	}else if(!strcmp(state,"keep")){
		uint8_t enabled=0;
		(void)qcom_flash_read(led->controller,led->controller->registers.channel_enable,&enabled);
		led->initial_brightness=(enabled&qcom_flash_led_mask(led))?
			led->led.max_brightness:0;
	}else{
		free(state);
		return EINVAL;
	}
	free(state);
	return 0;
}

bool qcom_flash_downstream_led(const qcom_flash_controller*flash,int child){
	const char*name=fdt_get_name(of_node_get_fdt(&flash->dev->of),child,NULL);
	return name&&!strncmp(name,"qcom,flash_",11);
}

/* The torch node of the same channel carries the steady current of a downstream LED. */
static int qcom_flash_downstream_torch(qcom_flash_controller*flash,uint32_t id,uint32_t*milliamp){
	fdt tree=of_node_get_fdt(&flash->dev->of);
	int child;
	fdt_for_each_subnode(child,tree,flash->dev->of.node){
		of_node node={.fdt=flash->dev->of.fdt,.node=child};
		const char*name=fdt_get_name(tree,child,NULL);
		uint32_t value;
		if(!name||strncmp(name,"qcom,torch_",11)||!of_is_enabled(&node))continue;
		if(of_read_u32(&node,"qcom,id",&value)||value!=id)continue;
		return of_read_u32(&node,of_is_compatible(&flash->dev->of,"qcom,qpnp-flash-led-v2")?"qcom,max-current":"qcom,max-current-ma",milliamp);
	}
	return ENOENT;
}

static int qcom_flash_downstream_params(qcom_flash_led*led){
	qcom_flash_controller*flash=led->controller;
	uint32_t id,flash_ma,torch_ma,duration;
	int r;
	if((r=of_read_u32(&led->node,"qcom,id",&id))!=0)return r;
	if(id>=flash->registers.channels)return ERANGE;
	if(flash->used_channels&BIT(id))return EEXIST;
	if((r=of_read_u32(&led->node,of_is_compatible(&flash->dev->of,"qcom,qpnp-flash-led-v2")?"qcom,max-current":"qcom,max-current-ma",&flash_ma))!=0||!flash_ma)return r?:EINVAL;
	if(of_read_u32(&led->node,"qcom,duration-ms",&duration)||!duration)return EINVAL;
	if(qcom_flash_downstream_torch(flash,id,&torch_ma)||!torch_ma)torch_ma=MIN(flash_ma,QCOM_FLASH_MAX_TORCH_UA/1000U);
	led->sources[0]=(uint8_t)id,led->source_count=1;
	flash->used_channels|=BIT(id);
	led->torch_max_ua=MIN(torch_ma*1000U/QCOM_FLASH_TORCH_STEP_UA*QCOM_FLASH_TORCH_STEP_UA,QCOM_FLASH_MAX_TORCH_UA);
	led->flash_max_ua=MIN(flash_ma*1000U/QCOM_FLASH_FLASH_STEP_UA*QCOM_FLASH_FLASH_STEP_UA,QCOM_FLASH_MAX_FLASH_UA);
	led->flash_timeout_us=MIN(duration*1000U/QCOM_FLASH_TIMEOUT_STEP_US*QCOM_FLASH_TIMEOUT_STEP_US,QCOM_FLASH_TIMEOUT_MAX_US);
	if(!led->torch_max_ua||!led->flash_max_ua||!led->flash_timeout_us)return EINVAL;
	led->name=of_read_string(&led->node,"qcom,led-name",NULL);
	return 0;
}

static int qcom_flash_parse_params(qcom_flash_led*led){
	qcom_flash_controller*flash=led->controller;
	uint32_t value;
	int count,r;
	count=of_count_u32(&led->node,"led-sources");
	if(count<1||count>(int)QCOM_FLASH_MAX_SOURCES||count>(int)flash->registers.channels)return EINVAL;
	led->source_count=(uint8_t)count;
	for(int i=0;i<count;i++){
		if((r=of_read_u32_index(&led->node,"led-sources",i,&value))!=0)
			return r;
		if(!value||value>flash->registers.channels)return ERANGE;
		led->sources[i]=(uint8_t)(value-1U);
		for(int prior=0;prior<i;prior++)
			if(led->sources[prior]==led->sources[i])return EEXIST;
		flash->used_channels|=BIT(led->sources[i]);
	}
	if((r=of_read_u32(&led->node,"led-max-microamp",&value))!=0||!value)
		return r?:EINVAL;
	if(value<QCOM_FLASH_TORCH_STEP_UA||value%QCOM_FLASH_TORCH_STEP_UA)return EINVAL;
	led->torch_max_ua=MIN(value,QCOM_FLASH_MAX_TORCH_UA*led->source_count);
	if(of_read_u32(&led->node,"flash-max-microamp",&value)==0){
		if(value<QCOM_FLASH_FLASH_STEP_UA||value%QCOM_FLASH_FLASH_STEP_UA)return EINVAL;
		led->flash_max_ua=MIN(
			value,
			MIN(QCOM_FLASH_MAX_FLASH_UA*led->source_count,QCOM_FLASH_TOTAL_MAX_UA)
		);
		if(of_read_u32(&led->node,"flash-max-timeout-us",&value)!=0||!value)return EINVAL;
		led->flash_timeout_us=MIN(value,QCOM_FLASH_TIMEOUT_MAX_US);
		if(led->flash_timeout_us%QCOM_FLASH_TIMEOUT_STEP_US)return EINVAL;
	}
	return 0;
}

int qcom_flash_add_led(qcom_flash_controller*flash,int child){
	qcom_flash_led*led=&flash->leds[flash->count];
	uint32_t clamp;
	int r;
	memzero(led,sizeof(*led));
	led->controller=flash;
	led->node=(of_node){
		.fdt=flash->dev->of.fdt,
		.node=child,
	};
	r=qcom_flash_downstream_led(flash,child)?qcom_flash_downstream_params(led):qcom_flash_parse_params(led);
	if(r)return r;
	clamp=led->torch_max_ua/led->source_count/QCOM_FLASH_TORCH_STEP_UA;
	if(clamp)clamp--;
	flash->torch_clamp=(uint8_t)MAX(flash->torch_clamp,MIN(clamp,0x7fU));
	if(!led->name&&(r=qcom_flash_make_name(led))!=0)return r;
	led->led=(led_device){
		.name=led->name,
		.dev=flash->dev,
		.ops=&qcom_flash_led_ops,
		.private=led,
		.max_brightness=QCOM_FLASH_LED_FULL,
		.trigger=LED_TRIGGER_NONE,
	};
	if(led->flash_max_ua){
		led->led.flash_ops=&qcom_flash_ops;
		led->led.flash_brightness_max_ua=led->flash_max_ua;
		led->led.flash_brightness_ua=MIN(led->flash_max_ua,1000000U);
		led->led.flash_timeout_max_us=led->flash_timeout_us;
		led->led.flash_timeout_us=led->flash_timeout_us;
	}
	if((r=qcom_flash_parse_initial(led))!=0)return r;
	if((r=qcom_flash_parse_trigger(led))!=0)return r;
	if((r=led_device_register(&led->led))!=0)return r;
	led->registered=true;
	return 0;
}
