/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include"geni-spi.h"

#define GENI_SPI_HANDOFF_BUS_LOCK_TIMEOUT_MS 100U

int geni_spi_setup_gpi(geni_spi *d)
{
	int r;

	d->tx_channel = dma_request_chan(d->dev, "tx");
	if (!d->tx_channel)
		return EPROBE_DEFER;
	d->rx_channel = dma_request_chan(d->dev, "rx");
	if (!d->rx_channel) {
		r = EPROBE_DEFER;
		goto release_channels;
	}
	if (!d->tx_channel->device || !d->tx_channel->device->dev ||
	    !d->rx_channel->device ||
	    d->rx_channel->device->dev != d->tx_channel->device->dev) {
		r = EINVAL;
		goto release_channels;
	}
	r = geni_se_select_mode(&d->se, GENI_GPI_DMA);
	if (r)
		goto release_channels;
	d->gpi_mode = true;
	return 0;

release_channels:
	dma_release_chan(d->rx_channel);
	dma_release_chan(d->tx_channel);
	d->rx_channel = NULL;
	d->tx_channel = NULL;
	return r;
}

static int geni_spi_handoff_prepare(device_handoff_participant*participant,void**prepared){
	*prepared=participant->context;
	return 0;
}

static int geni_spi_handoff_drain(device_handoff_participant*participant,void*prepared){
	geni_spi*d=prepared;
	int r;
	(void)participant;
	__atomic_store_n(&d->handoff_draining,true,__ATOMIC_RELEASE);
	if((r=mutex_lock_timeout(&d->controller.bus_lock,
		GENI_SPI_HANDOFF_BUS_LOCK_TIMEOUT_MS))!=0){
		__atomic_store_n(&d->handoff_draining,false,__ATOMIC_RELEASE);
		dev_warn(d->dev,"GPI handoff could not drain the controller: %s",strerror(r));
		return r;
	}
	if(!(r=geni_spi_gpi_recover(d)))r=geni_spi_gpi_free_buffers(d);
	mutex_unlock(&d->controller.bus_lock);
	if(r)__atomic_store_n(&d->handoff_draining,false,__ATOMIC_RELEASE);
	return r;
}

static void geni_spi_handoff_rollback(device_handoff_participant*participant,void*prepared){
	geni_spi*d=prepared;
	(void)participant;
	__atomic_store_n(&d->handoff_draining,false,__ATOMIC_RELEASE);
}

