/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-lpg.h"
#include<stdlib.h>

static int lpg_led_set(led_device*led,unsigned brightness){
	lpg_led*lled=led?led->private:NULL;
	lpg_channel*channel;
	qcom_lpg*lpg;
	uint8_t triled;
	int r;
	if(!lled||!(channel=lled->channel)||!(lpg=channel->lpg))return EINVAL;
	do{
		r=mutex_lock(&lpg->lock);
	}while(r==EINTR);
	if(r)return r;
	if((r=lpg_pattern_clear(channel))!=0)goto out;
	if(brightness){
		r=lpg_calculate_period(channel,LPG_LED_PERIOD_NS);
		if(r)goto out;
		lpg_calculate_duty(channel,(uint64_t)brightness*channel->period_ns/LPG_LED_MAX_BRIGHTNESS);
	}
	channel->enabled=brightness!=0;
	if((r=lpg_apply_channel(channel))!=0)goto out;
	triled=lpg->triled_enabled;
	if(channel->enabled)triled|=channel->triled_mask;
	else triled&=(uint8_t)~channel->triled_mask;
	if(lpg->desc->triled_base&&triled!=lpg->triled_enabled){
		r=lpg_write_byte(lpg,lpg->desc->triled_base+TRILED_ENABLE_CTL,triled);
		if(!r)lpg->triled_enabled=triled;
	}
	if(!r)lled->brightness=brightness;
out:
	mutex_unlock(&lpg->lock);
	return r;
}

static int lpg_led_get(led_device*led,unsigned*brightness){
	lpg_led*lled=led?led->private:NULL;
	if(!lled||!brightness)return EINVAL;
	*brightness=lled->brightness;
	return 0;
}

static int lpg_led_pattern(led_device*led,const led_pattern*pattern,unsigned count,int repeat){
	lpg_led*lled=led->private;
	lpg_channel*channel=lled->channel;
	qcom_lpg*lpg=channel->lpg;
	pwm_device pwm={.hwpwm=(unsigned)(channel-lpg->channels)};
	pwm_state state={.period_ns=LPG_LED_PERIOD_NS,.enabled=true};
	pwm_pattern_entry*steps;
	int r=EINVAL;
	if(count<4||(count&1)||count>128)return EINVAL;
	if(!(steps=zalloc(count/2*sizeof(*steps))))return ENOMEM;
	for(unsigned i=0;i<count;i+=2){
		if(pattern[i].brightness!=pattern[i+1].brightness||pattern[i+1].delta_t)goto out;
		steps[i/2]=(pwm_pattern_entry){.duty_cycle_ns=state.period_ns*pattern[i].brightness/led->max_brightness,
			.duration_ms=pattern[i].delta_t};
	}
	unsigned flags=PWM_PATTERN_RAMP_UP|PWM_PATTERN_PAUSE_HI|PWM_PATTERN_PAUSE_LO;
	if(repeat==-1)flags|=PWM_PATTERN_LOOP;
	r=lpg_pwm_pattern(&lpg->chip,&pwm,&state,steps,count/2,flags);
	if(!r&&lpg->desc->triled_base){
		mutex_lock_uninterruptible(&lpg->lock);
		r=lpg_write_byte(lpg,lpg->desc->triled_base+TRILED_ENABLE_CTL,lpg->triled_enabled|channel->triled_mask);
		if(!r)lpg->triled_enabled|=channel->triled_mask;
		else (void)lpg_pattern_clear(channel);
		mutex_unlock(&lpg->lock);
	}
out:
	free(steps);
	return r;
}

static int lpg_led_pattern_clear(led_device*led){
	return lpg_led_set(led,0);
}

