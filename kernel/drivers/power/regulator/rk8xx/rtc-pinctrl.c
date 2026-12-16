#define TAG "rk8xx-rtc-pinctrl"
#include "rk8xx-private.h"

static int rk8xx_rtc_read_alarm(device*dev,rtc_alarm*alarm){
	rk8xx_data*data=dev?dev->data:NULL;
	rk8xx_calendar calendar;
	uint8_t values[6],interrupt;
	int r;
	if(unlikely(!data||!data->rtc_regs||!alarm))return EINVAL;
	r=rk8xx_bulk_read(data,data->rtc_regs->alarm_seconds,values,sizeof(values));
	if(r)return r;
	r=rk8xx_decode_calendar(values,false,&calendar);
	if(r)return r;
	r=rk8xx_raw_to_time(&calendar,&alarm->time.tv_sec);
	if(r)return r;
	r=rk8xx_read(data,data->rtc_regs->interrupt,&interrupt);
	if(r)return r;
	alarm->time.tv_nsec=0;
	alarm->enabled=!!(interrupt&BIT(3));
	alarm->pending=false;
	return 0;
}

static int rk8xx_rtc_alarm_enable_locked(rk8xx_data*data,bool enable){
	uint8_t interrupt;
	int r;
	if((r=rk8xx_read_unlocked(data,data->rtc_regs->interrupt,
		&interrupt)))return r;
	if(enable)interrupt|=BIT(3);
	else interrupt&=(uint8_t)~BIT(3);
	if((r=rk8xx_write_unlocked(data,data->rtc_regs->interrupt,
		interrupt)))return r;
	if(!enable)r=rk8xx_write_unlocked(data,data->rtc_regs->status,0xfe);
	return r;
}

int rk8xx_rtc_alarm_enable(device*dev,bool enable){
	rk8xx_data*data=dev?dev->data:NULL;
	int r;
	if(unlikely(!data||!data->rtc_regs))return EINVAL;
	if((r=mutex_lock(&data->lock)))return r;
	r=rk8xx_rtc_alarm_enable_locked(data,enable);
	mutex_unlock(&data->lock);
	return r;
}

static int rk8xx_rtc_set_alarm(device*dev,const rtc_alarm*alarm){
	rk8xx_data*data=dev?dev->data:NULL;
	rk8xx_calendar calendar;
	uint8_t values[6];
	int r;
	if(unlikely(!data||!data->rtc_regs||!alarm))return EINVAL;
	if(!alarm->enabled)return rk8xx_rtc_alarm_enable(dev,false);
	if(alarm->time.tv_nsec)return EINVAL;
	if((r=rk8xx_time_to_raw(alarm->time.tv_sec,&calendar))!=0)return r;
	if(calendar.year<2000||calendar.year>=2100)return ERANGE;
	rk8xx_encode_calendar(&calendar,values,false);
	if((r=mutex_lock(&data->lock)))return r;
	r=rk8xx_rtc_alarm_enable_locked(data,false);
	for(size_t index=0;!r&&index<sizeof(values);index++)
		r=rk8xx_write_unlocked(data,
			(uint16_t)(data->rtc_regs->alarm_seconds+index),
			values[index]);
	if(!r)r=rk8xx_rtc_alarm_enable_locked(data,true);
	mutex_unlock(&data->lock);
	return r;
}

const rtc_ops rk8xx_rtc_ops={
	.read_time=rk8xx_rtc_read_time,
	.set_time=rk8xx_rtc_set_time,
	.read_alarm=rk8xx_rtc_read_alarm,
	.set_alarm=rk8xx_rtc_set_alarm,
	.alarm_enable=rk8xx_rtc_alarm_enable,
	.alarm_granularity_sec=1,
	.alarm_range_min_sec=946684800LL,
	.alarm_range_max_sec=4102444799LL,
};

#ifdef CONFIG_SELFTEST
static void(*rk8xx_rtc_test_hook)(void*);
static void*rk8xx_rtc_test_priv;

