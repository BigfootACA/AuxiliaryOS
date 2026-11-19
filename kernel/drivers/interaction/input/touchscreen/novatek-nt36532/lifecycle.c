/* SPDX-License-Identifier: GPL-2.0-only */
/* Novatek NT36532 power, IRQ, panel following, and driver registration. */

#define TAG "novatek-nt36532"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/time/timer.h>
#include<kernel/connections/pinctrl.h>
#include "novatek-nt36532.h"

static uint32_t nvt_timing;
REGISTER_CMDLINE(nt36532_timing){
	.key="nt36532_timing=",.type=cmd_cb_unsigned,
	.target.uint32=&nvt_timing,.val_len=sizeof(nvt_timing),.max.uint32=1,
};

nvt_variant nvt_dt_variant(of_node*node){
	if(of_is_compatible(node,"novatek,nt36536-ts"))return NVT_VARIANT_NT36536;
	if(of_is_compatible(node,"novatek,nt36532"))return NVT_VARIANT_NT36532;
	fdt tree=of_node_get_fdt(node);
	/* The shared vendor compatible uses different pin states for these chips. */
	if(tree&&of_is_compatible(node,"novatek,NVT-ts-spi")&&
		fdt_stringlist_search(tree,node->node,"pinctrl-names","cs_active")>=0)
		return NVT_VARIANT_NT36536;
	return NVT_VARIANT_NT36532;
}

static int nvt_start(nvt_ts*ts){
	const char*step;
	const char*name=ts->variant==NVT_VARIANT_NT36536?"NT36536":"NT36532";
	uint64_t begin=nvt_timing?timer_read_tick():0,locked,requested,identified,loaded;
	int r;
	if(__atomic_load_n(&ts->running,__ATOMIC_ACQUIRE))return 0;
	CHKRET(mutex_lock(&ts->lock));
	if(__atomic_load_n(&ts->running,__ATOMIC_ACQUIRE)){
		mutex_unlock(&ts->lock);
		return 0;
	}
	locked=begin?timer_read_tick():0;
	/* The ODM partition is not available until after UFS enumeration. */
	if(ts->variant==NVT_VARIANT_NT36536&&!ts->fw){
		step="firmware request";
		r=nvt_fw_request(ts);
	}else r=0;
	requested=begin?timer_read_tick():0;
	if(!r){
		step="chip identification";
		if(ts->variant==NVT_VARIANT_NT36536)r=nvt36_identify(ts);
		else{
			r=nvt_check_chip_id(ts);
			if(!r)r=nvt_detect_cascade(ts);
		}
	}
	identified=begin?timer_read_tick():0;
	if(!r){
		step="firmware download";
		r=ts->variant==NVT_VARIANT_NT36536?nvt36_fw_load(ts):nvt_fw_load(ts);
	}
	loaded=begin?timer_read_tick():0;
	if(!r&&ts->variant==NVT_VARIANT_NT36532){
		step="firmware info";
		r=nvt_get_fw_info(ts);
	}
	mutex_unlock(&ts->lock);
	if(begin&&timer_read_freq())dev_debug(&ts->dev,
		"%s start lock=%llu request=%llu identify=%llu download=%llu info=%llu us r=%d",name,
		(unsigned long long)((locked-begin)*1000000/timer_read_freq()),
		(unsigned long long)((requested-locked)*1000000/timer_read_freq()),
		(unsigned long long)((identified-requested)*1000000/timer_read_freq()),
		(unsigned long long)((loaded-identified)*1000000/timer_read_freq()),
		(unsigned long long)((timer_read_tick()-loaded)*1000000/timer_read_freq()),r);
	/* The panel follower keeps the error to itself; say here why touch stays off. */
	if(r){
		dev_err(&ts->dev,"start failed at %s: %s",step,strerror(r));
		return r;
	}
	memzero(ts->contacts,sizeof(ts->contacts));
	if(ts->variant==NVT_VARIANT_NT36532){
		ts->baseline_valid=false;
		/* Freshly loaded firmware scans in the active mode. */
		ts->op_idle=false;
		ts->op_request=0;
		ts->quiet_frames=0;
	}
	__atomic_store_n(&ts->running,true,__ATOMIC_RELEASE);
	if(ts->worker_started)irq_enable(ts->irq);
	return 0;
}

