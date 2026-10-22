/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-qspi.h"

static void qspi_release(qcom_qspi*qspi){
	if(!qspi)return;
	if(qspi->irq_claimed){
		qspi_write(qspi,QSPI_MSTR_INT_EN,0);
		if(qspi->irq_armed)irq_disable(qspi->irq);
		(void)irq_unregister_handler(qspi->irq,qspi_irq_handler,qspi);
		qspi->irq_claimed=qspi->irq_armed=false;
	}
	if(qspi->dma_desc){
		dma_free_coherent(qspi->dev,sizeof(*qspi->dma_desc),qspi->dma_desc,qspi->dma_desc_address);
		qspi->dma_desc=NULL;
		qspi->dma_desc_address=UINT64_MAX;
	}
	if(qspi->memory_path){
		icc_put(qspi->memory_path);
		qspi->memory_path=NULL;
	}
	if(qspi->config_path){
		icc_put(qspi->config_path);
		qspi->config_path=NULL;
	}
	if(qspi->core_clock){
		if(qspi->core_enabled)clk_disable_unprepare(qspi->core_clock);
		clk_put(qspi->core_clock);
		qspi->core_clock=NULL;
	}
	if(qspi->iface_clock){
		if(qspi->iface_enabled)clk_disable_unprepare(qspi->iface_clock);
		clk_put(qspi->iface_clock);
		qspi->iface_clock=NULL;
	}
}

static int qspi_probe(device*dev){
	qcom_qspi*qspi;
	uint32_t num_cs=QSPI_NUM_CS;
	unsigned irq;
	irq_type type;
	int r;
	if(unlikely(!dev||!(qspi=dev->data)||!dev->res||dev->res->next||dev->res->length<QSPI_REQUIRED_SIZE))return ENODEV;
	memzero(qspi,sizeof(*qspi));
	qspi->dev=dev,qspi->base=(uint8_t*)(uintptr_t)dev->res->base;
	qspi->irq=IRQ_SPURIOUS,qspi->dma_desc_address=UINT64_MAX;
	spinlock_init(&qspi->state_lock);
	completion_init(&qspi->complete,"qcom-qspi");
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)goto fail;
	if(!(qspi->iface_clock=clk_get(dev,"iface"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(!(qspi->core_clock=clk_get(dev,"core"))){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(qspi->iface_clock))!=0)goto fail;
	qspi->iface_enabled=true;
	if((r=clk_prepare_enable(qspi->core_clock))!=0)goto fail;
	qspi->core_enabled=true;
	errno=0;
	qspi->config_path=icc_get_optional(dev,"qspi-config");
	if(!qspi->config_path&&errno){
		r=errno;
		goto fail;
	}
	errno=0;
	qspi->memory_path=icc_get_optional(dev,"qspi-memory");
	if(!qspi->memory_path&&errno){
		r=errno;
		goto fail;
	}
	if((r=qspi_vote_path(qspi->config_path,1))!=0||(r=qspi_vote_path(qspi->memory_path,1))!=0)goto fail;
	qspi->dma_desc=dma_alloc_coherent(dev,sizeof(*qspi->dma_desc),&qspi->dma_desc_address);
	if(qspi->dma_desc&&qspi->dma_desc_address<=UINT32_MAX&&!(qspi->dma_desc_address&(QSPI_DMA_ALIGNMENT-1U)))qspi->dma_available=true;
	else if(qspi->dma_desc){
		dma_free_coherent(dev,sizeof(*qspi->dma_desc),qspi->dma_desc,qspi->dma_desc_address);
		qspi->dma_desc=NULL;
		qspi->dma_desc_address=UINT64_MAX;
	}
	qspi_write(qspi,QSPI_MSTR_INT_EN,0);
	qspi_write(qspi,QSPI_MSTR_INT_STATUS,QSPI_ALL_IRQS);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,qspi_irq_handler,qspi,"qcom-qspi"))!=0)goto fail;
	qspi->irq=irq,qspi->irq_type=type,qspi->irq_claimed=true;
	if(of_read_u32(&dev->of,"num-cs",&num_cs))num_cs=QSPI_NUM_CS;
	else if(!num_cs||num_cs>QSPI_NUM_CS){
		r=EINVAL;
		goto fail;
	}
	memzero(&qspi->controller,sizeof(qspi->controller));
	strlcpy(qspi->controller.name,dev->id,sizeof(qspi->controller.name));
	qspi->controller.bus_num=qspi_alias_id(&dev->of);
	qspi->controller.num_chipselect=num_cs;
	qspi->controller.min_speed_hz=1;
	qspi->controller.max_speed_hz=QSPI_MAX_SPEED_HZ;
	qspi->controller.mode_bits=SPI_CPOL|SPI_CPHA|SPI_TX_DUAL|SPI_RX_DUAL|SPI_TX_QUAD|SPI_RX_QUAD;
	qspi->controller.bits_per_word_mask=SPI_BPW_MASK(8);
	qspi->controller.ops=&qspi_ops;
	qspi->controller.data=qspi;
	qspi->controller.dev=dev;
	qspi->controller.of_node=&dev->of;
	if((r=spi_register_controller(&qspi->controller))!=0)goto fail;
	dev_info(
		dev,"Qualcomm QSPI at 0x%"FMT_H64" (%s DMA)",
		dev->res->real,qspi->dma_available?"internal":"PIO-only"
	);
	return 0;
fail:
	qspi_release(qspi);
	return r;
}

static int qspi_remove(device*dev){
	qcom_qspi*qspi=dev?dev->data:NULL;
	int r;
	if(unlikely(!qspi))return EINVAL;
	if(qspi->controller.registered){
		r=spi_unregister_controller(&qspi->controller);
		if(r)return r;
	}
	qspi_release(qspi);
	return 0;
}

static of_match qspi_matches[]={
	{"qcom,qspi-v1",NULL},
	{NULL,NULL},
};

static driver qspi_driver={
	.id="qcom-qspi",
	.name="Qualcomm QSPI controller",
	.type=DRIVER_SPI_BUS,
	.data_size=sizeof(qcom_qspi),
	.probe=qspi_probe,
	.remove=qspi_remove,
	.of=qspi_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qspi_driver);