/* What lpg_pwm_pattern() accepts: the LUT found, ticks below 512 ms, 255 tick pauses. */
static int lpg_led_pattern_limits(led_device*led,led_pattern_limits*limits){
	lpg_led*lled=led?led->private:NULL;
	lpg_channel*channel;
	const lpg_desc*desc;
	if(!lled||!limits||!(channel=lled->channel)||!channel->lpg)return EINVAL;
	desc=channel->lpg->desc;
	*limits=(led_pattern_limits){
		.min_interval_ms=1,.max_interval_ms=511,
		.uniform_intervals=true,.max_pause_intervals=255,
	};
	if(desc->lut_base&&desc->lut_size>=2&&desc->lut_size<=64&&
		(channel->subtype==LPG_SUBTYPE_LPG||channel->subtype==LPG_SUBTYPE_LPG_LITE))
		limits->max_steps=desc->lut_size;
	return 0;
}

static const led_ops lpg_led_ops={
	.set_brightness=lpg_led_set,
	.get_brightness=lpg_led_get,
	.pattern_set=lpg_led_pattern,.pattern_clear=lpg_led_pattern_clear,
	.pattern_limits=lpg_led_pattern_limits,
};

static size_t lpg_append_uint(char*out,size_t length,size_t at,unsigned value){
	char digits[10];
	unsigned count=0;
	do{
		digits[count++]=(char)('0'+value%10U);
		value/=10U;
	}while(value&&count<sizeof(digits));
	while(count&&at+1U<length)out[at++]=digits[--count];
	if(at<length)out[at]=0;
	return at;
}

static void lpg_make_name(qcom_lpg*lpg,char*out,size_t length,unsigned channel){
	size_t at;
	strlcpy(out,"qcom-lpg",length);
	at=strlen(out);
	at=lpg_append_uint(out,length,at,lpg->spmi.controller->id);
	if(at+1U<length)out[at++]='-';
	at=lpg_append_uint(out,length,at,lpg->spmi.sid);
	if(channel&&at+3U<length){
		out[at++]='-';
		out[at++]='c';
		at=lpg_append_uint(out,length,at,channel);
	}
	if(at<length)out[at]=0;
}

static int lpg_register_led_node(qcom_lpg*lpg,fdt tree,int node){
	lpg_led*lled;
	lpg_channel*channel;
	const char*label,*trigger,*state;
	uint32_t reg;
	int length,r;
	if(
		lpg->num_leds>=LPG_MAX_LEDS||fdt_getprop_u32(tree,node,"reg",0,&reg)<0||
		!reg||reg>lpg->desc->num_channels
	)return EINVAL;
	channel=&lpg->channels[reg-1U];
	if(channel->in_use)return EBUSY;
	lled=&lpg->leds[lpg->num_leds];
	memzero(lled,sizeof(*lled));
	lled->channel=channel;
	label=fdt_getprop(tree,node,"label",&length);
	if(label&&length>1)strlcpy(lled->name,label,sizeof(lled->name));
	else lpg_make_name(lpg,lled->name,sizeof(lled->name),reg);
	lled->led=(led_device){
		.name=lled->name,
		.dev=lpg->dev,
		.node={.fdt=lpg->dev->of.fdt,.node=node},
		.ops=&lpg_led_ops,
		.private=lled,
		.max_brightness=LPG_LED_MAX_BRIGHTNESS,
	};
	channel->in_use=true;
	if((r=led_device_register(&lled->led))!=0){
		channel->in_use=false;
		return r;
	}
	lled->registered=true;
	lpg->num_leds++;
	state=fdt_getprop(tree,node,"default-state",&length);
	if(state&&length>1&&!strcmp(state,"on")){
		if((r=led_set_brightness(&lled->led,LPG_LED_MAX_BRIGHTNESS))!=0)
			return r;
	}
	trigger=fdt_getprop(tree,node,"linux,default-trigger",&length);
	if(trigger&&length>1){
		led_trigger parsed;
		if(!led_trigger_from_name(trigger,&parsed)&&(r=led_set_trigger(&lled->led,parsed))!=0)return r;
	}
	return 0;
}

bool lpg_is_pwm_child(fdt tree,int node){
	const char*name;
	const void*duty;
	int length;
	if(!tree||node<0)return false;
	name=fdt_get_name(tree,node,NULL);
	duty=fdt_getprop(tree,node,"qcom,duty",&length);
	return name&&!strcmp(name,"qcom,pwm")&&duty&&length==(int)sizeof(uint32_t);
}