int nvt_deep_sleep(nvt_ts*ts){
	int r;
	if(!ts)return EINVAL;
	r=nvt_write_addr(ts,ts->event_buf|NVT_EVENT_MAP_HOST_CMD,NVT_HOST_CMD_DEEP_SLEEP);
	if(r)dev_warn(&ts->dev,"deep sleep failed: %s",strerror(r));
	return r;
}

static int nvt_stop(nvt_ts*ts){
	if(!ts)return EINVAL;
	CHKRET(mutex_lock_uninterruptible(&ts->lock));
	if(!__atomic_exchange_n(&ts->running,false,__ATOMIC_ACQ_REL)){
		mutex_unlock(&ts->lock);
		return 0;
	}
	irq_disable(ts->irq);
	(void)nvt_deep_sleep(ts);
	input_mt_sync_frame(&ts->input);
	input_sync(&ts->input);
	memzero(ts->contacts,sizeof(ts->contacts));
	mutex_unlock(&ts->lock);
	return 0;
}

static int nvt_panel_prepared(display_panel_follower*follower){
	nvt_ts*ts=follower?follower->private:NULL;
	if(!ts)return EINVAL;
	dev_debug(&ts->dev,"linked panel prepared, starting touchscreen");
	return nvt_start(ts);
}

static int nvt_panel_unpreparing(display_panel_follower*follower){
	nvt_ts*ts=follower?follower->private:NULL;
	if(!ts)return EINVAL;
	return nvt_stop(ts);
}

static const display_panel_follower_ops nvt_follower_ops={
	.panel_prepared=nvt_panel_prepared,
	.panel_unpreparing=nvt_panel_unpreparing,
};

int nvt_follow_panel(nvt_ts*ts){
	of_phandle_args panel;
	int r=of_parse_phandle_with_fixed_args(&ts->dev.of,"panel",0,0,&panel);
	if(r==ENOENT||r==-FDT_ERR_NOTFOUND)return nvt_start(ts);
	if(r)return r;
	ts->follower=(display_panel_follower){
		.dev=&ts->dev,
		.ops=&nvt_follower_ops,
		.private=ts,
	};
	r=display_panel_follower_register(&ts->follower);
	if(!r)ts->follower_registered=true;
	return r;
}

static bool nvt_irq_handler(unsigned irq,void*argument){
	nvt_ts*ts=argument;
	(void)irq;
	if(!ts||__atomic_load_n(&ts->stopping,__ATOMIC_ACQUIRE)||!__atomic_load_n(&ts->running,__ATOMIC_ACQUIRE))return false;
	if(__atomic_add_fetch(&ts->irq_events,1U,__ATOMIC_RELAXED)==1U)
		dev_debug(&ts->dev,"%s first interrupt on IRQ %u",
			ts->variant==NVT_VARIANT_NT36536?"NT36536":"NT36532",ts->irq);
	irq_disable(ts->irq);
	if(!__atomic_exchange_n(&ts->irq_pending,true,__ATOMIC_ACQ_REL))complete(&ts->irq_event);
	return true;
}

static int nvt_irq_worker(void*argument){
	nvt_ts*ts=argument;
	for(;;){
		int r;
		// where a kexec or firmware handoff can freeze it
		do{
			r=wait_for_completion_handoff(&ts->irq_event);
		}while(r==EINTR);
		if(__atomic_load_n(&ts->stopping,__ATOMIC_ACQUIRE))break;
		if(r)continue;
		if(!__atomic_exchange_n(&ts->irq_pending,false,__ATOMIC_ACQ_REL))continue;
		r=ts->variant==NVT_VARIANT_NT36536?nvt36_process_event(ts):nvt_process_frame(ts);
		if(r)dev_warn(&ts->dev,"input read failed: %s",strerror(r));
		if(__atomic_load_n(&ts->running,__ATOMIC_ACQUIRE)&&!__atomic_load_n(&ts->stopping,__ATOMIC_ACQUIRE))irq_enable(ts->irq);
	}
	return 0;
}

