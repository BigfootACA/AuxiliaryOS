/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SPMI PMIC arbiter interrupt controller. */

#define TAG "qcom-spmi-arb"
#include "qcom-spmi-pmic-arb.h"

static uint64_t pmic_arb_hwirq(uint8_t sid,uint8_t peripheral,uint8_t irq,uint16_t apid){
	return ((uint64_t)(sid&0x1fU)<<24)|((uint64_t)peripheral<<16)|((uint64_t)(irq&7U)<<13)|(apid&0x1fffU);
}

static uint8_t pmic_arb_hwirq_sid(uint64_t hwirq){
	return (hwirq>>24)&0x1fU;
}

static uint8_t pmic_arb_hwirq_per(uint64_t hwirq){
	return (hwirq>>16)&0xffU;
}

static uint8_t pmic_arb_hwirq_irq(uint64_t hwirq){
	return (hwirq>>13)&7U;
}

static uint16_t pmic_arb_hwirq_apid(uint64_t hwirq){
	return hwirq&0x1fffU;
}

static uint8_t*pmic_arb_acc_enable_addr(pmic_arb_bus*bus,uint16_t apid){
	pmic_arb*arb=bus->arb;
	switch(arb->revision){
		case PMIC_ARB_V1:return bus->intr+0x200U+4U*apid;
		case PMIC_ARB_V2:
		case PMIC_ARB_V3:return bus->intr+0x1000U*apid;
		case PMIC_ARB_V5:return arb->wr_base+0x100U+0x10000U*apid;
		case PMIC_ARB_V7:return arb->wr_base+0x100U+0x1000U*apid;
		case PMIC_ARB_V8:
		case PMIC_ARB_V8P5:return arb->wr_base+0x100U+0x200U*apid;
		default:return NULL;
	}
}

static uint8_t*pmic_arb_irq_status_addr(pmic_arb_bus*bus,uint16_t apid){
	pmic_arb*arb=bus->arb;
	switch(arb->revision){
		case PMIC_ARB_V1:return bus->intr+0x600U+4U*apid;
		case PMIC_ARB_V2:
		case PMIC_ARB_V3:return bus->intr+4U+0x1000U*apid;
		case PMIC_ARB_V5:return arb->wr_base+0x104U+0x10000U*apid;
		case PMIC_ARB_V7:return arb->wr_base+0x104U+0x1000U*apid;
		case PMIC_ARB_V8:
		case PMIC_ARB_V8P5:return arb->wr_base+0x104U+0x200U*apid;
		default:return NULL;
	}
}

static uint8_t*pmic_arb_irq_clear_addr(pmic_arb_bus*bus,uint16_t apid){
	pmic_arb*arb=bus->arb;
	switch(arb->revision){
		case PMIC_ARB_V1:return bus->intr+0xa00U+4U*apid;
		case PMIC_ARB_V2:
		case PMIC_ARB_V3:return bus->intr+8U+0x1000U*apid;
		case PMIC_ARB_V5:return arb->wr_base+0x108U+0x10000U*apid;
		case PMIC_ARB_V7:return arb->wr_base+0x108U+0x1000U*apid;
		case PMIC_ARB_V8:
		case PMIC_ARB_V8P5:return arb->wr_base+0x108U+0x200U*apid;
		default:return NULL;
	}
}

static uint8_t*pmic_arb_owner_status_addr(pmic_arb_bus*bus,uint8_t ee,unsigned word){
	switch(bus->arb->revision){
		case PMIC_ARB_V1:return bus->intr+0x20U*ee+4U*word;
		case PMIC_ARB_V2:return bus->intr+0x100000U+0x1000U*ee+4U*word;
		case PMIC_ARB_V3:return bus->intr+0x200000U+0x1000U*ee+4U*word;
		case PMIC_ARB_V5:return bus->intr+0x10000U*ee+4U*word;
		case PMIC_ARB_V7:
		case PMIC_ARB_V8:
		case PMIC_ARB_V8P5:return bus->intr+0x1000U*ee+4U*word;
		default:return NULL;
	}
}

static int pmic_arb_periph_read(pmic_arb_bus*bus,uint8_t sid,uint16_t address,uint8_t*buffer,size_t length){
	return pmic_arb_controller_read(&bus->controller,SPMI_CMD_EXT_READL,sid,address,buffer,length);
}

static int pmic_arb_periph_write(pmic_arb_bus*bus,uint8_t sid,uint16_t address,const uint8_t*buffer,size_t length){
	return pmic_arb_controller_write(&bus->controller,SPMI_CMD_EXT_WRITEL,sid,address,buffer,length);
}

