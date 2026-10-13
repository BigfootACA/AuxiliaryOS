/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include"rockchip-gpio.h"
#include<kernel/mm/mmio.h>

static void rk_gpio_irq_enable(irq_data*data){
	rk_gpio*bank=data?data->chip_data:NULL;
	uintn_t flags;
	if(unlikely(!bank||data->hwirq>=RK_GPIO_LINES))return;
	flags=spinlock_lock_irqsave(&bank->lock);
	rk_gpio_write_bit(bank,bank->regs->port_eoi,(unsigned)data->hwirq,true);
	rk_gpio_write_bit(bank,bank->regs->int_en,(unsigned)data->hwirq,true);
	rk_gpio_write_bit(bank,bank->regs->int_mask,(unsigned)data->hwirq,false);
	spinlock_unlock_irqrestore(&bank->lock,flags);
}

static void rk_gpio_irq_disable(irq_data*data){
	rk_gpio*bank=data?data->chip_data:NULL;
	uintn_t flags;
	if(unlikely(!bank||data->hwirq>=RK_GPIO_LINES))return;
	flags=spinlock_lock_irqsave(&bank->lock);
	rk_gpio_write_bit(bank,bank->regs->int_mask,(unsigned)data->hwirq,true);
	spinlock_unlock_irqrestore(&bank->lock,flags);
}

static void rk_gpio_irq_eoi(irq_data*data,uint64_t token){
	rk_gpio*bank=data?data->chip_data:NULL;
	uintn_t flags;
	(void)token;
	if(unlikely(!bank||data->hwirq>=RK_GPIO_LINES))return;
	flags=spinlock_lock_irqsave(&bank->lock);
	rk_gpio_write_bit(bank,bank->regs->port_eoi,(unsigned)data->hwirq,true);
	spinlock_unlock_irqrestore(&bank->lock,flags);
}

static int rk_gpio_irq_set_type(irq_data*data,irq_type type){
	rk_gpio*bank=data?data->chip_data:NULL;
	uint32_t level,polarity,mask;
	unsigned bit;
	uintn_t flags;
	if(unlikely(!bank||data->hwirq>=RK_GPIO_LINES))return EINVAL;
	bit=(unsigned)data->hwirq;
	mask=BIT(bit);
	flags=spinlock_lock_irqsave(&bank->lock);
	rk_gpio_write_bit(bank,bank->regs->port_ddr,bit,false);
	level=rk_gpio_read(bank,bank->regs->int_type);
	polarity=rk_gpio_read(bank,bank->regs->int_polarity);
	if(type==IRQ_TYPE_EDGE_BOTH){
		if(bank->v2)rk_gpio_write_bit(bank,bank->regs->int_bothedge,bit,true);
		else{
			bank->toggle_edge|=mask;
			level&=~mask;
			if(mmio_read32(bank->base+bank->regs->ext_port)&mask)polarity&=~mask;
			else polarity|=mask;
		}
	}else{
		if(bank->v2)rk_gpio_write_bit(bank,bank->regs->int_bothedge,bit,false);
		else bank->toggle_edge&=~mask;
		switch(type){
			case IRQ_TYPE_EDGE_RISING:
				level|=mask;
				polarity|=mask;
			break;
			case IRQ_TYPE_EDGE_FALLING:
				level|=mask;
				polarity&=~mask;
			break;
			case IRQ_TYPE_LEVEL_HIGH:
				level&=~mask;
				polarity|=mask;
			break;
			case IRQ_TYPE_LEVEL_LOW:
				level&=~mask;
				polarity&=~mask;
			break;
			default:
				spinlock_unlock_irqrestore(&bank->lock,flags);
				return EINVAL;
		}
	}
	rk_gpio_write(bank,bank->regs->int_type,level);
	rk_gpio_write(bank,bank->regs->int_polarity,polarity);
	spinlock_unlock_irqrestore(&bank->lock,flags);
	return 0;
}

static int rk_gpio_irq_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	(void)domain;
	if(unlikely(!spec||!hwirq||!type||spec->param_count!=2||spec->param[0]>=RK_GPIO_LINES))return EINVAL;
	*hwirq=spec->param[0];
	*type=(irq_type)(spec->param[1]&0xfU);
	return 0;
}

