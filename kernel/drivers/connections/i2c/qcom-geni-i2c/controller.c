/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include "geni-i2c-private.h"

static void geni_i2c_gpi_callback(void*arg){
	geni_i2c*d=arg;
	if(d)complete(&d->complete);
}

static int geni_i2c_wait_gpi(geni_i2c*d,dma_cookie_t cookie){
	dma_status status;
	int r;
	do{
		r=wait_for_completion_timeout(
			&d->complete,d->adapter.timeout_ms?:GENI_I2C_TIMEOUT_MS
		);
	}while(r==EINTR);
	if(r)return r;
	status=dmaengine_tx_status(
		(d->current->flags&I2C_M_RD)?d->rx_channel:d->tx_channel,cookie,NULL
	);
	if(status==DMA_TX_ERROR||status==DMA_TX_UNKNOWN)return EIO;
	return 0;
}

static int geni_i2c_gpi_one(geni_i2c*d,i2c_msg*msg,bool first,bool last){
	dma_slave_config config={0};
	gpi_i2c_config peripheral={0};
	dma_async_tx_descriptor*tx=NULL,*rx=NULL;
	dma_sg tx_sg={0},rx_sg={0};
	dma_addr_t mapped=UINT64_MAX;
	dma_cookie_t tx_cookie=DMA_COOKIE_INVALID,rx_cookie=DMA_COOKIE_INVALID;
	device*dma_dev=geni_i2c_dma_device(d);
	bool read=msg->flags&I2C_M_RD;
	int r;
	if(!msg->len)return ENOTSUP;
	completion_reinit(&d->complete);
	peripheral.set_config=true;
	peripheral.pack_enable=3U;
	peripheral.cycle_count=d->timing->cycle;
	peripheral.high_count=d->timing->high;
	peripheral.low_count=d->timing->low;
	peripheral.clk_div=d->timing->divider;
	peripheral.addr=(uint8_t)msg->addr;
	peripheral.stretch=!last;
	peripheral.rx_len=msg->len;
	config.peripheral_config=&peripheral;
	config.peripheral_size=sizeof(peripheral);
	mapped=dma_map_single(
		dma_dev,msg->buf,msg->len,
		read?DMA_FROM_DEVICE:DMA_TO_DEVICE
	);
	if(mapped==UINT64_MAX)return EIO;
	if(read){
		peripheral.set_config=false,peripheral.op=I2C_READ;
		config.direction=DMA_DEV_TO_MEM;
		if((r=dmaengine_slave_config(d->rx_channel,&config))!=0)goto out;
		rx_sg=(dma_sg){.addr=mapped,.len=msg->len};
		rx=dmaengine_prep_slave_sg(
			d->rx_channel,&rx_sg,1,DMA_DEV_TO_MEM,
			DMA_PREP_INTERRUPT|DMA_CTRL_ACK
		);
		if(!rx){
			r=EIO;
			goto out;
		}
		peripheral.set_config=true,peripheral.op=I2C_WRITE;
		peripheral.multi_msg=true;
		peripheral.lock_bus=d->shared&&first;
		peripheral.unlock_bus=d->shared&&last;
		config.direction=DMA_MEM_TO_DEV;
		if((r=dmaengine_slave_config(d->tx_channel,&config))!=0)goto out;
		tx_sg=(dma_sg){.addr=0,.len=msg->len};
		tx=dmaengine_prep_slave_sg(d->tx_channel,&tx_sg,1,DMA_MEM_TO_DEV,DMA_CTRL_ACK);
		if(!tx){
			r=EIO;
			goto out;
		}
		rx->callback=geni_i2c_gpi_callback,rx->callback_param=d;
	}else{
		peripheral.op=I2C_WRITE,peripheral.multi_msg=false;
		peripheral.lock_bus=d->shared&&first;
		peripheral.unlock_bus=d->shared&&last;
		config.direction=DMA_MEM_TO_DEV;
		if((r=dmaengine_slave_config(d->tx_channel,&config))!=0)goto out;
		tx_sg=(dma_sg){.addr=mapped,.len=msg->len};
		tx=dmaengine_prep_slave_sg(
			d->tx_channel,&tx_sg,1,DMA_MEM_TO_DEV,
			DMA_PREP_INTERRUPT|DMA_CTRL_ACK
		);
		if(!tx){
			r=EIO;
			goto out;
		}
		tx->callback=geni_i2c_gpi_callback,tx->callback_param=d;
	}
	if(rx)rx_cookie=dmaengine_submit(rx);
	if(rx&&rx_cookie==DMA_COOKIE_INVALID){
		r=EIO;
		goto stop;
	}
	tx_cookie=dmaengine_submit(tx);
	if(tx_cookie==DMA_COOKIE_INVALID){
		r=EIO;
		goto stop;
	}
	d->current=msg,d->tx_cookie=tx_cookie,d->rx_cookie=rx_cookie;
	if(rx)dma_async_issue_pending(d->rx_channel);
	dma_async_issue_pending(d->tx_channel);
	r=geni_i2c_wait_gpi(d,read?rx_cookie:tx_cookie);
stop:
	if(r){
		(void)dmaengine_terminate_all(d->tx_channel);
		if(d->rx_channel)(void)dmaengine_terminate_all(d->rx_channel);
	}
out:
	d->current=NULL;
	if(tx&&tx_cookie==DMA_COOKIE_INVALID)(void)dmaengine_desc_free(tx);
	if(rx&&rx_cookie==DMA_COOKIE_INVALID)(void)dmaengine_desc_free(rx);
	dma_unmap_single(
		dma_dev,mapped,msg->len,
		read?DMA_FROM_DEVICE:DMA_TO_DEVICE
	);
	return r;
}

