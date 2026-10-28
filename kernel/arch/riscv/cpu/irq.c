#include<defines.h>
#include<stddef.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<call.h>
#include<platform.h>

#define PLIC_PRIORITY 0x0000
#define PLIC_PENDING 0x1000
#define PLIC_ENABLE 0x2000
#define PLIC_CONTEXT 0x200000

static volatile uintn_t *plic;
static uintn_t plic_base;
static irq_chip plic_chip;
static irq_domain *plic_domain;

static uint64_t plic_ack(irq_chip*chip){
	(void)chip;
	return plic?(plic[(PLIC_CONTEXT+4)/4]&0x3ff):0;
}

static void plic_eoi(irq_data*data,uint64_t token){
	(void)data;(void)token;
	if(plic)plic[(PLIC_CONTEXT+4)/4]=0;
}

static void plic_enable_irq(irq_data*data){
	if(!plic||!data)return;
	plic[(PLIC_ENABLE/4)+(data->hwirq/32)]|=1U<<(data->hwirq%32);
	plic[PLIC_PRIORITY/4+data->hwirq]=1;
}

static void plic_disable_irq(irq_data*data){
	if(!plic||!data)return;
	plic[(PLIC_ENABLE/4)+(data->hwirq/32)]&=~(1U<<(data->hwirq%32));
}

void arch_irq_init(void){
	plic_base=0xc000000;
	plic=(void*)plic_base;
	plic_chip=(irq_chip){
		.name="riscv-plic",
		.ack=plic_ack,
		.eoi=plic_eoi,
		.enable=plic_enable_irq,
		.disable=plic_disable_irq,
	};
	plic_domain=irq_domain_create(
		"riscv-plic",NULL,-1,1023,&plic_chip,NULL,NULL,NULL,
		IRQ_DOMAIN_PRIMARY
	);
	if(plic_domain)irq_set_primary_domain(plic_domain);
	asm volatile("csrs sie,%0"::"r"((uintn_t)(RISCV_SIE_SEIE|RISCV_SIE_SSIE)));
}