static int nvt_stop_worker(nvt_ts*ts){
	int r;
	if(!ts)return EINVAL;
	if(!ts->irq_worker)return 0;
	if(!ts->worker_started){
		task_free(ts->irq_worker);
		ts->irq_worker=NULL;
		return 0;
	}
	__atomic_store_n(&ts->stopping,true,__ATOMIC_RELEASE);
	complete_all(&ts->irq_event);
	do{
		r=task_join(ts->irq_worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	ts->irq_worker=NULL;
	ts->worker_started=false;
	return 0;
}

static int nvt_alloc_buffers(nvt_ts*ts){
	ts->tx_buf=malloc(NVT_XFER_LEN);
	ts->rx_buf=malloc(NVT_XFER_LEN);
	ts->frame_tx=malloc(NVT_FRAME_BUF_LEN);
	ts->frame_rx=malloc(NVT_FRAME_BUF_LEN);
	ts->baseline=zalloc(NVT_MAX_CELLS*sizeof(*ts->baseline));
	ts->diff=zalloc(NVT_MAX_CELLS*sizeof(*ts->diff));
	ts->stack=malloc(NVT_MAX_CELLS*sizeof(*ts->stack));
	ts->covered=zalloc(((NVT_MAX_CELLS+63U)/64U)*sizeof(*ts->covered));
	if(!ts->tx_buf||!ts->rx_buf||!ts->frame_tx||!ts->frame_rx)return ENOMEM;
	if(!ts->baseline||!ts->diff||!ts->stack||!ts->covered)return ENOMEM;
	return 0;
}

static void nvt_free_buffers(nvt_ts*ts){
	if(!ts)return;
	free(ts->covered);
	free(ts->stack);
	free(ts->diff);
	free(ts->baseline);
	free(ts->frame_rx);
	free(ts->frame_tx);
	free(ts->rx_buf);
	free(ts->tx_buf);
	ts->covered=NULL;
	ts->stack=NULL;
	ts->diff=NULL;
	ts->baseline=NULL;
	ts->frame_rx=NULL;
	ts->frame_tx=NULL;
	ts->rx_buf=NULL;
	ts->tx_buf=NULL;
}

static int nvt_get_firmware_names(nvt_ts*ts){
	int count=of_count_string(&ts->spi->of_node,"firmware-name");
	if(count==-FDT_ERR_NOTFOUND){
		if(ts->variant==NVT_VARIANT_NT36536){
			if(!(ts->fw_names[0]=strdup(NVT36_DEFAULT_FW_NAME)))return ENOMEM;
			ts->fw_count=1;
			return 0;
		}
		return ts->downstream?nvt_fw_downstream_names(ts):0;
	}
	if(count<0)return EINVAL;
	if(count>2)return E2BIG;
	for(int i=0;i<count;i++){
		size_t length=0;
		ts->fw_names[i]=of_read_string_index(&ts->spi->of_node,"firmware-name",i,&length);
		if(!ts->fw_names[i]||!length)return EINVAL;
	}
	ts->fw_count=(unsigned)count;
	return 0;
}

static int nvt_enable_supplies(nvt_ts*ts){
	static const char*const names[]={"vdd","vddio"};
	int r;
	/* The vendor binding leaves the TDDI's rails to the panel. */
	if(ts->downstream)return 0;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		errno=0;
		ts->supplies[i]=regulator_get(&ts->dev,names[i]);
		if(!ts->supplies[i])return errno?:EPROBE_DEFER;
	}
	for(unsigned i=0;i<ARRAY_SIZE(ts->supplies);i++){
		if((r=regulator_enable(ts->supplies[i]))!=0)return r;
		ts->supplies_enabled++;
	}
	return 0;
}

static int nvt_cleanup(nvt_ts*ts){
	int r;
	if(!ts)return EINVAL;
	if(ts->follower_registered){
		if((r=display_panel_follower_unregister(&ts->follower))!=0)return r;
		ts->follower_registered=false;
	}else nvt_stop(ts);
	if(ts->irq_registered){
		irq_disable(ts->irq);
		r=irq_unregister_handler(ts->irq,nvt_irq_handler,ts);
		if(r&&r!=ENOENT)return r;
		ts->irq_registered=false;
	}
	if((r=nvt_stop_worker(ts))!=0)return r;
	if(ts->input_registered){
		if((r=input_unregister_device(&ts->input))!=0)return r;
		ts->input_registered=false;
	}
	while(ts->supplies_enabled){
		if((r=regulator_disable(ts->supplies[ts->supplies_enabled-1U]))!=0)return r;
		ts->supplies_enabled--;
	}
	for(unsigned i=0;i<ARRAY_SIZE(ts->supplies);i++)if(ts->supplies[i]){
		regulator_put(ts->supplies[i]);
		ts->supplies[i]=NULL;
	}
	if(ts->irq_gpio){
		gpiod_put(ts->irq_gpio);
		ts->irq_gpio=NULL;
	}
	release_firmware(ts->fw);
	ts->fw=NULL;
	ts->fw_name=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(ts->fw_names);i++){
		free((void*)ts->fw_names[i]);
		ts->fw_names[i]=NULL;
	}
	ts->fw_count=0;
	nvt_free_buffers(ts);
	return 0;
}

