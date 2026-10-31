/* SPDX-License-Identifier: GPL-2.0-only */
#include"sunxi-pinctrl.h"

static int sunxi_irq_init(struct sunxi_pinctrl_data*d){
	irq_domain*parent_domain=NULL;
	irq_type parent_type[SUNXI_MAX_IRQ_BANKS];
	int r;
	if(!d||!d->soc)return EINVAL;
	if(!d->soc->irq_banks)return 0;
	for(unsigned bank=0;bank<d->soc->irq_banks;bank++){
		irq_data*parent_data;
		unsigned irq;
		if((r=of_irq_get(&d->dev->of,(int)bank,&irq,&parent_type[bank]))!=0)
			return r;
		if(!(parent_data=irq_get_data(irq))||!parent_data->domain)
			return EPROBE_DEFER;
		if(parent_domain&&parent_domain!=parent_data->domain)return EINVAL;
		parent_domain=parent_data->domain;
		d->irq_parent[bank]=(sunxi_irq_parent){
			.controller=d,
			.bank=bank,
			.irq=irq,
		};
	}
	d->irqchip=(irq_chip){
		.name="sunxi-gpio",
		.data=d,
		.enable=sunxi_irq_enable,
		.disable=sunxi_irq_disable,
		.eoi=sunxi_irq_eoi,
		.set_type=sunxi_irq_set_type,
	};
	d->domain=irq_domain_create(
		"sunxi-gpio",of_node_get_fdt(&d->dev->of),d->dev->of.node,
		(uint64_t)d->soc->irq_banks*SUNXI_IRQS_PER_BANK,&d->irqchip,&sunxi_irq_domain_ops,d,parent_domain,0
	);
	if(!d->domain)return errno?:ENOMEM;
	for(unsigned bank=0;bank<d->soc->irq_banks;bank++){
		sunxi_write(d,sunxi_irq_ctrl_reg(d,bank),0);
		sunxi_write(d,sunxi_irq_status_reg(d,bank),UINT32_MAX);
		if((r=irq_register(d->irq_parent[bank].irq,sunxi_irq_cascade,&d->irq_parent[bank],"sunxi-gpio"))!=0)goto fail;
		d->irq_parent[bank].registered=true;
		if(parent_type[bank]!=IRQ_TYPE_NONE&&(r=irq_set_type(d->irq_parent[bank].irq,parent_type[bank]))!=0)goto fail;
		irq_enable(d->irq_parent[bank].irq);
	}
	return 0;
fail:
	(void)sunxi_irq_release(d);
	return r;
}

static int sunxi_probe(device*dev){
	struct sunxi_pinctrl_data*d;
	const sunxi_soc_data*soc;
	unsigned i,limit;
	int r;
	if(!dev||!dev->data||!dev->res||!dev->res->length)return EINVAL;
	d=dev->data;
	soc=dev->of.match?(const sunxi_soc_data*)dev->of.match->data:NULL;
	if(soc&&soc->prepare&&(r=soc->prepare((sunxi_soc_data*)soc)))return r;
	if(!soc||!soc->banks||soc->banks>SUNXI_MAX_BANKS)return EINVAL;
	if(dev->res->length<(uint64_t)soc->banks*SUNXI_BANK_SIZE)return EINVAL;
	memzero(d,sizeof(*d));
	d->dev=dev;
	d->base=dev->res->base;
	d->soc=soc;
	d->banks=soc->banks;
	spinlock_init(&d->lock);
	mutex_init(&d->supply_lock,"sunxi-pinctrl-supply");
	if((r=sunxi_supply_scan(d))!=0)return r;
	if((r=sunxi_soc_validate(d,dev->res->length))!=0)return r;
	/* Keep the APB gate enabled for GPIO consumers and pinctrl state changes. */
	d->clock=clk_get(dev,"apb");
	if(!d->clock)return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(d->clock))!=0){
		clk_put(d->clock);
		d->clock=NULL;
		return r;
	}
	if((r=sunxi_setup_debounce(d))!=0)goto fail_clock;
	limit=d->banks*32;
	for(i=0;i<limit;i++){
		unsigned bank=i/32,pin=i%32;
		snprintf(d->pin_names[i],sizeof(d->pin_names[i]),"P%c%u",(char)('A'+soc->base_bank+bank),pin);
		d->pins[i]=(pinctrl_pin_desc){.number=i,.name=d->pin_names[i]};
	}
	d->chip=(gpio_chip){
		.label=dev->id,
		.dev=dev,
		.ops=&sunxi_gpio_ops,
		.driver_data=d,
		.ngpio=limit,
		.base=-1,
	};
	if((r=gpiochip_add(&d->chip))!=0)goto fail_clock;
	if((r=sunxi_parse_groups(d,dev))!=0)goto fail_gpio;
	d->desc=(pinctrl_desc){.name=dev->id,.pins=d->pins,.npins=limit,.ops=&sunxi_pinctrl_ops};
	if(!(d->pctldev=pinctrl_register(&d->desc,dev,d))){
		r=errno?:EIO;
		goto fail_gpio;
	}
	if((r=sunxi_irq_init(d))!=0)goto fail_pinctrl;
	return 0;
fail_pinctrl:
	(void)pinctrl_unregister(d->pctldev);
	d->pctldev=NULL;
fail_gpio:
	if(d->chip.registered)(void)gpiochip_remove(&d->chip);
fail_clock:
	(void)sunxi_supply_release(d);
	clk_disable_unprepare(d->clock);
	clk_put(d->clock);
	d->clock=NULL;
	return r;
}

static int sunxi_remove(device*dev){
	struct sunxi_pinctrl_data*d=dev?dev->data:NULL;
	int r;
	if(!d)return EINVAL;
	if((r=sunxi_irq_release(d))!=0)return r;
	if(d->pctldev&&(r=pinctrl_unregister(d->pctldev))!=0)return r;
	d->pctldev=NULL;
	if(d->chip.registered&&(r=gpiochip_remove(&d->chip))!=0)return r;
	if((r=sunxi_supply_release(d))!=0)return r;
	if(d->clock){
		clk_disable_unprepare(d->clock);
		clk_put(d->clock);
	}
	d->clock=NULL;
	return 0;
}

static of_match sunxi_pinctrl_of_match[]={
	{"allwinner,sun8i-h3-pinctrl",&sun8i_h3_data},
	{"allwinner,sun8i-h3-r-pinctrl",&sun8i_h3_r_data},
	{"allwinner,sun50i-h616-pinctrl",&sun50i_h616_data},
	{"allwinner,sun50i-h616-r-pinctrl",&sun50i_h616_r_data},
	{"allwinner,suniv-f1c100s-pinctrl",&suniv_f1c100s_data},
	{NULL,NULL},
};

static driver sunxi_pinctrl_driver={
	.id="sunxi-pinctrl",
	.name="Allwinner sunxi GPIO and pin controller",
	.type=DRIVER_PINCTRL,
	.data_size=sizeof(struct sunxi_pinctrl_data),
	.probe=sunxi_probe,
	.remove=sunxi_remove,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
	.of=sunxi_pinctrl_of_match,
};

REGISTER_DRIVER(sunxi_pinctrl_driver);
