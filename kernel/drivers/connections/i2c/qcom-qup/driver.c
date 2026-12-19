/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "qup-i2c.h"

#define QUP_I2C_DEFAULT_HZ 100000U
#define QUP_I2C_MAX_HZ     1000000U

static int qup_i2c_alias_id(of_node*node){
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
			!value||!name||length<=0||strncmp(name,"i2c",3)||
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

static int qup_i2c_release(qup_i2c*d){
	int first=0,r;
	if(!d)return 0;
	if(d->adapter.registered&&(r=i2c_del_adapter(&d->adapter))!=0)return r;
	if(d->irq_claimed){
		if(d->irq_armed)irq_disable(d->irq);
		if((r=irq_unregister_handler(d->irq,qup_i2c_irq_handler,d))!=0&&
			r!=ENOENT&&!first)first=r;
		d->irq_claimed=d->irq_armed=false;
	}
	qup_i2c_bam_release(d);
	qup_resources_put(&d->qup);
	return first;
}

static const i2c_algorithm qup_i2c_algorithm={
	.master_xfer=qup_i2c_xfer,
	.functionality=qup_i2c_functionality,
};

int qup_i2c_probe(device*dev){
	qup_i2c*d;
	qup_fifo_geometry geometry;
	uint32_t bus_hz=QUP_I2C_DEFAULT_HZ;
	unsigned irq;
	irq_type type;
	uint32_t hw_version;
	int cleanup,r;
	if(
		!dev||!(d=dev->data)||!dev->res||dev->res->next||
		dev->res->length<QUP_I2C_MASTER_GEN+4U
	)return ENODEV;
	memzero(d,sizeof(*d));
	d->dev=dev;
	d->io=&qup_i2c_mmio_io;
	d->irq=IRQ_SPURIOUS;
	if((r=qup_init(&d->qup,dev,&qup_v2))!=0)return r;
	if((r=qup_resources_get(&d->qup))!=0)return r;
	if((r=qup_enable(&d->qup))!=0)goto fail;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)goto fail;
	if((r=qup_i2c_bam_init(d))!=0)goto fail;
	r=of_read_u32(&dev->of,"clock-frequency",&bus_hz);
	if(r==-FDT_ERR_NOTFOUND)bus_hz=QUP_I2C_DEFAULT_HZ;
	else if(r){
		r=EINVAL;
		goto fail;
	}
	if(!bus_hz||bus_hz>QUP_I2C_MAX_HZ){
		r=EINVAL;
		goto fail;
	}
	d->bus_hz=bus_hz;
	d->src_hz=(uint32_t)clk_get_rate(d->qup.core_clk);
	if(!d->src_hz){
		r=EPROBE_DEFER;
		goto fail;
	}
	if((r=qup_set_bandwidth(&d->qup,d->src_hz,8U))!=0)goto fail;
	if((r=qup_i2c_clock_control(d->src_hz,bus_hz,&d->clk_ctl))!=0)goto fail;
	if((r=qup_fifo_decode(&d->qup,&geometry))!=0)goto fail;
	d->out_block=geometry.out_block;
	d->in_block=geometry.in_block;
	d->out_fifo=geometry.out_fifo;
	d->in_fifo=geometry.in_fifo;
	if(!d->out_block||!d->in_block||!d->out_fifo||!d->in_fifo){
		r=EINVAL;
		goto fail;
	}
	hw_version=qup_read(&d->qup,QUP_I2C_HW_VERSION);
	dev_dbg(dev,"QUP I2C revision %08x",hw_version);
	if((r=qup_reset(&d->qup,timer_read_milliseconds()+QUP_I2C_TIMEOUT_MS))!=0)
		goto fail;
	spinlock_init(&d->state_lock);
	completion_init(&d->complete,"qcom-qup-i2c");
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,qup_i2c_irq_handler,d,"qcom-qup-i2c"))!=0)goto fail;
	d->irq=irq,d->irq_type=type,d->irq_claimed=true;
	if((r=irq_set_type(d->irq,d->irq_type))!=0&&r!=ENOTSUP)goto fail;
	irq_enable(d->irq);
	d->irq_armed=true;
	memzero(&d->adapter,sizeof(d->adapter));
	strlcpy(d->adapter.name,dev->id,sizeof(d->adapter.name));
	d->adapter.nr=qup_i2c_alias_id(&dev->of);
	d->adapter.algo=&qup_i2c_algorithm;
	d->adapter.algo_data=d;
	d->adapter.dev=dev;
	d->adapter.of_node=&dev->of;
	d->adapter.retries=3;
	d->adapter.timeout_ms=QUP_I2C_TIMEOUT_MS;
	if((r=i2c_add_adapter(&d->adapter))!=0)goto fail;
	dev_info(
		dev,"QUP I2C i2c-%d at 0x%"FMT_H64" (%u Hz, %u-byte FIFO)",
		d->adapter.nr,dev->res->real,d->bus_hz,d->out_fifo
	);
	return 0;
fail:
	cleanup=qup_i2c_release(d);
	if(cleanup)return cleanup;
	return r;
}

int qup_i2c_remove(device*dev){
	qup_i2c*d;
	if(unlikely(!dev||!(d=dev->data)))return EINVAL;
	return qup_i2c_release(d);
}

static const of_match qup_i2c_of_match[]={
	{"qcom,i2c-qup-v2.1.1",NULL},
	{"qcom,i2c-qup-v2.2.1",NULL},
	{NULL,NULL},
};

static driver qup_i2c_driver={
	.id="qcom-qup-i2c",
	.name="Qualcomm QUP I2C controller",
	.type=DRIVER_I2C_BUS,
	.data_size=sizeof(qup_i2c),
	.probe=qup_i2c_probe,
	.remove=qup_i2c_remove,
	.of=(of_match*)qup_i2c_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qup_i2c_driver);