void pmic_arb_irq_enable(irq_data*data){
	pmic_arb_bus*bus=data?data->chip_data:NULL;
	uint16_t apid;
	uint8_t sid;
	uint8_t per;
	uint8_t irq;
	uint8_t enabled=0;
	uint8_t values[2];
	if(unlikely(!bus))return;
	apid=pmic_arb_hwirq_apid(data->hwirq);
	sid=pmic_arb_hwirq_sid(data->hwirq);
	per=pmic_arb_hwirq_per(data->hwirq);
	irq=pmic_arb_hwirq_irq(data->hwirq);
	if(pmic_arb_check_irq(bus,apid,sid,((uint16_t)per<<8)|QPNPINT_EN_SET)!=0)return;
	arb_write(pmic_arb_acc_enable_addr(bus,apid),0,PMIC_ARB_ACC_ENABLE);
	if(pmic_arb_periph_read(bus,sid,((uint16_t)per<<8)|QPNPINT_EN_SET,&enabled,1)!=0)return;
	if(!(enabled&BIT(irq))){
		values[0]=BIT(irq);
		values[1]=BIT(irq);
		(void)pmic_arb_periph_write(bus,sid,((uint16_t)per<<8)|QPNPINT_LATCHED_CLR,values,2);
	}
}

void pmic_arb_irq_disable(irq_data*data){
	pmic_arb_bus*bus=data?data->chip_data:NULL;
	uint16_t apid;
	uint8_t sid,per;
	uint8_t value;
	if(unlikely(!bus))return;
	apid=pmic_arb_hwirq_apid(data->hwirq);
	sid=pmic_arb_hwirq_sid(data->hwirq);
	per=pmic_arb_hwirq_per(data->hwirq);
	if(pmic_arb_check_irq(bus,apid,sid,((uint16_t)per<<8)|QPNPINT_EN_CLR)!=0)return;
	value=BIT(pmic_arb_hwirq_irq(data->hwirq));
	(void)pmic_arb_periph_write(bus,sid,((uint16_t)per<<8)|QPNPINT_EN_CLR,&value,1);
}

static void pmic_arb_irq_clear(irq_data*data){
	pmic_arb_bus*bus=data?data->chip_data:NULL;
	uint16_t apid;
	uint8_t sid,per;
	uint8_t value;
	if(unlikely(!bus))return;
	apid=pmic_arb_hwirq_apid(data->hwirq);
	sid=pmic_arb_hwirq_sid(data->hwirq);
	per=pmic_arb_hwirq_per(data->hwirq);
	if(pmic_arb_check_irq(bus,apid,sid,((uint16_t)per<<8)|QPNPINT_LATCHED_CLR)!=0)return;
	value=BIT(pmic_arb_hwirq_irq(data->hwirq));
	arb_write(pmic_arb_irq_clear_addr(bus,apid),0,value);
	(void)pmic_arb_periph_write(bus,sid,((uint16_t)per<<8)|QPNPINT_LATCHED_CLR,&value,1);
}

void pmic_arb_irq_ack(irq_data*data){
	if(data&&(data->type&IRQ_TYPE_EDGE_BOTH))pmic_arb_irq_clear(data);
}

void pmic_arb_irq_eoi(irq_data*data,uint64_t token){
	(void)token;
	if(data&&!(data->type&IRQ_TYPE_EDGE_BOTH))pmic_arb_irq_clear(data);
}

int pmic_arb_irq_set_type(irq_data*data,irq_type type){
	pmic_arb_bus*bus=data?data->chip_data:NULL;
	uint16_t apid;
	uint8_t bit;
	uint8_t sid,per;
	uint8_t values[3]={0};
	uint8_t masks[3];
	if(unlikely(!bus))return EINVAL;
	apid=pmic_arb_hwirq_apid(data->hwirq);
	sid=pmic_arb_hwirq_sid(data->hwirq);
	per=pmic_arb_hwirq_per(data->hwirq);
	if(pmic_arb_check_irq(bus,apid,sid,((uint16_t)per<<8)|QPNPINT_SET_TYPE)!=0)return EPERM;
	bit=BIT(pmic_arb_hwirq_irq(data->hwirq));
	masks[0]=bit;
	masks[1]=bit;
	masks[2]=bit;
	switch(type){
		case IRQ_TYPE_EDGE_RISING:
			values[0]=bit;
			values[1]=bit;
			break;
		case IRQ_TYPE_EDGE_FALLING:
			values[0]=bit;
			values[2]=bit;
			break;
		case IRQ_TYPE_EDGE_BOTH:
			values[0]=bit;
			values[1]=bit;
			values[2]=bit;
			break;
		case IRQ_TYPE_LEVEL_HIGH:
			values[1]=bit;
			break;
		case IRQ_TYPE_LEVEL_LOW:
			values[2]=bit;
			break;
		default:return EINVAL;
	}
	return pmic_arb_controller_masked_write(
		&bus->controller,
		sid,
		((uint16_t)per<<8)|QPNPINT_SET_TYPE,
		values,
		masks,
		sizeof(values)
	);
}