static int lpg_register_leds(qcom_lpg*lpg){
	fdt tree=of_node_get_fdt(&lpg->dev->of);
	int child,node,r;
	if(!tree)return ENODEV;
	for(child=fdt_first_subnode(tree,lpg->dev->of.node);child>=0;child=fdt_next_subnode(tree,child)){
		const char*name=fdt_get_name(tree,child,NULL);
		if(!fdt_is_enabled(tree,child))continue;
		/* The PWM child carries the default duty, not an LED description. */
		if(lpg_is_pwm_child(tree,child))continue;
		if(name&&!strcmp(name,"multi-led")){
			for(node=fdt_first_subnode(tree,child);node>=0;node=fdt_next_subnode(tree,node)){
				if(!fdt_is_enabled(tree,node))continue;
				if((r=lpg_register_led_node(lpg,tree,node))!=0)return r;
			}
		}else if((r=lpg_register_led_node(lpg,tree,child))!=0)return r;
	}
	return 0;
}

static int lpg_unregister_leds(qcom_lpg*lpg){
	int r;
	while(lpg->num_leds){
		lpg_led*lled=&lpg->leds[lpg->num_leds-1];
		if(lled->registered&&(r=led_device_unregister(&lled->led))!=0)return r;
		if(lled->channel)lled->channel->in_use=false;
		lled->registered=false;
		lpg->num_leds--;
	}
	return 0;
}

static int lpg_parse_dtest(qcom_lpg*lpg){
	fdt tree=of_node_get_fdt(&lpg->dev->of);
	int count=of_count_u32(&lpg->dev->of,"qcom,dtest");
	if(!tree)return ENODEV;
	if(!fdt_getprop(tree,lpg->dev->of.node,"qcom,dtest",NULL))return 0;
	if(count<0)return EINVAL;
	if(count!=(int)(lpg->desc->num_channels*2U))return EINVAL;
	for(unsigned i=0;i<lpg->desc->num_channels;i++){
		lpg_channel*channel=&lpg->channels[i];
		if(
			of_read_u32_index(&lpg->dev->of,"qcom,dtest",(int)(i*2U),&channel->dtest_line)!=0||
			of_read_u32_index(&lpg->dev->of,"qcom,dtest",(int)(i*2U+1U),&channel->dtest_value)!=0||
			channel->dtest_line>4U||channel->dtest_value>UINT8_MAX
		)return EINVAL;
	}
	return 0;
}

static int lpg_init_triled(qcom_lpg*lpg){
	uint32_t source;
	int r;
	if(!lpg->desc->triled_base)return 0;
	if(lpg->desc->triled_has_source){
		if(of_read_u32(&lpg->dev->of,"qcom,power-source",&source)!=0||source==2U||source>3U)return EINVAL;
		if((r=lpg_write_byte(lpg,lpg->desc->triled_base+TRILED_SRC_SEL,(uint8_t)source))!=0)return r;
	}
	if(lpg->desc->triled_has_atc&&(r=lpg_write_byte(lpg,lpg->desc->triled_base+TRILED_ATC_CTL,0))!=0)
		return r;
	return lpg_write_byte(lpg,lpg->desc->triled_base+TRILED_ENABLE_CTL,0);
}

static int lpg_init_channels(qcom_lpg*lpg){
	int r;
	for(unsigned i=0;i<lpg->desc->num_channels;i++){
		const lpg_channel_data*data=&lpg->desc->channels[i];
		lpg_channel*channel=&lpg->channels[i];
		bool supported;
		*channel=(lpg_channel){
			.lpg=lpg,
			.base=data->base,
			.triled_mask=data->triled_mask,
			.sdam_offset=data->sdam_offset,
		};
		if((r=lpg_read(lpg,channel->base+LPG_SUBTYPE_REG,&channel->subtype,1))!=0)return r;
		supported=channel->subtype==LPG_SUBTYPE_LPG||channel->subtype==LPG_SUBTYPE_PWM;
		supported|=channel->subtype==LPG_SUBTYPE_HI_RES_PWM||channel->subtype==LPG_SUBTYPE_LPG_LITE;
		if(!supported)return ENODEV;
	}
	return 0;
}