void rk8xx_rtc_test_set_irq_hook(void(*hook)(void*),void*priv){
	__atomic_store_n(&rk8xx_rtc_test_priv,priv,__ATOMIC_RELEASE);
	__atomic_store_n(&rk8xx_rtc_test_hook,hook,__ATOMIC_RELEASE);
}
#endif

void rk8xx_pwrkey_report(rk8xx_data*data,bool pressed){
	if(!data||!data->pwrkey_registered)return;
	input_report_key(&data->pwrkey_input,KEY_POWER,pressed);
	input_sync(&data->pwrkey_input);
}

int rk8xx_register_pwrkey(rk8xx_data*data){
	int r;
	if(!data||!rk8xx_get_pwrkey_irq(data->variant))return 0;
	memzero(&data->pwrkey_input,sizeof(data->pwrkey_input));
	data->pwrkey_input.name="rk8xx pwrkey";
	data->pwrkey_input.phys="rk8xx_pwrkey/input0";
	data->pwrkey_input.dev=data->dev;
	data->pwrkey_input.driver_data=data;
	data->pwrkey_input.kind=INPUT_DEVICE_BUTTONS;
	data->pwrkey_input.id.bustype=BUS_HOST;
	if((r=input_set_capability(&data->pwrkey_input,EV_KEY,KEY_POWER))!=0)
		return r;
	if((r=input_register_device(&data->pwrkey_input))!=0)return r;
	data->pwrkey_registered=true;
	r=input_power_policy_init();
	if(r&&r!=EEXIST){
		(void)input_unregister_device(&data->pwrkey_input);
		data->pwrkey_registered=false;
		return r;
	}
	return 0;
}

int rk8xx_unregister_pwrkey(rk8xx_data*data){
	int r;
	if(!data||!data->pwrkey_registered)return 0;
	if((r=input_unregister_device(&data->pwrkey_input))!=0)return r;
	data->pwrkey_registered=false;
	return 0;
}

static bool rk8xx_rtc_irq_handler(unsigned irq,void*arg){
	rk8xx_data*data=arg;
	bool handled=false;
	uintn_t flags;
	if(!data)return false;
	flags=spinlock_lock_irqsave(&data->rtc_irq_lock);
	if(data->rtc_irq_claimed&&!data->rtc_irq_stopping&&irq==data->rtc_irq){
		data->rtc_irq_pending=true;
		irq_disable(irq);
		wait_queue_wake_all(&data->rtc_irq_wait);
		handled=true;
	}
	spinlock_unlock_irqrestore(&data->rtc_irq_lock,flags);
	return handled;
}

static bool rk8xx_rtc_irq_alarm(rk8xx_data*data){
	rtc_alarm_event event={0};
	uint8_t status;
	bool notified=false;
	int r;
	if(!data||!data->rtc_regs)return false;
	if(mutex_lock(&data->lock))return false;
	r=rk8xx_read_unlocked(data,data->rtc_regs->parent_status,&status);
	if(!r&&(status&data->rtc_regs->parent_alarm_bit)){
		r=rk8xx_write_unlocked(data,data->rtc_regs->parent_status,
			data->rtc_regs->parent_alarm_bit);
		if(!r)r=rk8xx_write_unlocked(data,data->rtc_regs->status,0xfe);
#ifdef CONFIG_SELFTEST
		void(*hook)(void*)=__atomic_load_n(&rk8xx_rtc_test_hook,
			__ATOMIC_ACQUIRE);
		if(!r&&hook)hook(__atomic_load_n(&rk8xx_rtc_test_priv,
			__ATOMIC_ACQUIRE));
#endif
		if(!r){
			rtc_alarm_capture(&data->rtc_dev,&event);
			notified=true;
		}
	}
	mutex_unlock(&data->lock);
	if(notified)rtc_alarm_notify(&data->rtc_dev,&event);
	return notified;
}

#ifdef CONFIG_SELFTEST
int rk8xx_rtc_test_irq(device*dev){
	rk8xx_data*data=dev?dev->data:NULL;
	return rk8xx_rtc_irq_alarm(data)?0:EIO;
}
#endif