/* The vendor node has no size: keep the event protocol's full-resolution grid. */
static int nvt36_properties(nvt_ts*ts){
	uint32_t size_x,size_y;
	int r;
	ts->prop=(touchscreen_properties){.max_x=19040U,.max_y=30400U};
	if(!(r=of_read_u32(&ts->dev.of,"touchscreen-size-x",&size_x)))ts->prop.max_x=size_x-1U;
	else if(r!=-FDT_ERR_NOTFOUND)return r;
	if(!(r=of_read_u32(&ts->dev.of,"touchscreen-size-y",&size_y)))ts->prop.max_y=size_y-1U;
	else if(r!=-FDT_ERR_NOTFOUND)return r;
	if(!ts->prop.max_x||!ts->prop.max_y||ts->prop.max_x>INT_MAX||ts->prop.max_y>INT_MAX)return ERANGE;
	ts->prop.invert_x=of_count_u8(&ts->dev.of,"touchscreen-inverted-x")>=0;
	ts->prop.invert_y=of_count_u8(&ts->dev.of,"touchscreen-inverted-y")>=0;
	ts->prop.swap_x_y=of_count_u8(&ts->dev.of,"touchscreen-swapped-x-y")>=0;
	if((r=input_set_abs_params(&ts->input,ABS_MT_POSITION_X,0,(int)ts->prop.max_x,0,0,0))!=0)return r;
	if((r=input_set_abs_params(&ts->input,ABS_MT_POSITION_Y,0,(int)ts->prop.max_y,0,0,0))!=0)return r;
	dev_info(&ts->dev,"NT36536 input range %ux%u%s%s%s",
		ts->prop.max_x+1U,ts->prop.max_y+1U,
		ts->prop.invert_x?" inverted-x":"",ts->prop.invert_y?" inverted-y":"",
		ts->prop.swap_x_y?" swapped-x-y":"");
	return 0;
}

/* The vendor binding gives no size: the touch area is that of the first panel it lies on. */
static int nvt_downstream_properties(nvt_ts*ts){
	of_phandle_args panel;
	uint32_t width=0,height=0,controllers=1;
	fdt tree;
	int timings,node,length,r;
	if((r=of_parse_phandle_with_fixed_args(&ts->dev.of,"panel",0,0,&panel))!=0)return r;
	if(!(tree=of_node_get_fdt(&panel.node)))return ENODEV;
	if((timings=fdt_subnode_offset(tree,panel.node.node,"qcom,mdss-dsi-display-timings"))<0)return ENOENT;
	fdt_for_each_subnode(node,tree,timings){
		of_node timing={.fdt=panel.node.fdt,.node=node};
		if(!of_read_u32(&timing,"qcom,mdss-dsi-panel-width",&width)&&!of_read_u32(&timing,"qcom,mdss-dsi-panel-height",&height))break;
	}
	if(!width||!height||width>INT_MAX/4U||height>INT_MAX)return ENOENT;
	/* Each DSI controller drives one slice of a split panel. */
	if(fdt_getprop(tree,panel.node.node,"qcom,dsi-ctrl-num",&length)&&length>=(int)sizeof(fdt32_t)&&length<=4*(int)sizeof(fdt32_t))
		controllers=(uint32_t)length/sizeof(fdt32_t);
	/*
	 * The vendor's host processing takes the sensor grid in the panel's portrait
	 * frame; scanned out landscape, its rows count up from the bottom edge.
	 */
	ts->prop=(touchscreen_properties){.max_x=width*controllers-1U,.max_y=height-1U,.invert_y=true};
	if(of_count_u8(&ts->dev.of,"touchscreen-inverted-x")>=0||of_count_u8(&ts->dev.of,"touchscreen-inverted-y")>=0||
	   of_count_u8(&ts->dev.of,"touchscreen-swapped-x-y")>=0){
		ts->prop.invert_x=of_count_u8(&ts->dev.of,"touchscreen-inverted-x")>=0;
		ts->prop.invert_y=of_count_u8(&ts->dev.of,"touchscreen-inverted-y")>=0;
		ts->prop.swap_x_y=of_count_u8(&ts->dev.of,"touchscreen-swapped-x-y")>=0;
	}
	if((r=input_set_abs_params(&ts->input,ABS_MT_POSITION_X,0,(int)ts->prop.max_x,0,0,0))!=0)return r;
	return input_set_abs_params(&ts->input,ABS_MT_POSITION_Y,0,(int)ts->prop.max_y,0,0,0);
}