static int pmic_arb_domain_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	pmic_arb_bus*bus=domain?domain->host_data:NULL;
	uint16_t ppid;
	uint16_t apid;
	bool invalid=!bus||!spec||!hwirq||!type;
	int r;
	if(!invalid)invalid=spec->param_count!=4||spec->param[0]>=SPMI_MAX_SLAVE_ID||spec->param[1]>UINT8_MAX;
	if(!invalid)invalid=spec->param[2]>=8||spec->param[3]>(IRQ_TYPE_EDGE_BOTH|IRQ_TYPE_LEVEL_HIGH|IRQ_TYPE_LEVEL_LOW);
	if(unlikely(invalid))return EINVAL;
	ppid=(uint16_t)((spec->param[0]<<8)|spec->param[1]);
	if((r=pmic_arb_ppid_to_apid(bus,ppid,&apid))!=0)return r;
	*hwirq=pmic_arb_hwirq((uint8_t)spec->param[0],(uint8_t)spec->param[1],(uint8_t)spec->param[2],apid);
	*type=(irq_type)spec->param[3];
	if(apid<bus->min_apid)bus->min_apid=apid;
	if(apid>bus->max_apid)bus->max_apid=apid;
	return 0;
}

static int pmic_arb_domain_map(irq_domain*domain,irq_data*data){
	pmic_arb_bus*bus=domain?domain->host_data:NULL;
	uint16_t apid;
	uint8_t sid;
	uint8_t per;
	uint8_t irq;
	uint8_t value;
	int r;
	if(unlikely(!bus||!data||(apid=pmic_arb_hwirq_apid(data->hwirq))>=bus->arb->max_periphs||!bus->apids[apid].valid))return ERANGE;
	sid=pmic_arb_hwirq_sid(data->hwirq);
	per=pmic_arb_hwirq_per(data->hwirq);
	irq=pmic_arb_hwirq_irq(data->hwirq);
	if((r=pmic_arb_check_irq(bus,apid,sid,((uint16_t)per<<8)|QPNPINT_EN_CLR))!=0)return r;
	data->chip=&bus->chip;
	data->chip_data=bus;
	value=BIT(irq);
	if((r=pmic_arb_periph_write(bus,sid,((uint16_t)per<<8)|QPNPINT_EN_CLR,&value,1))!=0)return r;
	if((r=pmic_arb_periph_write(bus,sid,((uint16_t)per<<8)|QPNPINT_LATCHED_CLR,&value,1))!=0)return r;
	if(data->type!=IRQ_TYPE_NONE)return pmic_arb_irq_set_type(data,data->type);
	return 0;
}

const irq_domain_ops pmic_arb_domain_ops={
	.translate=pmic_arb_domain_translate,
	.map=pmic_arb_domain_map,
};

static bool pmic_arb_dispatch_apid(pmic_arb_bus*bus,uint16_t apid){
	uint32_t status;
	bool handled=false;
	if(apid>=bus->arb->max_periphs||!bus->apids[apid].valid||bus->apids[apid].irq_ee!=bus->arb->ee)return false;
	if(!(arb_read(pmic_arb_acc_enable_addr(bus,apid),0)&PMIC_ARB_ACC_ENABLE))return false;
	status=arb_read(pmic_arb_irq_status_addr(bus,apid),0)&0xffU;
	while(status){
		unsigned irq=(unsigned)__builtin_ctz(status);
		uint8_t sid=(bus->apids[apid].ppid>>8)&0x1fU;
		uint8_t per=bus->apids[apid].ppid&0xffU;
		uint64_t hwirq=pmic_arb_hwirq(sid,per,(uint8_t)irq,apid);
		status&=status-1U;
		if(!irq_dispatch_domain(bus->domain,hwirq,hwirq))arb_write(pmic_arb_irq_clear_addr(bus,apid),0,BIT(irq));
		handled=true;
	}
	return handled;
}

bool pmic_arb_irq_handler(unsigned parent_irq,void*arg){
	pmic_arb_bus*bus=arg;
	unsigned first;
	unsigned last;
	unsigned first_word;
	unsigned last_word;
	unsigned base_word;
	uint32_t pending;
	bool acc_valid=false;
	bool handled=false;
	(void)parent_irq;
	if(unlikely(!bus||!bus->domain||!bus->apid_count))return false;
	first=bus->min_apid<=bus->max_apid?bus->min_apid:bus->base_apid;
	last=bus->min_apid<=bus->max_apid?bus->max_apid:bus->base_apid+bus->apid_count-1U;
	first_word=first/32U;
	last_word=last/32U;
	base_word=bus->base_apid/32U;
	for(unsigned word=first_word;word<=last_word;word++){
		uint8_t*owner=pmic_arb_owner_status_addr(bus,bus->arb->ee,bus->arb->revision>=PMIC_ARB_V7?word-base_word:word);
		pending=arb_read(owner,0);
		if(pending)acc_valid=true;
		while(pending){
			unsigned bit=(unsigned)__builtin_ctz(pending);
			uint16_t apid=(uint16_t)(word*32U+bit);
			pending&=pending-1U;
			if(apid<first||apid>last||!bus->apids[apid].valid||bus->apids[apid].irq_ee!=bus->arb->ee)continue;
			if(pmic_arb_dispatch_apid(bus,apid))handled=true;
		}
	}
	if(!acc_valid)for(uint16_t apid=(uint16_t)first;apid<=last;apid++)
		if(pmic_arb_dispatch_apid(bus,apid))handled=true;
	return handled;
}