static int rk8xx_rtc_irq_thread(void*arg){
	rk8xx_data*data=arg;
	for(;;){
		const rk8xx_pwrkey_irq*pwrkey_irq;
		uint8_t status;
		uintn_t flags=spinlock_lock_irqsave(&data->rtc_irq_lock);
		while(!data->rtc_irq_stopping&&!data->rtc_irq_pending){
			int r=wait_queue_wait_guarded_irqsave(
				&data->rtc_irq_wait,&data->rtc_irq_lock,&flags
			);
			if(r){
				spinlock_unlock_irqrestore(&data->rtc_irq_lock,flags);
				return r;
			}
		}
		if(data->rtc_irq_stopping){
			spinlock_unlock_irqrestore(&data->rtc_irq_lock,flags);
			break;
		}
		data->rtc_irq_pending=false;
		spinlock_unlock_irqrestore(&data->rtc_irq_lock,flags);

		pwrkey_irq=rk8xx_get_pwrkey_irq(data->variant);
		if(
			data->pwrkey_registered&&pwrkey_irq&&
			rk8xx_read(data,pwrkey_irq->status,&status)==0
		){
			uint8_t pending=status&(pwrkey_irq->fall_bit|pwrkey_irq->rise_bit);
			if(pending&pwrkey_irq->fall_bit)rk8xx_pwrkey_report(data,true);
			if(pending&pwrkey_irq->rise_bit)rk8xx_pwrkey_report(data,false);
			if(pending)(void)rk8xx_write(data,pwrkey_irq->status,pending);
		}
		(void)rk817_charger_handle_irq(data);

		if(data->rtc_registered)(void)rk8xx_rtc_irq_alarm(data);

		flags=spinlock_lock_irqsave(&data->rtc_irq_lock);
		if(data->rtc_irq_claimed&&!data->rtc_irq_stopping)
			irq_enable(data->rtc_irq);
		spinlock_unlock_irqrestore(&data->rtc_irq_lock,flags);
	}
	return 0;
}

static int rk8xx_mask_parent_sources(rk8xx_data*data,bool mask){
	const rk8xx_pwrkey_irq*pwrkey_irq;
	int r=0,cleanup;
	if(!data)return EINVAL;
	if(data->rtc_registered&&data->rtc_regs){
		cleanup=rk8xx_update_bits(
			data,data->rtc_regs->parent_mask,
			data->rtc_regs->parent_alarm_bit,
			mask?data->rtc_regs->parent_alarm_bit:0
		);
		if(cleanup)r=cleanup;
	}
	pwrkey_irq=rk8xx_get_pwrkey_irq(data->variant);
	if(data->pwrkey_registered&&pwrkey_irq){
		uint8_t bits=pwrkey_irq->fall_bit|pwrkey_irq->rise_bit;
		cleanup=rk8xx_update_bits(data,pwrkey_irq->mask,bits,mask?bits:0);
		if(cleanup)r=r?:cleanup;
	}
	cleanup=rk817_charger_mask_irq(data,mask);
	if(cleanup)r=r?:cleanup;
	return r;
}

static int rk8xx_stop_rtc_irq(rk8xx_data*data,bool mask_parent){
	task*worker;
	bool claimed;
	bool joined=true;
	uintn_t flags;
	int r=0,cleanup;
	if(!data)return 0;
	if(!data->rtc_irq_initialized){
		if(mask_parent)return rk8xx_mask_parent_sources(data,true);
		return 0;
	}
	flags=spinlock_lock_irqsave(&data->rtc_irq_lock);
	claimed=data->rtc_irq_claimed;
	data->rtc_irq_stopping=true;
	worker=data->rtc_irq_worker;
	wait_queue_wake_all(&data->rtc_irq_wait);
	spinlock_unlock_irqrestore(&data->rtc_irq_lock,flags);
	if(claimed){
		cleanup=irq_unregister_handler(data->rtc_irq,rk8xx_rtc_irq_handler,data);
		if(cleanup==ENOENT)cleanup=0;
		if(!cleanup){
			flags=spinlock_lock_irqsave(&data->rtc_irq_lock);
			data->rtc_irq_claimed=false;
			spinlock_unlock_irqrestore(&data->rtc_irq_lock,flags);
		}else r=cleanup;
	}
	if(worker){
		do{
			cleanup=task_join(worker,NULL);
		}while(cleanup==EINTR);
		if(cleanup){
			r=r?:cleanup;
			joined=false;
		}
	}
	if(mask_parent){
		cleanup=rk8xx_mask_parent_sources(data,true);
		if(cleanup)r=r?:cleanup;
	}
	flags=spinlock_lock_irqsave(&data->rtc_irq_lock);
	if(joined)data->rtc_irq_worker=NULL;
	data->rtc_irq_pending=false;
	spinlock_unlock_irqrestore(&data->rtc_irq_lock,flags);
	return r;
}