static int lpg_apply_dtest(qcom_lpg*lpg){
	int r;
	for(unsigned i=0;i<lpg->desc->num_channels;i++){
		lpg_channel*channel=&lpg->channels[i];
		if(!channel->dtest_line)continue;
		if(
			(r=lpg_write_byte(lpg,channel->base+LPG_SEC_ACCESS_REG,0xa5))!=0||
			(r=lpg_write_byte(lpg,channel->base+LPG_DTEST_REG(channel->dtest_line),(uint8_t)channel->dtest_value))!=0
		)return r;
	}
	return 0;
}

static int lpg_disable_outputs(qcom_lpg*lpg){
	int r,first=0;
	do{
		r=mutex_lock(&lpg->lock);
	}while(r==EINTR);
	if(r)return r;
	for(unsigned i=0;i<lpg->desc->num_channels;i++){
		if(!lpg->channels[i].base)continue;
		if((r=lpg_pattern_clear(&lpg->channels[i]))!=0){if(!first)first=r;continue;}
		lpg->channels[i].enabled=false;
		r=lpg_apply_channel(&lpg->channels[i]);
		if(r&&!first)first=r;
	}
	if(lpg->desc->triled_base){
		r=lpg_write_byte(lpg,lpg->desc->triled_base+TRILED_ENABLE_CTL,0);
		if(r&&!first)first=r;
		if(!r)lpg->triled_enabled=0;
	}
	mutex_unlock(&lpg->lock);
	return first;
}

static pwm_device*lpg_qpnp_xlate(pwm_chip*chip,const uint32_t*args,unsigned count){
	if(count!=2||args[0]){errno=EINVAL;return NULL;}
	pwm_device*pwm=&chip->pwms[0];
	pwm->args=(pwm_state){.period_ns=args[1]};
	pwm->args_valid=args[1]!=0;
	return pwm;
}

static int lpg_probe(device*dev){
	qcom_lpg*lpg;
	int r;
	if(
		!dev||!(lpg=dev->data)||!dev->of.match||!(lpg->desc=dev->of.match->data)||
		!lpg->desc->num_channels||lpg->desc->num_channels>LPG_MAX_CHANNELS
	)
		return EINVAL;
	memzero(lpg,sizeof(*lpg));
	lpg->dev=dev,lpg->desc=dev->of.match->data;
	if(!lpg->desc->channels){
		uint32_t base;
		if(of_read_u32_index(&dev->of,"reg",0,&base)||base>0xff00)return EINVAL;
		lpg->single_channel.base=base;
		lpg->single_desc=(lpg_desc){.num_channels=1,.channels=&lpg->single_channel};
		uint32_t lut,size;
		int index=fdt_stringlist_search(device_get_fdt(dev),dev->of.node,"reg-names","qpnp-lpg-lut-base");
		if(index>=0){
			if(of_read_u32_index(&dev->of,"reg",index*2,&lut)||
				of_read_u32(&dev->of,"qcom,lpg-lut-size",&size)||
				of_read_u32(&dev->of,"qcom,ramp-index",&lpg->ramp_index)||
				(lut&255)!=0x42||lut>0xff00||size<4||size>126||(size&1)||lpg->ramp_index>=8)return EINVAL;
			lpg->single_desc.lut_base=lut-0x42;
			lpg->single_desc.lut_size=size/2;
			lpg->lut_first=1;
		}
		lpg->desc=&lpg->single_desc;
	}
	mutex_init(&lpg->lock,"qcom-lpg");
	for(unsigned i=0;i<lpg->desc->num_channels;i++)
		if((r=spmi_device_init_at(dev,&lpg->spmi,lpg->desc->channels[i].base))!=0)return r;
	if(lpg->desc->lut_base&&
		(r=spmi_device_init_at(dev,&lpg->spmi,lpg->desc->lut_base))!=0)return r;
	if(lpg->desc->triled_base&&
		(r=spmi_device_init_at(dev,&lpg->spmi,lpg->desc->triled_base))!=0)return r;
	lpg_make_name(lpg,lpg->chip_name,sizeof(lpg->chip_name),lpg->single_channel.base);
	if(!lpg->single_channel.base){
		/* Downstream trees can describe one LPG block with several sibling nodes. */
		const char*node=fdt_get_name(device_get_fdt(dev),dev->of.node,NULL);
		if(node&&*node){
			strlcat(lpg->chip_name,"-",sizeof(lpg->chip_name));
			strlcat(lpg->chip_name,node,sizeof(lpg->chip_name));
		}
	}
	if(
		(r=lpg_init_channels(lpg))!=0||(r=lpg_parse_dtest(lpg))!=0||
		(r=lpg_init_triled(lpg))!=0||(r=lpg_apply_dtest(lpg))!=0||
		(r=lpg_register_leds(lpg))!=0
	)goto fail;
	lpg->chip=(pwm_chip){
		.name=lpg->chip_name,
		.dev=dev,
		.npwm=lpg->desc->num_channels,
		.pwms=lpg->pwms,
		.ops=&lpg_pwm_ops,
		.of_cells=2,
		.of_xlate=lpg->single_channel.base?lpg_qpnp_xlate:NULL,
	};
	if((r=pwmchip_add(&lpg->chip))!=0)goto fail;
	lpg->chip_registered=true;
	dev_info(dev,"Qualcomm LPG/PWM SID %u with %u channel(s)",lpg->spmi.sid,lpg->desc->num_channels);
	return 0;
fail:
	{
		int cleanup=lpg_unregister_leds(lpg);
		if(!cleanup)cleanup=lpg_disable_outputs(lpg);
		if(cleanup)dev->remove_pending=true;
		return cleanup?:r;
	}
}