static int geni_i2c_gpi_xfer(geni_i2c*d,i2c_msg*msgs,int count,int*done){
	int r;
	if(!sched_can_block())
		return EAGAIN;
	for(int i=0;i<count;i++){
		if((r=geni_i2c_gpi_one(d,&msgs[i],i==0,i+1==count))!=0)return r;
		*done=i+1;
	}
	return 0;
}

static int geni_i2c_validate(i2c_msg*msgs,int count){
	const uint16_t unsupported=I2C_M_TEN|I2C_M_RECV_LEN|I2C_M_NO_RD_ACK|
		I2C_M_REV_DIR_ADDR|I2C_M_NOSTART;
	if(!msgs||count<=0)return EINVAL;
	for(int i=0;i<count;i++)if(
		msgs[i].addr>0x7fU||(msgs[i].len&&!msgs[i].buf)||
		(msgs[i].flags&unsupported)
	)return ENOTSUP;
	return 0;
}

static int geni_i2c_xfer(i2c_adapter*adapter,i2c_msg*msgs,int count,int*done){
	geni_i2c*d;
	int r;
	if(!adapter||!(d=adapter->algo_data)||!done)return EINVAL;
	*done=0;
	if((r=geni_i2c_validate(msgs,count))!=0)return r;
	if(d->gpi_mode)return geni_i2c_gpi_xfer(d,msgs,count,done);
	geni_i2c_program_timing(d);
	return geni_i2c_fifo_xfer(d,msgs,count,done);
}

static uint32_t geni_i2c_functionality(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|(I2C_FUNC_SMBUS_EMUL&~I2C_FUNC_SMBUS_QUICK);
}

static const i2c_algorithm geni_i2c_algorithm={
	.master_xfer=geni_i2c_xfer,
	.functionality=geni_i2c_functionality,
};

static int geni_i2c_setup_gpi(geni_i2c*d){
	if(!(d->tx_channel=dma_request_chan(d->dev,"tx")))return EPROBE_DEFER;
	if(!(d->rx_channel=dma_request_chan(d->dev,"rx"))){
		dma_release_chan(d->tx_channel);
		d->tx_channel=NULL;
		return EPROBE_DEFER;
	}
	d->gpi_mode=true;
	return geni_se_select_mode(&d->se,GENI_GPI_DMA);
}