static int rk8xx_start_rtc_irq(rk8xx_data*data){
	uintn_t flags;
	int r;
	if(unlikely(!data||(!data->rtc_regs&&!data->pwrkey_registered&&!data->charger)))return EINVAL;
	data->rtc_irq_worker=task_create_kernel_ex(
		"rk8xx-parent-irq",rk8xx_rtc_irq_thread,data,
		TASK_PRIORITY_DEFAULT,false
	);
	if(unlikely(!data->rtc_irq_worker))return errno?:ENOMEM;
	if((r=task_start(data->rtc_irq_worker))!=0){
		task_free(data->rtc_irq_worker);
		data->rtc_irq_worker=NULL;
		return r;
	}
	flags=spinlock_lock_irqsave(&data->rtc_irq_lock);
	data->rtc_irq_stopping=false;
	data->rtc_irq_claimed=true;
	spinlock_unlock_irqrestore(&data->rtc_irq_lock,flags);
	if((r=irq_register(data->rtc_irq,rk8xx_rtc_irq_handler,data,"rk8xx-rtc"))){
		int cleanup=rk8xx_stop_rtc_irq(data,false);
		return cleanup?:r;
	}
	return 0;
}

int rk8xx_register_parent_irq(rk8xx_data*data){
	irq_type type;
	int r;
	if(!data||(!data->rtc_regs&&!data->pwrkey_registered&&!data->charger))return 0;
	if((r=of_irq_get(&data->node,0,&data->rtc_irq,&type))!=0)
		return r;
	spinlock_init(&data->rtc_irq_lock);
	data->rtc_irq_wait=(wait_queue)wait_queue_initiator("rk8xx-parent-irq");
	data->rtc_irq_initialized=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(data->rtc_irq,type))!=0&&r!=ENOTSUP)
		goto fail;
	if((r=rk8xx_start_rtc_irq(data))!=0)goto fail;
	if((r=rk8xx_mask_parent_sources(data,false))!=0)goto fail;
	return 0;
fail:
	{
		int cleanup=rk8xx_stop_rtc_irq(data,true);
		return cleanup?:r;
	}
}

int rk8xx_unregister_parent_irq(rk8xx_data*data){
	int r;
	if(!data)return EINVAL;
	if((r=rk8xx_stop_rtc_irq(data,true))!=0)return r;
	data->rtc_irq_initialized=false;
	return 0;
}

static const rk8xx_rtc_regs rk8xx_rtc_classic={
	.seconds=0x00,
	.alarm_seconds=0x08,
	.control=0x10,
	.status=0x11,
	.interrupt=0x12,
	.parent_status=0x4c,
	.parent_mask=0x4d,
	.parent_alarm_bit=BIT(5),
};

static const rk8xx_rtc_regs rk817_rtc_registers={
	.seconds=0x00,
	.alarm_seconds=0x07,
	.control=0x0d,
	.status=0x0e,
	.interrupt=0x0f,
	.parent_status=0xf8,
	.parent_mask=0xf9,
	.parent_alarm_bit=BIT(5),
};