static int lpg_remove(device*dev){
	qcom_lpg*lpg;
	int r=0;
	if(!dev||!(lpg=dev->data))return EINVAL;
	if(lpg->chip_registered){
		if((r=pwmchip_remove(&lpg->chip))!=0)return r;
		lpg->chip_registered=false;
	}
	if((r=lpg_unregister_leds(lpg))!=0)return r;
	return lpg_disable_outputs(lpg);
}

static const lpg_channel_data pm660l_channels[]={
	{0xb100,BIT(5),0},{0xb200,BIT(6),0},{0xb300,BIT(7),0},{0xb400,0,0},
};
static const lpg_channel_data pm8916_channels[]={{0xbc00,0,0}};
static const lpg_channel_data pm8941_channels[]={
	{0xb100,0,0},{0xb200,0,0},{0xb300,0,0},{0xb400,0,0},
	{0xb500,BIT(5),0},{0xb600,BIT(6),0},{0xb700,BIT(7),0},{0xb800,0,0},
};
static const lpg_channel_data pmi8950_channels[]={{0xb000,0,0}};
static const lpg_channel_data pm8994_channels[]={
	{0xb100,0,0},{0xb200,0,0},{0xb300,0,0},
	{0xb400,0,0},{0xb500,0,0},{0xb600,0,0},
};
static const lpg_channel_data pmi632_channels[]={
	{0xb300,BIT(7),0x48},{0xb400,BIT(6),0x56},{0xb500,BIT(5),0x64},
	{0xb600,0,0},{0xb700,0,0},
};
static const lpg_channel_data pmi8994_channels[]={
	{0xb100,BIT(5),0},{0xb200,BIT(6),0},{0xb300,BIT(7),0},{0xb400,0,0},
};
static const lpg_channel_data pmi8998_channels[]={
	{0xb100,0,0},{0xb200,0,0},{0xb300,BIT(5),0},
	{0xb400,BIT(6),0},{0xb500,BIT(7),0},{0xb600,0,0},
};
static const lpg_channel_data pm8150b_channels[]={
	{0xb100,BIT(7),0},{0xb200,BIT(6),0},
};
static const lpg_channel_data pm8150l_channels[]={
	{0xb100,BIT(7),0},{0xb200,BIT(6),0},{0xb300,BIT(5),0},
	{0xbc00,0,0},{0xbd00,0,0},
};
static const lpg_channel_data pm8350c_channels[]={
	{0xe800,BIT(7),0x48},{0xe900,BIT(6),0x56},
	{0xea00,BIT(5),0x64},{0xeb00,0,0},
};
static const lpg_channel_data pmk8550_channels[]={
	{0xe800,0,0},{0xe900,0,0},
};