static int geni_i2c_release(geni_i2c*d){
	int first=0,r;
	if(!d)return 0;
	if(d->adapter.registered&&(r=i2c_del_adapter(&d->adapter))!=0)return r;
	if(d->irq_claimed){
		geni_i2c_disarm_irq(d);
		if((r=irq_unregister_handler(d->irq,geni_i2c_irq_handler,d))!=0&&r!=ENOENT)return r;
		d->irq_claimed=false;
	}
	if(d->rx_channel){
		dma_release_chan(d->rx_channel);
		d->rx_channel=NULL;
	}
	if(d->tx_channel){
		dma_release_chan(d->tx_channel);
		d->tx_channel=NULL;
	}
	if(d->resources_on){
		r=geni_se_resources_off(&d->se);
		d->resources_on=false;
		if(r&&!first)first=r;
	}
	if(d->core_clock){
		if(d->core_clock_on)clk_disable_unprepare(d->core_clock);
		clk_put(d->core_clock);
		d->core_clock=NULL;
		d->core_clock_on=false;
	}
	geni_se_resources_put(&d->se);
	d->gpi_mode=false;
	return first;
}

static int geni_i2c_probe(device*dev){
	geni_i2c*d;
	unsigned irq,tx_depth;
	irq_type type;
	uint32_t proto;
	bool force_gpi,fifo_disabled;
	int cleanup,r;
	if(
		!dev||!(d=dev->data)||!dev->of.match||
		!(d->desc=dev->of.match->data)||!dev->res||dev->res->next||
		dev->res->length<SE_DMA_GENERAL_CFG+4U
	)return ENODEV;
	memzero(d,sizeof(*d));
	d->dev=dev,d->desc=dev->of.match->data,d->irq=IRQ_SPURIOUS;
	d->dma_address=UINT64_MAX;
	d->se=(geni_se){
		.dev=dev,
		.base=(uint8_t*)(uintptr_t)dev->res->base,
	};
	/* Downstream marks the I2C hub with a property instead of a compatible. */
	if(d->desc==&geni_i2c_downstream&&geni_i2c_has_property(d,"qcom,i2c-hub"))d->desc=&geni_i2c_downstream_hub;
	if((r=geni_se_resources_get(&d->se))!=0)return r;
	if(d->desc->master_hub){
		d->core_clock=clk_get(dev,"core");
		if(!d->core_clock&&d->desc==&geni_i2c_downstream_hub)d->core_clock=clk_get(dev,"core-clk");
		if(!d->core_clock){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if((r=clk_prepare_enable(d->core_clock))!=0)goto fail;
		d->core_clock_on=true;
	}
	if((r=geni_se_resources_on(&d->se))!=0)goto fail;
	d->resources_on=true;
	if((r=geni_i2c_select_timing(d))!=0)goto fail;
	/*
	 * Another execution environment drives this engine too; only GSI can
	 * take its lock, and the timing then travels in each config element.
	 */
	d->shared=geni_i2c_has_property(d,"qcom,shared");
	if(!d->shared)geni_i2c_program_timing(d);
	proto=geni_se_read_proto(&d->se);
	if(proto==GENI_SE_INVALID_PROTO){
		/* Boot firmware left this engine empty; load the I2C image as Linux does. */
		r=geni_se_load_firmware(
			&d->se,GENI_SE_I2C,
			geni_i2c_has_property(d,"qcom,enable-gsi-dma")?GENI_GPI_DMA:GENI_SE_FIFO
		);
		if(r)goto fail;
		proto=geni_se_read_proto(&d->se);
	}
	if(proto!=GENI_SE_I2C){
		dev_error(dev,"serial engine protocol is %u, expected I2C",proto);
		r=proto==GENI_SE_INVALID_PROTO?ENOTSUP:ENXIO;
		goto fail;
	}
	spinlock_init(&d->state_lock);
	completion_init(&d->complete,"qcom-geni-i2c");
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,geni_i2c_irq_handler,d,"qcom-geni-i2c"))!=0)
		goto fail;
	d->irq=irq,d->irq_type=type,d->irq_claimed=true;
	force_gpi=geni_i2c_has_property(d,"qcom,enable-gsi-dma");
	fifo_disabled=!!(geni_i2c_read(d,GENI_IF_DISABLE_RO)&FIFO_IF_DISABLE);
	if(d->shared&&d->desc->no_internal_dma){
		r=ENOTSUP;
		goto fail;
	}
	if((force_gpi||fifo_disabled||d->shared)&&!d->desc->no_internal_dma){
		if((r=geni_i2c_setup_gpi(d))!=0)goto fail;
	}else{
		tx_depth=geni_se_get_tx_fifo_depth(&d->se);
		if(!tx_depth)tx_depth=d->desc->fallback_tx_depth;
		if(tx_depth<2U||tx_depth>256U){
			r=EINVAL;
			goto fail;
		}
		d->tx_watermark=tx_depth-1U;
		r=geni_se_init(&d->se,MIN(d->tx_watermark,63U),MIN(tx_depth,63U));
		if(r)goto fail;
		mmio_write32(d->se.base+SE_GENI_M_IRQ_EN_SET,GENI_I2C_GP_ERROR_IRQS);
		r=geni_se_config_packing(&d->se,8U,4U,true,true,true);
		if(r)goto fail;
		if((r=geni_se_select_mode(&d->se,GENI_SE_FIFO))!=0)goto fail;
	}
	memzero(&d->adapter,sizeof(d->adapter));
	strlcpy(d->adapter.name,dev->id,sizeof(d->adapter.name));
	d->adapter.nr=geni_i2c_alias_id(&dev->of);
	d->adapter.algo=&geni_i2c_algorithm,d->adapter.algo_data=d;
	d->adapter.dev=dev,d->adapter.of_node=&dev->of;
	d->adapter.retries=3,d->adapter.timeout_ms=GENI_I2C_TIMEOUT_MS;
	if((r=i2c_add_adapter(&d->adapter))!=0)goto fail;
	dev_info(
		dev,"GENI I2C i2c-%d at 0x%"FMT_H64" (%u Hz, %s mode%s)",
		d->adapter.nr,dev->res->real,d->timing->bus_hz,d->gpi_mode?"GPI DMA":"FIFO/SE DMA",
		d->shared?", shared":""
	);
	return 0;
fail:
	cleanup=geni_i2c_release(d);
	if(cleanup){
		dev->remove_pending=true;
		return cleanup;
	}
	return r;
}

static int geni_i2c_remove(device*dev){
	geni_i2c*d;
	if(unlikely(!dev||!(d=dev->data)))return EINVAL;
	return geni_i2c_release(d);
}

#endif
static const of_match geni_i2c_of_match[]={
	OF_MATCH("qcom,geni-i2c",&geni_i2c_standard),
	OF_MATCH("qcom,i2c-geni",&geni_i2c_downstream),
	OF_MATCH("qcom,geni-i2c-master-hub",&geni_i2c_master_hub),
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_geni_i2c_acpi,geni_i2c_of_match,false);
#else
extern const struct driver_acpi_ops qcom_geni_i2c_acpi;

static driver geni_i2c_driver={
	.acpi=&qcom_geni_i2c_acpi,
	.id="qcom-geni-i2c",
	.name="Qualcomm GENI I2C controller",
	.type=DRIVER_I2C_BUS,
	.data_size=sizeof(geni_i2c),
	.probe=geni_i2c_probe,
	.remove=geni_i2c_remove,
	.of=(of_match*)geni_i2c_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(geni_i2c_driver);
#endif