static const rk8xx_rtc_regs*rk8xx_get_rtc_regs(enum rk8xx_variant variant){
	switch(variant){
		case RK805:case RK808:case RK816:case RK818:return &rk8xx_rtc_classic;
		case RK809:case RK817:return &rk817_rtc_registers;
		default:return NULL;
	}
}

int rk8xx_register_rtc(rk8xx_data*data){
	int r;
	if(!data||(data->rtc_regs=rk8xx_get_rtc_regs(data->variant))==NULL)return 0;
	r=rk8xx_update_bits(data,data->rtc_regs->control,BIT(0)|BIT(7),BIT(7));
	if(r)return r;
	r=rk8xx_write(data,data->rtc_regs->status,0xfe);
	if(r)return r;
	memzero(&data->rtc_dev,sizeof(data->rtc_dev));
	strlcpy(data->rtc_dev.id,"rk8xx-rtc",sizeof(data->rtc_dev.id));
	data->rtc_dev.data=data;
	r=rtc_register_ops(&data->rtc_dev,&rk8xx_rtc_ops);
	if(!r){
		data->rtc_registered=true;
		return 0;
	}
	if(r==EEXIST)data->rtc_regs=NULL;
	return r==EEXIST?0:r;
}

int rk8xx_unregister_rtc(rk8xx_data*data){
	int r;
	if(!data||!data->rtc_regs)return 0;
	if(data->rtc_registered){
		if((r=rtc_unregister(&data->rtc_dev))!=0)return r;
		data->rtc_registered=false;
	}
	data->rtc_regs=NULL;
	return 0;
}

static const char*const rk805_pin_names[]={"gpio0","gpio1"};
static const char*const rk805_functions[]={"gpio"};
static const rk8xx_pin_config rk805_pin_configs[]={
	{0x52,0,0,0,BIT(0)},
	{0x52,0,0,0,BIT(1)},
};
static const rk8xx_pin_variant rk805_pin_variant={
	.pins=rk805_pin_names,
	.functions=rk805_functions,
	.configs=rk805_pin_configs,
	.npins=ARRAY_SIZE(rk805_pin_names),
	.nfunctions=ARRAY_SIZE(rk805_functions),
	.gpio_mux=0,
};

static const char*const rk806_pin_names[]={
	"gpio_pwrctrl1","gpio_pwrctrl2","gpio_pwrctrl3",
};
static const char*const rk806_functions[]={
	"pin_fun0","pin_fun1","pin_fun2","pin_fun3","pin_fun4","pin_fun5",
};
static const rk8xx_pin_config rk806_pin_configs[]={
	{0x71,0x62,0x07,BIT(0),BIT(4)},
	{0x71,0x62,0x70,BIT(1),BIT(5)},
	{0x71,0x63,0x07,BIT(2),BIT(6)},
};
static const rk8xx_pin_variant rk806_pin_variant={
	.pins=rk806_pin_names,
	.functions=rk806_functions,
	.configs=rk806_pin_configs,
	.npins=ARRAY_SIZE(rk806_pin_names),
	.nfunctions=ARRAY_SIZE(rk806_functions),
	.gpio_mux=5,
};

static const char*const rk816_pin_names[]={"gpio0"};
static const char*const rk816_functions[]={"thermistor","gpio"};
static const rk8xx_pin_config rk816_pin_configs[]={
	{0x50,0x50,BIT(2),BIT(4),BIT(3)},
};
static const rk8xx_pin_variant rk816_pin_variant={
	.pins=rk816_pin_names,
	.functions=rk816_functions,
	.configs=rk816_pin_configs,
	.npins=ARRAY_SIZE(rk816_pin_names),
	.nfunctions=ARRAY_SIZE(rk816_functions),
	.gpio_mux=1,
};

const rk8xx_pin_variant*rk8xx_get_pin_variant(enum rk8xx_variant variant){
	switch(variant){
		case RK805:return &rk805_pin_variant;
		case RK806:return &rk806_pin_variant;
		case RK816:return &rk816_pin_variant;
		default:return NULL;
	}
}