static const lpg_desc pm660l_desc={0xb000,49,0xd000,true,true,ARRAY_SIZE(pm660l_channels),pm660l_channels};
static const lpg_desc pm8916_desc={0,0,0,false,false,ARRAY_SIZE(pm8916_channels),pm8916_channels};
static const lpg_desc pm8941_desc={0xb000,64,0xd000,true,true,ARRAY_SIZE(pm8941_channels),pm8941_channels};
static const lpg_desc pmi8950_desc={0,0,0,false,false,ARRAY_SIZE(pmi8950_channels),pmi8950_channels};
static const lpg_desc pm8994_desc={0xb000,64,0,false,false,ARRAY_SIZE(pm8994_channels),pm8994_channels};
static const lpg_desc pmi632_desc={0,64,0xd000,false,false,ARRAY_SIZE(pmi632_channels),pmi632_channels};
static const lpg_desc pmi8994_desc={0xb000,24,0xd000,true,true,ARRAY_SIZE(pmi8994_channels),pmi8994_channels};
static const lpg_desc pmi8998_desc={0xb000,49,0xd000,false,false,ARRAY_SIZE(pmi8998_channels),pmi8998_channels};
static const lpg_desc pm8150b_desc={0xb000,24,0xd000,false,false,ARRAY_SIZE(pm8150b_channels),pm8150b_channels};
static const lpg_desc pm8150l_desc={0xb000,48,0xd000,false,false,ARRAY_SIZE(pm8150l_channels),pm8150l_channels};
static const lpg_desc pm8350c_desc={0,122,0xef00,false,false,ARRAY_SIZE(pm8350c_channels),pm8350c_channels};
static const lpg_desc pmk8550_desc={0,0,0,false,false,ARRAY_SIZE(pmk8550_channels),pmk8550_channels};
static const lpg_desc qpnp_pwm_desc={.num_channels=1};

static const of_match lpg_matches[]={
	{"qcom,qpnp-pwm",&qpnp_pwm_desc},
	{"qcom,pm660l-lpg",&pm660l_desc},
	{"qcom,pm8150b-lpg",&pm8150b_desc},
	{"qcom,pm8150l-lpg",&pm8150l_desc},
	{"qcom,pm6150l-lpg",&pm8150l_desc},
	{"qcom,pm8350c-pwm",&pm8350c_desc},
	{"qcom,pm8550-pwm",&pm8350c_desc},
	{"qcom,pmh0101-pwm",&pm8350c_desc},
	{"qcom,pm8916-pwm",&pm8916_desc},
	{"qcom,pm8937-pwm",&pm8916_desc},
	{"qcom,pm8941-lpg",&pm8941_desc},
	{"qcom,pm8994-lpg",&pm8994_desc},
	{"qcom,pmc8180c-lpg",&pm8150l_desc},
	{"qcom,pmi632-lpg",&pmi632_desc},
	{"qcom,pmi8950-pwm",&pmi8950_desc},
	{"qcom,pmi8994-lpg",&pmi8994_desc},
	{"qcom,pmi8998-lpg",&pmi8998_desc},
	{"qcom,pmk8550-pwm",&pmk8550_desc},
	{NULL,NULL},
};

static driver lpg_driver={
	.id="qcom-lpg",
	.name="Qualcomm PMIC LPG/PWM",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_lpg),
	.probe=lpg_probe,
	.remove=lpg_remove,
	.of=(of_match*)lpg_matches,
};

REGISTER_DRIVER(lpg_driver);
