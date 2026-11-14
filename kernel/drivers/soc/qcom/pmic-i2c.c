/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm I2C PMIC transport and peripheral IRQs, from qcom-i2c-pmic.c. */

#define TAG "qcom-i2c-pmic"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/connections/i2c.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/regmap.h>

#define PMIC_PERIPHERALS 16U

typedef struct pmic_i2c{
	device*dev;
	i2c_device bus;
	regmap*map;
	irq_chip chip;
	irq_domain*domain;
	spinlock lock;
	completion event;
	task*worker;
	unsigned parent_irq,count;
	bool parent_registered,worker_started,stopping;
	struct{uint8_t id,enabled,type,high,low;}periph[PMIC_PERIPHERALS];
}pmic_i2c;

static int pmic_read(void*context,uint32_t reg,uint32_t*value){
	pmic_i2c*p=context;
	i2c_client*c=p->bus.client;
	uint8_t address[]={reg>>8,reg&255},data;
	i2c_msg messages[]={
		{.addr=c->addr,.len=2,.buf=address},
		{.addr=c->addr,.flags=I2C_M_RD,.len=1,.buf=&data},
	};
	int done=0,r=i2c_transfer(c->adapter,messages,2,&done);
	if(!r&&done!=2)r=EIO;
	if(!r)*value=data;
	return r;
}

static int pmic_write(void*context,uint32_t reg,uint32_t value){
	pmic_i2c*p=context;
	i2c_client*c=p->bus.client;
	uint8_t data[]={reg>>8,reg&255,value};
	i2c_msg message={.addr=c->addr,.len=3,.buf=data};
	int done=0,r=i2c_transfer(c->adapter,&message,1,&done);
	return r?r:(done==1?0:EIO);
}

static const regmap_bus pmic_bus={.read=pmic_read,.write=pmic_write};
static const regmap_config pmic_config={.reg_bits=16,.val_bits=8,.reg_stride=1,.max_register=65535};

static void pmic_irq_enabled(irq_data*data,bool enabled){
	pmic_i2c*p=data->chip->data;
	unsigned i=data->hwirq/8,bit=BIT(data->hwirq%8);
	uintn_t flags=spinlock_lock_irqsave(&p->lock);
	if(enabled)p->periph[i].enabled|=bit;
	else p->periph[i].enabled&=~bit;
	spinlock_unlock_irqrestore(&p->lock,flags);
	complete(&p->event);
}

static void pmic_irq_enable(irq_data*data){pmic_irq_enabled(data,true);}
static void pmic_irq_disable(irq_data*data){pmic_irq_enabled(data,false);}

static int pmic_irq_type(irq_data*data,irq_type type){
	pmic_i2c*p=data->chip->data;
	unsigned i=data->hwirq/8,bit=BIT(data->hwirq%8);
	bool edge=type==IRQ_TYPE_EDGE_RISING||type==IRQ_TYPE_EDGE_FALLING||type==IRQ_TYPE_EDGE_BOTH;
	if(!edge&&type!=IRQ_TYPE_LEVEL_HIGH&&type!=IRQ_TYPE_LEVEL_LOW)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&p->lock);
	p->periph[i].type=(p->periph[i].type&~bit)|(edge?bit:0);
	p->periph[i].high=(p->periph[i].high&~bit)|((type==IRQ_TYPE_EDGE_RISING||type==IRQ_TYPE_EDGE_BOTH||type==IRQ_TYPE_LEVEL_HIGH)?bit:0);
	p->periph[i].low=(p->periph[i].low&~bit)|((type==IRQ_TYPE_EDGE_FALLING||type==IRQ_TYPE_EDGE_BOTH||type==IRQ_TYPE_LEVEL_LOW)?bit:0);
	spinlock_unlock_irqrestore(&p->lock,flags);
	complete(&p->event);
	return 0;
}

static int pmic_irq_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	pmic_i2c*p=domain->host_data;
	if(spec->param_count!=3||spec->param[1]>7)return EINVAL;
	for(unsigned i=0;i<p->count;i++)if(p->periph[i].id==spec->param[0]){
		*hwirq=i*8+spec->param[1];
		*type=spec->param[2]&15;
		return 0;
	}
	return ENODEV;
}

static const irq_domain_ops pmic_domain_ops={.translate=pmic_irq_translate};

static bool pmic_parent_irq(unsigned irq,void*argument){
	pmic_i2c*p=argument;
	irq_disable(irq);
	complete(&p->event);
	return true;
}

static int pmic_service(pmic_i2c*p){
	int r;
	for(unsigned i=0;i<p->count;i++){
		uintn_t flags=spinlock_lock_irqsave(&p->lock);
		uint8_t mask=p->periph[i].enabled,type=p->periph[i].type,high=p->periph[i].high,low=p->periph[i].low;
		spinlock_unlock_irqrestore(&p->lock,flags);
		uint32_t base=(uint32_t)p->periph[i].id<<8,status;
		if((r=regmap_write(p->map,base+0x16,(uint8_t)~mask))!=0)return r;
		if((r=regmap_write(p->map,base+0x11,type))!=0)return r;
		if((r=regmap_write(p->map,base+0x12,high))!=0)return r;
		if((r=regmap_write(p->map,base+0x13,low))!=0)return r;
		if((r=regmap_write(p->map,base+0x15,mask))!=0)return r;
		if((r=regmap_read(p->map,base+0x18,&status))!=0)return r;
		if((r=regmap_write(p->map,base+0x14,status))!=0)return r;
		for(unsigned bit=0;bit<8;bit++)if(status&mask&BIT(bit))irq_dispatch_domain(p->domain,i*8+bit,0);
	}
	return 0;
}