static int nvt_probe(spi_device*spi,const spi_device_id*id){
	nvt_ts*ts;
	irq_type type;
	uint64_t begin=nvt_timing?timer_read_tick():0,request=0,dependency=0,at;
	int cleanup;
	int r;
	(void)id;
	if(unlikely(!spi||spi->data||!spi->controller||!spi->controller->dev))return EINVAL;
	spi->mode=SPI_MODE_0;
	spi->bits_per_word=8;
	if((r=spi_setup(spi))!=0)return r;
	if(!(ts=zalloc(sizeof(*ts))))return ENOMEM;
	ts->spi=spi;
	ts->dev=(device){
		.id="nt36532-touchscreen",
		.parent=spi->controller->dev,
		.of=spi->of_node,
		.status=DEVICE_STARTED,
	};
	ts->downstream=of_is_compatible(&spi->of_node,"novatek,NVT-ts-spi");
	ts->variant=nvt_dt_variant(&spi->of_node);
	ts->event_buf=NVT_EVENT_BUF_ADDR_SINGLE;
	mutex_init(&ts->lock,"nt36532-touchscreen");
	completion_init(&ts->irq_event,"nt36532-irq");
	/* The vendor binding muxes the chip select with the touch node, not the SPI controller. */
	if(ts->downstream&&(r=pinctrl_select_state(&ts->dev,
		ts->variant==NVT_VARIANT_NT36536?"cs_active":"pmx_ts_active"))!=0&&r!=ENOENT)goto fail;
	if((r=nvt_alloc_buffers(ts))!=0)goto fail;
	if((r=nvt_get_firmware_names(ts))!=0)goto fail;
	at=begin?timer_read_tick():0;
	/* Let the SPI bus retry missing storage before installing panel callbacks. */
	r=nvt_fw_request(ts);
	request=begin?timer_read_tick()-at:0;
	if(r)goto fail;
	if((r=nvt_enable_supplies(ts))!=0)goto fail;
	ts->input.name=ts->variant==NVT_VARIANT_NT36536?"Novatek NT36536 Touchscreen":"Novatek NT36532 Touchscreen";
	ts->input.phys="input/ts";
	ts->input.dev=&ts->dev;
	ts->input.id.bustype=BUS_SPI;
	ts->input.kind=INPUT_DEVICE_TOUCHSCREEN;
	if((r=input_set_abs_params(&ts->input,ABS_MT_PRESSURE,0,
		ts->variant==NVT_VARIANT_NT36536?1:NVT_PRESSURE_MAX,0,0,0))!=0)goto fail;
	if(ts->variant==NVT_VARIANT_NT36536)r=nvt36_properties(ts);
	else r=ts->downstream?nvt_downstream_properties(ts):touchscreen_parse_properties(&ts->input,true,&ts->prop);
	if(r)goto fail;
	if((r=input_set_abs_params(&ts->input,ABS_MT_TOUCH_MAJOR,0,
		ts->variant==NVT_VARIANT_NT36536?255:(int)MAX(ts->prop.max_x,ts->prop.max_y),0,0,0))!=0)goto fail;
	if((r=input_mt_init_slots(&ts->input,NVT_MAX_FINGERS,INPUT_MT_DIRECT|INPUT_MT_DROP_UNUSED))!=0)goto fail;
	if((r=input_register_device(&ts->input))!=0)goto fail;
	ts->input_registered=true;
	if(ts->downstream){
		/* The vendor line is active low; NT36536 wakes on its falling edge. */
		errno=0;
		if(!(ts->irq_gpio=gpiod_get(&ts->dev,"novatek,irq",0))){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if((r=gpiod_request(ts->irq_gpio,"nt36532-irq"))!=0){
			gpiod_put(ts->irq_gpio);
			ts->irq_gpio=NULL;
			goto fail;
		}
		if((r=gpiod_direction_input(ts->irq_gpio))!=0||(r=gpiod_to_irq(ts->irq_gpio,&ts->irq))!=0)goto fail;
		type=ts->variant==NVT_VARIANT_NT36536?IRQ_TYPE_EDGE_FALLING:IRQ_TYPE_EDGE_RISING;
	}else if((r=of_irq_get(&spi->of_node,0,&ts->irq,&type))!=0)goto fail;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(ts->irq,type))!=0&&r!=ENOTSUP)goto fail;
	ts->irq_worker=task_create_kernel_ex("nt36532-irq",nvt_irq_worker,ts,TASK_PRIORITY_DEFAULT,false);
	if(!ts->irq_worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=irq_register(ts->irq,nvt_irq_handler,ts,"nt36532"))!=0)goto fail;
	ts->irq_registered=true;
	irq_disable(ts->irq);
	spi->data=ts;
	at=begin?timer_read_tick():0;
	r=nvt_follow_panel(ts);
	dependency=begin?timer_read_tick()-at:0;
	if(r)goto fail_data;
	if((r=task_start(ts->irq_worker))!=0)goto fail_data;
	ts->worker_started=true;
	if(__atomic_load_n(&ts->running,__ATOMIC_ACQUIRE))irq_enable(ts->irq);
	if(begin&&timer_read_freq())dev_debug(&ts->dev,
		"%s probe request=%llu dependency=%llu total=%llu us panel=%u r=0",
		ts->variant==NVT_VARIANT_NT36536?"NT36536":"NT36532",
		(unsigned long long)(request*1000000/timer_read_freq()),
		(unsigned long long)(dependency*1000000/timer_read_freq()),
		(unsigned long long)((timer_read_tick()-begin)*1000000/timer_read_freq()),
		ts->follower_registered);
	dev_info(&ts->dev,"%s SPI touchscreen registered, %u firmware image%s%s",
		ts->variant==NVT_VARIANT_NT36536?"NT36536":"NT36532",ts->fw_count,ts->fw_count==1?"":"s",
		ts->follower_registered&&!ts->running?" pending panel":"");
	return 0;
