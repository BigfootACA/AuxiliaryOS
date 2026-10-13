/* SPDX-License-Identifier: GPL-2.0-only */
#include"qcom-lpass-lpi.h"

static int lpi_probe(device*dev){
	lpi_pinctrl*p;
	const lpi_variant*variant;
	bool same_slew;
	int r;
	if(unlikely(!dev||!(p=dev->data)||!dev->of.match||!(variant=dev->of.match->data)||!dev->res||dev->res->length>SIZE_MAX))return ENODEV;
	same_slew=!!(variant->flags&LPI_FLAG_SLEW_RATE_SAME_REG);
	if(unlikely((same_slew&&dev->res->next)||(!same_slew&&(!dev->res->next||dev->res->next->next||dev->res->next->length>SIZE_MAX))))return ENODEV;
	memzero(p,sizeof(*p)),p->dev=dev,p->variant=variant;
	p->base=(uint8_t*)(uintptr_t)dev->res->base;
	p->size=(size_t)dev->res->length;
	if(same_slew)p->slew_base=p->base,p->slew_size=p->size;
	else{
		p->slew_base=(uint8_t*)(uintptr_t)dev->res->next->base;
		p->slew_size=(size_t)dev->res->next->length;
	}
	spinlock_init(&p->lock);
	if((r=lpi_validate(p))!=0)return r;
	if((r=lpi_get_clocks(p))!=0)goto fail;
	p->desc=(pinctrl_desc){
		.name=dev->id,
		.pins=variant->pins,
		.npins=variant->num_pins,
		.ops=&lpi_pinctrl_ops,
	};
	if(!(p->pctldev=pinctrl_register(&p->desc,dev,p))){
		r=errno?:ENOMEM;
		goto fail;
	}
	p->gpio=(gpio_chip){
		.label=dev->id,
		.dev=dev,
		.ops=&lpi_gpio_ops,
		.driver_data=p,
		.ngpio=variant->num_pins,
		.base=-1,
	};
	if((r=gpiochip_add(&p->gpio))!=0)goto fail;
	dev_info(
		dev,"LPASS LPI TLMM: %u pins, %u functions",
		variant->num_pins,variant->num_functions
	);
	return 0;
fail:
	lpi_release(p);
	return r;
}

static int lpi_remove(device*dev){
	lpi_pinctrl*p;
	int r;
	if(unlikely(!dev||!(p=dev->data)))return EINVAL;
	if(p->gpio.registered&&(r=gpiochip_remove(&p->gpio))!=0)return r;
	if(p->pctldev&&(r=pinctrl_unregister(p->pctldev))!=0)return r;
	p->pctldev=NULL;
	lpi_release(p);
	return 0;
}

static const of_match lpi_matches[]={
	{"qcom,milos-lpass-lpi-pinctrl",&qcom_lpass_lpi_milos_variant},
	{"qcom,sc7280-lpass-lpi-pinctrl",&sc7280_variant},
	{"qcom,sm8350-lpass-lpi-pinctrl",&sc7280_variant},
	{"qcom,sc8280xp-lpass-lpi-pinctrl",&sc8280xp_variant},
	{"qcom,sdm660-lpass-lpi-pinctrl",&qcom_lpass_lpi_sdm660_variant},
	{"qcom,sdm670-lpass-lpi-pinctrl",&qcom_lpass_lpi_sdm670_variant},
	{"qcom,sm4250-lpass-lpi-pinctrl",&qcom_lpass_lpi_sm4250_variant},
	{"qcom,sm6115-lpass-lpi-pinctrl",&qcom_lpass_lpi_sm6115_variant},
	{"qcom,sm8250-lpass-lpi-pinctrl",&qcom_lpass_lpi_sm8250_variant},
	{"qcom,sm8450-lpass-lpi-pinctrl",&qcom_lpass_lpi_sm8450_variant},
	{"qcom,sm8550-lpass-lpi-pinctrl",&qcom_lpass_lpi_sm8550_variant},
	{"qcom,sm8650-lpass-lpi-pinctrl",&qcom_lpass_lpi_sm8650_variant},
	{NULL,NULL},
};

static driver lpi_driver={
	.id="qcom-lpass-lpi-pinctrl",
	.name="Qualcomm LPASS LPI pinctrl/GPIO",
	.type=DRIVER_PINCTRL,
	.data_size=sizeof(lpi_pinctrl),
	.probe=lpi_probe,
	.remove=lpi_remove,
	.of=(of_match*)lpi_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(lpi_driver);
