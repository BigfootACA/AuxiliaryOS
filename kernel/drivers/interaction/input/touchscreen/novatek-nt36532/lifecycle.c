/* SPDX-License-Identifier: GPL-2.0-only */
/* Novatek NT36532 power, IRQ, panel following, and driver registration. */

#define TAG "novatek-nt36532"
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
#include "novatek-nt36532.h"

static int nvt_start(nvt_ts*ts){
	const char*step;
	int r;
	if(__atomic_load_n(&ts->running,__ATOMIC_ACQUIRE))return 0;
	CHKRET(mutex_lock(&ts->lock));
	step="chip id";
	r=nvt_check_chip_id(ts);
	if(!r){
		step="cascade detection";
		r=nvt_detect_cascade(ts);
	}
	if(!r){
		step="firmware download";
		r=nvt_fw_load(ts);
	}
	if(!r){
		step="firmware info";
		r=nvt_get_fw_info(ts);
	}
	mutex_unlock(&ts->lock);
	/* The panel follower keeps the error to itself; say here why touch stays off. */
	if(r){
		dev_err(&ts->dev,"start failed at %s: %s",step,strerror(r));
		return r;
	}
	ts->baseline_valid=false;
	memzero(ts->contacts,sizeof(ts->contacts));
	/* Freshly loaded firmware scans in the active mode. */
	ts->op_idle=false;
	ts->op_request=0;
	ts->quiet_frames=0;
	__atomic_store_n(&ts->running,true,__ATOMIC_RELEASE);
	if(ts->worker_started)irq_enable(ts->irq);
	return 0;
}

static void nvt_stop(nvt_ts*ts){
	int r;
	if(!__atomic_exchange_n(&ts->running,false,__ATOMIC_ACQ_REL))return;
	irq_disable(ts->irq);
	if(mutex_lock_uninterruptible(&ts->lock)==0){
		r=nvt_write_addr(ts,ts->event_buf|NVT_EVENT_MAP_HOST_CMD,NVT_HOST_CMD_DEEP_SLEEP);
		mutex_unlock(&ts->lock);
		if(r)dev_warn(&ts->dev,"deep sleep failed: %s",strerror(r));
	}
	input_mt_sync_frame(&ts->input);
	input_sync(&ts->input);
	memzero(ts->contacts,sizeof(ts->contacts));
}

static int nvt_panel_prepared(display_panel_follower*follower){
	nvt_ts*ts=follower?follower->private:NULL;
	if(ts)return nvt_start(ts);
	return EINVAL;
}

static int nvt_panel_unpreparing(display_panel_follower*follower){
	nvt_ts*ts=follower?follower->private:NULL;
	if(!ts)return EINVAL;
	nvt_stop(ts);
	return 0;
}

static const display_panel_follower_ops nvt_follower_ops={
	.panel_prepared=nvt_panel_prepared,
	.panel_unpreparing=nvt_panel_unpreparing,
};

static bool nvt_irq_handler(unsigned irq,void*argument){
	nvt_ts*ts=argument;
	(void)irq;
	if(!ts||__atomic_load_n(&ts->stopping,__ATOMIC_ACQUIRE)||!__atomic_load_n(&ts->running,__ATOMIC_ACQUIRE))return false;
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
		r=nvt_process_frame(ts);
		if(r)dev_warn(&ts->dev,"frame read failed: %s",strerror(r));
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
	if(count==-FDT_ERR_NOTFOUND)return 0;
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

static int nvt_probe(spi_device*spi,const spi_device_id*id){
	nvt_ts*ts;
	irq_type type;
	of_phandle_args panel;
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
	mutex_init(&ts->lock,"nt36532-touchscreen");
	completion_init(&ts->irq_event,"nt36532-irq");
	if((r=nvt_alloc_buffers(ts))!=0)goto fail;
	if((r=nvt_get_firmware_names(ts))!=0)goto fail;
	if((r=nvt_fw_request(ts))!=0)goto fail;
	if((r=nvt_enable_supplies(ts))!=0)goto fail;
	ts->input=(input_dev){
		.name="Novatek NT36532 Touchscreen",
		.phys="input/ts",
		.dev=&ts->dev,
		.id={.bustype=BUS_SPI},
		.kind=INPUT_DEVICE_TOUCHSCREEN,
	};
	if((r=input_set_abs_params(&ts->input,ABS_MT_PRESSURE,0,NVT_PRESSURE_MAX,0,0,0))!=0)goto fail;
	if((r=touchscreen_parse_properties(&ts->input,true,&ts->prop))!=0)goto fail;
	if((r=input_set_abs_params(&ts->input,ABS_MT_TOUCH_MAJOR,0,(int)MAX(ts->prop.max_x,ts->prop.max_y),0,0,0))!=0)goto fail;
	if((r=input_mt_init_slots(&ts->input,NVT_MAX_FINGERS,INPUT_MT_DIRECT|INPUT_MT_DROP_UNUSED))!=0)goto fail;
	if((r=input_register_device(&ts->input))!=0)goto fail;
	ts->input_registered=true;
	if((r=of_irq_get(&spi->of_node,0,&ts->irq,&type))!=0)goto fail;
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
	r=of_parse_phandle_with_fixed_args(&ts->dev.of,"panel",0,0,&panel);
	if(!r){
		ts->follower=(display_panel_follower){
			.dev=&ts->dev,
			.ops=&nvt_follower_ops,
			.private=ts,
		};
		if((r=display_panel_follower_register(&ts->follower))!=0)goto fail_data;
		ts->follower_registered=true;
	}else if(r==ENOENT||r==-FDT_ERR_NOTFOUND){
		if((r=nvt_start(ts))!=0)goto fail_data;
	}else goto fail_data;
	if((r=task_start(ts->irq_worker))!=0)goto fail_data;
	ts->worker_started=true;
	if(__atomic_load_n(&ts->running,__ATOMIC_ACQUIRE))irq_enable(ts->irq);
	dev_info(&ts->dev,"NT36532 SPI touchscreen, %u firmware image%s",ts->fw_count,ts->fw_count==1?"":"s");
	return 0;
fail_data:
	spi->data=NULL;
fail:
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

static const spi_device_id nvt_ids[]={{.name="nt36532"},{}};
static const of_match nvt_matches[]={{.compatible="novatek,nt36532"},{}};

static spi_driver nvt_driver={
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