static void geni_spi_handoff_release(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

static int geni_spi_handoff_stop(device_handoff_participant*participant,void*prepared){
	geni_spi*d=prepared;
	(void)participant;
	return d->gpi_tx||d->gpi_rx?EBUSY:0;
}

static bool geni_spi_handoff_owns_dma(device_handoff_participant*participant,void*prepared,device*owner){
	geni_spi*d=prepared?prepared:participant->context;
	return (d->gpi_tx||d->gpi_rx)&&owner==geni_spi_dma_device(d);
}

static const device_handoff_ops geni_spi_handoff_ops={
	.prepare=geni_spi_handoff_prepare,
	.drain=geni_spi_handoff_drain,
	.rollback=geni_spi_handoff_rollback,
	.release=geni_spi_handoff_release,
	.stop=geni_spi_handoff_stop,
	.owns_dma=geni_spi_handoff_owns_dma,
};

int geni_spi_register_handoff(geni_spi*d){
	int r;
	if(!d->gpi_mode)return 0;
	d->handoff=(device_handoff_participant){.name=d->dev->id,.ops=&geni_spi_handoff_ops,.context=d};
	if((r=device_handoff_register(&d->handoff))!=0)return r;
	d->handoff_registered=true;
	return 0;
}

static int geni_spi_release_probe(geni_spi*d){
	int r;
	if(d->controller.registered&&(r=spi_unregister_controller(&d->controller))!=0)return r;
	if((r=geni_spi_gpi_recover(d))!=0)return r;
	if((r=geni_spi_gpi_free_buffers(d))!=0)return r;
	if(d->handoff_registered&&(r=device_handoff_unregister(&d->handoff))!=0)return r;
	d->handoff_registered=false;
	if(d->irq_claimed){
		if(d->irq_armed)irq_disable(d->irq);
		(void)irq_unregister_handler(d->irq,geni_spi_irq_handler,d);
		d->irq_claimed=d->irq_armed=false;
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
		(void)geni_se_resources_off(&d->se);
		d->resources_on=false;
	}
	geni_se_resources_put(&d->se);
	return 0;
}

static int geni_spi_probe(device*dev){
	geni_spi*d;
	const uint64_t*clock_table;
	uint32_t configured_num_cs,num_cs=GENI_SPI_MAX_CS,proto,trans_cfg,max_speed;
	unsigned irq;
	irq_type type;
	bool force_gpi,fifo_disabled;
	uint64_t minimum;
	int r,cleanup;
	if(
		!dev||!(d=dev->data)||!dev->res||dev->res->next||
		dev->res->length<SE_DMA_GENERAL_CFG+4U
	)return ENODEV;
	memzero(d,sizeof(*d));
	d->dev=dev,d->irq=IRQ_SPURIOUS,d->tx_dma=d->rx_dma=UINT64_MAX;
	d->gpi_se_data=dev->of.match&&dev->of.match->data;
	d->last_mode=UINT32_MAX,d->last_cs=UINT8_MAX;
	d->se=(geni_se){
		.dev=dev,
		.base=(uint8_t*)(uintptr_t)dev->res->base,
	};
	if((r=geni_se_resources_get(&d->se))!=0)return r;
	if((r=geni_se_clk_tbl_get(&d->se,&clock_table))!=0){
		if(!clk_get_rate(d->se.clock)&&(r==ENOENT||r==ENODEV||r==ENOTSUP))r=EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_set_rate(d->se.clock,clock_table[0]))!=0){
		if(!clk_get_rate(d->se.clock)&&(r==ENOENT||r==ENODEV||r==ENOTSUP))r=EPROBE_DEFER;
		goto fail;
	}
	if((r=geni_se_resources_on(&d->se))!=0)goto fail;
	d->resources_on=true;
	if(geni_spi_has_property(d,"spi-slave")){
		r=ENOTSUP;
		goto fail;
	}
	proto=geni_se_read_proto(&d->se);
	if(proto!=GENI_SE_SPI){
		dev_error(dev,"serial engine protocol is %u, expected SPI",proto);
		r=proto==GENI_SE_INVALID_PROTO?ENOTSUP:ENXIO;
		goto fail;
	}
	d->tx_fifo_depth=geni_se_get_tx_fifo_depth(&d->se);
	d->fifo_width_bits=geni_se_get_tx_fifo_width(&d->se);
	if(
		d->tx_fifo_depth<4U||d->tx_fifo_depth>256U||
		d->fifo_width_bits<8U||d->fifo_width_bits>32U
	){
		dev_error(
			dev,"invalid GENI FIFO parameters: QUP 0x%08x, HW_PARAM_0 0x%08x, interface 0x%08x, TX depth %u, width %u",
			geni_se_get_qup_hw_version(&d->se),geni_spi_read(d,SE_HW_PARAM_0),geni_spi_read(d,GENI_IF_DISABLE_RO),
			d->tx_fifo_depth,d->fifo_width_bits
		);
		r=EINVAL;
		goto fail;
	}
	d->oversampling=(GENI_SE_VERSION_MAJOR(geni_se_get_qup_hw_version(&d->se))==1U&&GENI_SE_VERSION_MINOR(geni_se_get_qup_hw_version(&d->se))==0U)?2U:1U;
	r=geni_se_init(&d->se,MIN(d->tx_fifo_depth-3U,63U),MIN(d->tx_fifo_depth-2U,63U));
	if(r)goto fail;
	trans_cfg=geni_spi_read(d,SE_SPI_TRANS_CFG)&~GENI_SPI_CS_TOGGLE;
	geni_spi_write(d,SE_SPI_TRANS_CFG,trans_cfg);
	geni_spi_write(d,SE_SPI_LOOPBACK,0);
	geni_spi_write(d,SE_SPI_DEMUX_SEL,0);
	geni_spi_write(d,SE_SPI_CPHA,0);
	geni_spi_write(d,SE_SPI_CPOL,0);
	geni_spi_write(d,SE_SPI_DEMUX_OUTPUT_INV,0);
	spinlock_init(&d->state_lock);
	completion_init(&d->complete,"qcom-geni-spi");
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,geni_spi_irq_handler,d,"qcom-geni-spi"))!=0)goto fail;
	d->irq=irq,d->irq_type=type,d->irq_claimed=true;
	force_gpi=geni_spi_has_property(d,"qcom,enable-gsi-dma");
	fifo_disabled=!!(geni_spi_read(d,GENI_IF_DISABLE_RO)&FIFO_IF_DISABLE);
	if(force_gpi||fifo_disabled){
		if((r=geni_spi_setup_gpi(d))!=0)goto fail;
	}else if((r=geni_se_select_mode(&d->se,GENI_SE_FIFO))!=0)goto fail;
	r=of_read_u32(&dev->of,"num-cs",&configured_num_cs);
	if(!r){
		if(!configured_num_cs||configured_num_cs>GENI_SPI_MAX_CS){
			r=EINVAL;
			goto fail;
		}
		num_cs=configured_num_cs;
	}else if(r!= -FDT_ERR_NOTFOUND){
		r=EINVAL;
		goto fail;
	}
	memzero(&d->controller,sizeof(d->controller));
	strlcpy(d->controller.name,dev->id,sizeof(d->controller.name));
	d->controller.bus_num=geni_spi_alias_id(&dev->of);
	d->controller.num_chipselect=num_cs;
	minimum=(clock_table[0]+(uint64_t)d->oversampling*0xfffU-1U)/((uint64_t)d->oversampling*0xfffU);
	d->controller.min_speed_hz=(uint32_t)MAX(minimum,1U);
	d->controller.max_speed_hz=GENI_SPI_MAX_SPEED;
	r=of_read_u32(&dev->of,"spi-max-frequency",&max_speed);
	if(!r){
		if(max_speed<minimum){r=EINVAL;goto fail;}
		d->controller.max_speed_hz=MIN(max_speed,GENI_SPI_MAX_SPEED);
	}else if(r!=-FDT_ERR_NOTFOUND){r=EINVAL;goto fail;}
	d->controller.mode_bits=SPI_CPOL|SPI_CPHA|SPI_LOOP|SPI_CS_HIGH;
	d->controller.bits_per_word_mask=UINT32_MAX&~GENI_GENMASK(2,0);
	d->controller.ops=&geni_spi_ops;
	d->controller.data=d;
	d->controller.dev=dev;
	d->controller.of_node=&dev->of;
	if((r=spi_register_controller(&d->controller))!=0)goto fail;
	if((r=geni_spi_register_handoff(d))!=0)goto fail;
	dev_info(
		dev,"GENI SPI at 0x%"FMT_H64" (%u-word FIFO, %s mode)",
		dev->res->real,d->tx_fifo_depth,d->gpi_mode?"GPI DMA":"FIFO/SE DMA"
	);
	return 0;
fail:
	if((cleanup=geni_spi_release_probe(d))!=0){
		dev->remove_pending=true;
		return cleanup;
	}
	return r;
}

static int geni_spi_remove(device*dev){
	geni_spi*d;
	if(unlikely(!dev||!(d=dev->data)))return EINVAL;
	return geni_spi_release_probe(d);
}

#endif
static const of_match geni_spi_of_match[]={
	{"qcom,geni-spi",NULL},
	/* Downstream firmware transfers payloads through the SE stream. */
	{"qcom,spi-geni",(void*)1},
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_geni_spi_acpi,geni_spi_of_match,false);
#else
extern const struct driver_acpi_ops qcom_geni_spi_acpi;

static driver geni_spi_driver={
	.acpi=&qcom_geni_spi_acpi,
	.id="qcom-geni-spi",
	.name="Qualcomm GENI SPI controller",
	.type=DRIVER_SPI_BUS,
	.data_size=sizeof(geni_spi),
	.probe=geni_spi_probe,
	.remove=geni_spi_remove,
	.of=(of_match*)geni_spi_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(geni_spi_driver);
#endif