fail_data:
	spi->data=NULL;
fail:
	if(begin&&timer_read_freq())dev_debug(&ts->dev,
		"NT36532 probe request=%llu dependency=%llu total=%llu us r=%d",
		(unsigned long long)(request*1000000/timer_read_freq()),
		(unsigned long long)(dependency*1000000/timer_read_freq()),
		(unsigned long long)((timer_read_tick()-begin)*1000000/timer_read_freq()),r);
	cleanup=nvt_cleanup(ts);
	if(cleanup){
		spi->data=ts;
		dev_warn(
			&ts->dev,"probe failed (%s), retain binding for teardown retry: %s",
			strerror(r),strerror(cleanup)
		);
		return 0;
	}
	free(ts);
	return r;
}

static int nvt_remove(spi_device*spi){
	nvt_ts*ts=spi?spi->data:NULL;
	int r;
	if(!ts)return 0;
	if((r=nvt_cleanup(ts))!=0)return r;
	spi->data=NULL;
	ts->spi=NULL;
	free(ts);
	return 0;
}

static const spi_device_id nvt_ids[]={{.name="nt36532"},{.name="nt36536-ts"},{}};
/* The vendor compatible names any Novatek TDDI; the chip ID check rejects other parts on start. */
#endif
static const of_match nvt_matches[]={
	{.compatible="novatek,nt36532"},{.compatible="novatek,nt36536-ts"},{.compatible="novatek,NVT-ts-spi"},{}
};
#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(novatek_acpi,nvt_matches,false);
#else

extern const struct driver_acpi_ops novatek_acpi;

static spi_driver nvt_driver={
	.acpi=&novatek_acpi,
	.name="novatek-nt36532",
	.id_table=nvt_ids,
	.of_match_table=nvt_matches,
	.probe=nvt_probe,
	.remove=nvt_remove,
};

static void nvt_init(void){
	int r=spi_register_driver(&nvt_driver);
	if(r&&r!=EEXIST)log_warn("NT36532 SPI driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(nvt_init);
INITDATA(nvt_driver,INITDATA_SPI_DRIVER,&nvt_driver);
#endif