int rk8xx_pin_set_mux(rk8xx_data*data,unsigned pin,unsigned mux){
	const rk8xx_pin_config*config;
	unsigned shift;
	if(!data||!data->pin_variant||pin>=data->pin_variant->npins||mux>=data->pin_variant->nfunctions)return EINVAL;
	config=&data->pin_variant->configs[pin];
	if(!config->fun_mask)return mux?EINVAL:0;
	shift=rk8xx_mask_shift(config->fun_mask);
	if((mux<<shift)&~config->fun_mask)return EINVAL;
	return rk8xx_update_bits(data,config->fun_reg,config->fun_mask,(uint8_t)(mux<<shift));
}

int rk8xx_pin_set_direction(rk8xx_data*data,unsigned pin,bool input){
	const rk8xx_pin_config*config;
	if(!data||!data->pin_variant||pin>=data->pin_variant->npins)return EINVAL;
	config=&data->pin_variant->configs[pin];
	if(!config->dir_mask){
		if(input)return ENOTSUP;
		return 0;
	}
	return rk8xx_update_bits(data,config->reg,config->dir_mask,input?0:config->dir_mask);
}

static int rk8xx_gpio_request(gpio_chip*chip,unsigned offset){
	rk8xx_data*data=gpiochip_get_data(chip);
	if(data&&data->pinctrl)return pinctrl_gpio_request(data->pinctrl,offset);
	return ENODEV;
}

static int rk8xx_gpio_get_direction(gpio_chip*chip,unsigned offset){
	rk8xx_data*data=gpiochip_get_data(chip);
	const rk8xx_pin_config*config;
	uint8_t value;
	int r;
	if(!data||!data->pin_variant||offset>=data->pin_variant->npins)return EINVAL;
	config=&data->pin_variant->configs[offset];
	if(!config->dir_mask)return GPIO_DIRECTION_OUTPUT;
	if((r=rk8xx_read(data,config->reg,&value))!=0)return r;
	return value&config->dir_mask?GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
}

static int rk8xx_gpio_get(gpio_chip*chip,unsigned offset){
	rk8xx_data*data=gpiochip_get_data(chip);
	const rk8xx_pin_config*config;
	uint8_t value;
	int r;
	if(!data||!data->pin_variant||offset>=data->pin_variant->npins)return EINVAL;
	config=&data->pin_variant->configs[offset];
	if((r=rk8xx_read(data,config->reg,&value))!=0)return r;
	return !!(value&config->val_mask);
}

int rk8xx_gpio_set(gpio_chip*chip,unsigned offset,bool value){
	rk8xx_data*data=gpiochip_get_data(chip);
	const rk8xx_pin_config*config;
	if(!data||!data->pin_variant||offset>=data->pin_variant->npins)return EINVAL;
	config=&data->pin_variant->configs[offset];
	return rk8xx_update_bits(data,config->reg,config->val_mask,value?config->val_mask:0);
}

static int rk8xx_gpio_direction_input(gpio_chip*chip,unsigned offset){
	rk8xx_data*data=gpiochip_get_data(chip);
	int r;
	if(!data||!data->pinctrl)return ENODEV;
	if((r=pinctrl_gpio_request(data->pinctrl,offset))!=0)return r;
	return pinctrl_gpio_direction(data->pinctrl,offset,true);
}

static int rk8xx_gpio_direction_output(gpio_chip*chip,unsigned offset,bool value){
	rk8xx_data*data=gpiochip_get_data(chip);
	int r;
	if(!data||!data->pinctrl)return ENODEV;
	if((r=rk8xx_gpio_set(chip,offset,value))!=0)return r;
	if((r=pinctrl_gpio_request(data->pinctrl,offset))!=0)return r;
	return pinctrl_gpio_direction(data->pinctrl,offset,false);
}

const gpio_ops rk8xx_gpio_ops={
	.request=rk8xx_gpio_request,
	.get_direction=rk8xx_gpio_get_direction,
	.direction_input=rk8xx_gpio_direction_input,
	.direction_output=rk8xx_gpio_direction_output,
	.get=rk8xx_gpio_get,
	.set=rk8xx_gpio_set,
};
