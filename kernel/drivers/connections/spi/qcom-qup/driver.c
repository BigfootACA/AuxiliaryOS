/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "qup-spi.h"

#define QUP_SPI_DEFAULT_MAX_HZ QUP_SPI_MAX_RATE

static int qup_spi_alias_id(of_node*node){
	fdt tree=of_node_get_fdt(node);
	char target[512];
	int aliases,property;
	if(
		!tree||fdt_get_path(tree,node->node,target,sizeof(target))<0||
		(aliases=fdt_path_offset(tree,"/aliases"))<0
	)return -1;
	for(
		property=fdt_first_property_offset(tree,aliases);property>=0;
		property=fdt_next_property_offset(tree,property)
	){
		const char*name=NULL;
		const char*value;
		int length,id=0;
		value=fdt_getprop_by_offset(tree,property,&name,&length);
		if(
			!value||!name||length<=0||strncmp(name,"spi",3)||
			strcmp(value,target)||!name[3]
		)continue;
		for(size_t i=3;name[i];i++){
			if(name[i]<'0'||name[i]>'9'){
				id=-1;
				break;
			}
			id=id*10+(name[i]-'0');
		}
		if(id>=0)return id;
	}
	return -1;
}

static int qup_spi_release(qup_spi*d){
	int first=0,r;
	if(!d)return 0;
	if(d->controller.registered&&(r=spi_unregister_controller(&d->controller))!=0)
		return r;
	if(d->irq_claimed){
		if(d->irq_armed)irq_disable(d->irq);
		if((r=irq_unregister_handler(d->irq,qup_spi_irq_handler,d))!=0&&
			r!=ENOENT&&!first)first=r;
		d->irq_claimed=d->irq_armed=false;
	}
	qup_spi_bam_release(d);
	qup_resources_put(&d->qup);
	return first;
}

static const spi_controller_ops qup_spi_ops={
	.setup=qup_spi_setup,
	.prepare_message=qup_spi_prepare_message,
	.set_cs=qup_spi_set_cs,
	.transfer_one=qup_spi_transfer_one,
};

int qup_spi_probe(device*dev){
	qup_spi*d;
	qup_fifo_geometry geometry;
	uint32_t max_hz=QUP_SPI_DEFAULT_MAX_HZ,num_cs=QUP_SPI_MAX_CS;
	unsigned irq;
	irq_type type;
	int cleanup,r;
	if(
		!dev||!(d=dev->data)||!dev->res||dev->res->next||
		dev->res->length<QUP_SPI_ERROR_FLAGS_EN+4U
	)return ENODEV;
	memzero(d,sizeof(*d));
	d->dev=dev;
	d->io=&qup_spi_mmio_io;
	d->irq=IRQ_SPURIOUS;
	d->timeout_ms=QUP_SPI_DEFAULT_TIMEOUT_MS;
	if((r=qup_init(&d->qup,dev,&qup_v2))!=0)return r;
	if((r=qup_resources_get(&d->qup))!=0)return r;
	if((r=qup_enable(&d->qup))!=0)goto fail;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)goto fail;
	r=of_read_u32(&dev->of,"spi-max-frequency",&max_hz);
	if(r==-FDT_ERR_NOTFOUND)max_hz=QUP_SPI_DEFAULT_MAX_HZ;
	else if(r){
		r=EINVAL;
		goto fail;
	}
	if(!max_hz||max_hz>QUP_SPI_MAX_RATE){
		r=EINVAL;
		goto fail;
	}
	if((r=qup_fifo_decode(&d->qup,&geometry))!=0)goto fail;
	d->out_block=geometry.out_block;
	d->in_block=geometry.in_block;
	d->out_fifo=geometry.out_fifo;
	d->in_fifo=geometry.in_fifo;
	if(!d->out_block||!d->in_block||!d->out_fifo||!d->in_fifo){
		r=EINVAL;
		goto fail;
	}
	if((r=qup_reset(&d->qup,timer_read_milliseconds()+d->timeout_ms))!=0)
		goto fail;
	qup_spi_write(d,d->qup.variant->regs->operational,0);
	qup_spi_write(d,d->qup.variant->regs->io_mode,0);
	qup_spi_write(d,d->qup.variant->regs->operational_mask,0);
	qup_spi_write(d,QUP_SPI_ERROR_FLAGS_EN,
		QUP_SPI_ERROR_CLK_UNDER_RUN|QUP_SPI_ERROR_CLK_OVER_RUN);
	qup_spi_write(d,QUP_SPI_CONFIG,0);
	qup_spi_write(d,QUP_SPI_IO_CONTROL,QUP_SPI_IO_NO_TRI_STATE);
	spinlock_init(&d->state_lock);
	if((r=qup_spi_bam_init(d))!=0)goto fail;
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,qup_spi_irq_handler,d,"qcom-qup-spi"))!=0)goto fail;
	d->irq=irq,d->irq_type=type,d->irq_claimed=true;
	if((r=irq_set_type(d->irq,d->irq_type))!=0&&r!=ENOTSUP)goto fail;
	irq_enable(d->irq);
	d->irq_armed=true;
	r=of_read_u32(&dev->of,"num-cs",&num_cs);
	if(!r&&(!num_cs||num_cs>QUP_SPI_MAX_CS)){
		r=EINVAL;
		goto fail;
	}
	if(r==-FDT_ERR_NOTFOUND)num_cs=QUP_SPI_MAX_CS;
	else if(r){
		r=EINVAL;
		goto fail;
	}
	memzero(&d->controller,sizeof(d->controller));
	strlcpy(d->controller.name,dev->id,sizeof(d->controller.name));
	d->controller.bus_num=qup_spi_alias_id(&dev->of);
	d->controller.num_chipselect=num_cs;
	d->controller.max_speed_hz=max_hz;
	d->controller.mode_bits=SPI_CPOL|SPI_CPHA|SPI_CS_HIGH|SPI_LOOP;
	d->controller.bits_per_word_mask=UINT32_MAX&~(BIT(QUP_SPI_MIN_BPW)-1U);
	d->controller.ops=&qup_spi_ops;
	d->controller.data=d;
	d->controller.dev=dev;
	d->controller.of_node=&dev->of;
	if((r=spi_register_controller(&d->controller))!=0)goto fail;
	dev_info(
		dev,"QUP SPI at 0x%"FMT_H64" (%u Hz, IN %u/%u OUT %u/%u%s)",
		dev->res->real,max_hz,d->in_block,d->in_fifo,
		d->out_block,d->out_fifo,d->dma_enabled?", BAM":""
	);
	return 0;
fail:
	cleanup=qup_spi_release(d);
	if(cleanup)return cleanup;
	return r;
}

int qup_spi_remove(device*dev){
	qup_spi*d;
	if(unlikely(!dev||!(d=dev->data)))return EINVAL;
	return qup_spi_release(d);
}

static const of_match qup_spi_of_match[]={
	{"qcom,spi-qup-v2.1.1",NULL},
	{"qcom,spi-qup-v2.2.1",NULL},
	{NULL,NULL},
};

static driver qup_spi_driver={
	.id="qcom-qup-spi",
	.name="Qualcomm QUP SPI controller",
	.type=DRIVER_SPI_BUS,
	.data_size=sizeof(qup_spi),
	.probe=qup_spi_probe,
	.remove=qup_spi_remove,
	.of=(of_match*)qup_spi_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qup_spi_driver);