static int rk_gpio_irq_map(irq_domain*domain,irq_data*data){
	rk_gpio*bank=domain?domain->host_data:NULL;
	if(unlikely(!bank||!data||data->hwirq>=RK_GPIO_LINES))return EINVAL;
	data->chip=&bank->irqchip;
	data->chip_data=bank;
	return 0;
}

static const irq_domain_ops rk_gpio_irq_domain_ops={
	.translate=rk_gpio_irq_translate,
	.map=rk_gpio_irq_map,
};

static void rk_gpio_toggle_edge(rk_gpio*bank,unsigned bit){
	uint32_t data,old,polarity,mask=BIT(bit);
	uintn_t flags;
	if(!(bank->toggle_edge&mask))return;
	data=mmio_read32(bank->base+bank->regs->ext_port);
	do{
		flags=spinlock_lock_irqsave(&bank->lock);
		polarity=rk_gpio_read(bank,bank->regs->int_polarity);
		polarity=(data&mask)?polarity&~mask:polarity|mask;
		rk_gpio_write(bank,bank->regs->int_polarity,polarity);
		spinlock_unlock_irqrestore(&bank->lock,flags);
		old=data;
		data=mmio_read32(bank->base+bank->regs->ext_port);
	}while((data&mask)!=(old&mask));
}

static bool rk_gpio_irq_cascade(unsigned irq,void*arg){
	rk_gpio*bank=arg;
	uint32_t pending;
	bool handled=false;
	(void)irq;
	if(unlikely(!bank||!bank->domain))return false;
	pending=mmio_read32(bank->base+bank->regs->int_status);
	while(pending){
		unsigned bit=(unsigned)__builtin_ctz(pending);
		pending&=pending-1;
		rk_gpio_toggle_edge(bank,bit);
		(void)irq_dispatch_domain(bank->domain,bit,bit);
		handled=true;
	}
	return handled||mmio_read32(bank->base+bank->regs->int_status)==0;
}

void rk_gpio_irq_release(rk_gpio*bank){
	if(!bank)return;
	if(bank->parent_registered){
		(void)irq_unregister_handler(bank->parent_irq,rk_gpio_irq_cascade,bank);
		bank->parent_registered=false;
	}
	if(bank->domain){
		(void)irq_domain_dispose_mappings(bank->domain);
		(void)irq_domain_remove(bank->domain);
		bank->domain=NULL;
	}
}

int rk_gpio_irq_setup(rk_gpio*bank){
	irq_data*parent_data;
	irq_domain*parent_domain;
	irq_type parent_type;
	unsigned irq;
	int r;
	if(unlikely(!bank||!bank->dev))return EINVAL;
	if((r=of_irq_get(&bank->dev->of,0,&irq,&parent_type))!=0)return r;
	if(!(parent_data=irq_get_data(irq))||!(parent_domain=parent_data->domain))return EPROBE_DEFER;
	bank->irqchip=(irq_chip){
		.name="rockchip-gpio",
		.data=bank,
		.enable=rk_gpio_irq_enable,
		.disable=rk_gpio_irq_disable,
		.eoi=rk_gpio_irq_eoi,
		.set_type=rk_gpio_irq_set_type,
	};
	bank->domain=irq_domain_create(
		"rockchip-gpio",of_node_get_fdt(&bank->dev->of),bank->dev->of.node,
		RK_GPIO_LINES,&bank->irqchip,&rk_gpio_irq_domain_ops,bank,parent_domain,0
	);
	if(!bank->domain)return errno?:ENOMEM;
	rk_gpio_write(bank,bank->regs->int_mask,UINT32_MAX);
	rk_gpio_write(bank,bank->regs->port_eoi,UINT32_MAX);
	rk_gpio_write(bank,bank->regs->int_en,UINT32_MAX);
	if((r=irq_domain_create_mappings(bank->domain,0,RK_GPIO_LINES))!=0)goto fail;
	if((r=irq_register(irq,rk_gpio_irq_cascade,bank,"rockchip-gpio"))!=0)goto fail;
	bank->parent_irq=irq;
	bank->parent_registered=true;
	if(parent_type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,parent_type);
	irq_enable(irq);
	return 0;
fail:
	rk_gpio_irq_release(bank);
	return r;
}