static int pmic_worker(void*argument){
	pmic_i2c*p=argument;
	for(;;){
		int r=wait_for_completion_timeout(&p->event,1000);
		if(__atomic_load_n(&p->stopping,__ATOMIC_ACQUIRE))break;
		if(r&&r!=ETIMEDOUT)continue;
		if(!pmic_service(p)&&!__atomic_load_n(&p->stopping,__ATOMIC_ACQUIRE))irq_enable(p->parent_irq);
	}
	return 0;
}

static int pmic_remove(device*dev){
	pmic_i2c*p=dev->data;
	int r;
	if(p->domain&&(r=irq_domain_close(p->domain))!=0)return r;
	__atomic_store_n(&p->stopping,true,__ATOMIC_RELEASE);
	if(p->parent_registered){
		irq_disable(p->parent_irq);
		if((r=irq_unregister_handler(p->parent_irq,pmic_parent_irq,p))!=0&&r!=ENOENT)return r;
		p->parent_registered=false;
	}
	if(p->worker){
		if(p->worker_started){
			complete_all(&p->event);
			do{r=task_join(p->worker,NULL);}while(r==EINTR);
			if(r)return r;
		}else task_free(p->worker);
		p->worker=NULL;
		p->worker_started=false;
	}
	if(p->domain){
		if((r=irq_domain_dispose_mappings(p->domain))!=0)return r;
		if((r=irq_domain_remove(p->domain))!=0)return r;
		p->domain=NULL;
	}
	if(p->map){
		if((r=regmap_exit(p->map))!=0)return r;
		p->map=NULL;
	}
	return p->bus.client?i2c_device_release(&p->bus):0;
}

static int pmic_probe(device*dev){
	pmic_i2c*p=dev->data;
	uint32_t value;
	irq_type type;
	int count,r,cleanup;
	p->dev=dev;
	spinlock_init(&p->lock);
	completion_init(&p->event,"i2c-pmic");
	if((r=i2c_device_init(dev,&p->bus))!=0)return r;
	p->map=regmap_init(dev,&pmic_bus,p,&pmic_config);
	if(!p->map){r=errno?:ENOMEM;goto fail;}
	if((r=regmap_read(p->map,0x104,&value))!=0){
		if(r==ENXIO||r==EREMOTEIO)r=ENODEV;
		goto fail;
	}
	if(value!=0x51){r=ENODEV;goto fail;}
	count=of_count_u32(&dev->of,"qcom,periph-map");
	if(count<=0||count>PMIC_PERIPHERALS){r=EINVAL;goto fail;}
	p->count=count;
	for(unsigned i=0;i<p->count;i++){
		if(of_read_u32_index(&dev->of,"qcom,periph-map",i,&value)||value>255){r=EINVAL;goto fail;}
		for(unsigned j=0;j<i;j++)if(p->periph[j].id==value){r=EINVAL;goto fail;}
		p->periph[i].id=value;
		if((r=regmap_write(p->map,(value<<8)|0x16,255))!=0)goto fail;
	}
	if((r=of_irq_get(&dev->of,0,&p->parent_irq,&type))!=0)goto fail;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(p->parent_irq,type))!=0)goto fail;
	p->chip=(irq_chip){.name="qcom-i2c-pmic",.data=p,.enable=pmic_irq_enable,.disable=pmic_irq_disable,.set_type=pmic_irq_type};
	p->domain=irq_domain_create("qcom-i2c-pmic",device_get_fdt(dev),dev->of.node,p->count*8,&p->chip,&pmic_domain_ops,p,NULL,0);
	if(!p->domain){r=errno?:ENOMEM;goto fail;}
	p->worker=task_create_kernel_ex("i2c-pmic",pmic_worker,p,TASK_PRIORITY_DEFAULT,false);
	if(!p->worker){r=errno?:ENOMEM;goto fail;}
	if((r=irq_register(p->parent_irq,pmic_parent_irq,p,"i2c-pmic"))!=0)goto fail;
	p->parent_registered=true;
	irq_disable(p->parent_irq);
	if((r=task_start(p->worker))!=0)goto fail;
	p->worker_started=true;
	irq_enable(p->parent_irq);
	return 0;
fail:
	cleanup=pmic_remove(dev);
	if(cleanup)dev->remove_pending=true;
	return cleanup?:r;
}

static of_match pmic_matches[]={{"qcom,i2c-pmic",NULL},{NULL,NULL}};

static bool pmic_bus_match(fdt tree,int node,const of_match*match){
	const driver*parent;
	int offset;
	(void)match;
	if((offset=of_parent_offset(tree,node))<0)return false;
	parent=driver_find_by_node(tree,offset,NULL);
	return parent&&parent->type==DRIVER_I2C_BUS;
}

static driver qcom_i2c_pmic_driver={
	.id="qcom-i2c-pmic",.name="Qualcomm I2C PMIC",.type=DRIVER_INTC,
	.data_size=sizeof(pmic_i2c),.probe=pmic_probe,.remove=pmic_remove,.of=pmic_matches,
	.of_check=pmic_bus_match,
};
REGISTER_DRIVER(qcom_i2c_pmic_driver);
