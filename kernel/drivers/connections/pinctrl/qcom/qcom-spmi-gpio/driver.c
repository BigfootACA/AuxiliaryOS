/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-spmi-gpio.h"

static int pmic_gpio_parse_reserved_ranges(device*dev,unsigned npins,uint64_t*reserved){
	int cells=of_count_u32(&dev->of,"gpio-reserved-ranges"),r;
	uint32_t start,count;
	if(cells==-FDT_ERR_NOTFOUND)return 0;
	if(cells<0||cells%2)return EINVAL;
	for(int i=0;i<cells;i+=2){
		if((r=of_read_u32_index(&dev->of,"gpio-reserved-ranges",i,&start))!=0)return r;
		if((r=of_read_u32_index(&dev->of,"gpio-reserved-ranges",i+1,&count))!=0)return r;
		if(!count||start>=npins||count>npins-start)return ERANGE;
		for(uint32_t pin=start;pin<start+count;pin++)*reserved|=BIT(pin);
	}
	return 0;
}

static int pmic_gpio_parse_disallowed(device*dev,unsigned npins,uint64_t*reserved){
	int cells=of_count_u32(&dev->of,"qcom,gpios-disallowed"),r;
	uint32_t physical,pin;
	if(cells==-FDT_ERR_NOTFOUND)return 0;
	if(cells<=0)return EINVAL;
	for(int i=0;i<cells;i++){
		if((r=of_read_u32_index(&dev->of,"qcom,gpios-disallowed",i,&physical))!=0)return r;
		if(physical<PMIC_GPIO_PHYSICAL_OFFSET||physical>npins)return ERANGE;
		pin=physical-PMIC_GPIO_PHYSICAL_OFFSET;
		if(*reserved&BIT(pin))return EINVAL;
		*reserved|=BIT(pin);
	}
	return 0;
}

int pmic_gpio_parse_layout(device*dev,unsigned*npins,uint64_t*reserved){
	uintptr_t match_count;
	uint32_t size;
	int r;
	if(unlikely(!dev||!npins||!reserved||!dev->of.match))return EINVAL;
	match_count=(uintptr_t)dev->of.match->data;
	if(match_count)*npins=(unsigned)match_count;
	else{
		if(!of_is_compatible(&dev->of,"qcom,spmi-gpio"))return EINVAL;
		if(of_read_u32_index(&dev->of,"reg",1,&size)!=0)return EINVAL;
		if(!size||size%PMIC_GPIO_ADDRESS_RANGE)return EINVAL;
		*npins=size/PMIC_GPIO_ADDRESS_RANGE;
	}
	if(!*npins||*npins>PMIC_GPIO_MAX_PINS)return ERANGE;
	*reserved=0;
	if((r=pmic_gpio_parse_reserved_ranges(dev,*npins,reserved))!=0)return r;
	return pmic_gpio_parse_disallowed(dev,*npins,reserved);
}

static const of_match pmic_gpio_matches[]={
	{"qcom,pm2250-gpio",(void*)(uintptr_t)10},
	{"qcom,pm660-gpio",(void*)(uintptr_t)13},
	{"qcom,pm660l-gpio",(void*)(uintptr_t)12},
	{"qcom,pm6125-gpio",(void*)(uintptr_t)9},
	{"qcom,pm6150-gpio",(void*)(uintptr_t)10},
	{"qcom,pm6150l-gpio",(void*)(uintptr_t)12},
	{"qcom,pm6350-gpio",(void*)(uintptr_t)9},
	{"qcom,pm6450-gpio",(void*)(uintptr_t)9},
	{"qcom,pm7250b-gpio",(void*)(uintptr_t)12},
	{"qcom,pm7325-gpio",(void*)(uintptr_t)10},
	{"qcom,pm7550-gpio",(void*)(uintptr_t)12},
	{"qcom,pm7550ba-gpio",(void*)(uintptr_t)8},
	{"qcom,pm8005-gpio",(void*)(uintptr_t)4},
	{"qcom,pm8019-gpio",(void*)(uintptr_t)6},
	{"qcom,pm8010-gpio",(void*)(uintptr_t)2},
	{"qcom,pm8150-gpio",(void*)(uintptr_t)10},
	{"qcom,pmc8180-gpio",(void*)(uintptr_t)10},
	{"qcom,pm8150b-gpio",(void*)(uintptr_t)12},
	{"qcom,pm8150l-gpio",(void*)(uintptr_t)12},
	{"qcom,pmc8180c-gpio",(void*)(uintptr_t)12},
	{"qcom,pm8226-gpio",(void*)(uintptr_t)8},
	{"qcom,pm8350-gpio",(void*)(uintptr_t)10},
	{"qcom,pm8350b-gpio",(void*)(uintptr_t)8},
	{"qcom,pm8350c-gpio",(void*)(uintptr_t)9},
	{"qcom,pm8450-gpio",(void*)(uintptr_t)4},
	{"qcom,pm8550-gpio",(void*)(uintptr_t)12},
	{"qcom,pm8550b-gpio",(void*)(uintptr_t)12},
	{"qcom,pm8550ve-gpio",(void*)(uintptr_t)8},
	{"qcom,pm8550vs-gpio",(void*)(uintptr_t)6},
	{"qcom,pm8916-gpio",(void*)(uintptr_t)4},
	{"qcom,pm8937-gpio",(void*)(uintptr_t)8},
	{"qcom,pm8941-gpio",(void*)(uintptr_t)36},
	{"qcom,pm8950-gpio",(void*)(uintptr_t)8},
	{"qcom,pm8953-gpio",(void*)(uintptr_t)8},
	{"qcom,pm8994-gpio",(void*)(uintptr_t)22},
	{"qcom,pm8998-gpio",(void*)(uintptr_t)26},
	{"qcom,pma8084-gpio",(void*)(uintptr_t)22},
	{"qcom,pmc8380-gpio",(void*)(uintptr_t)10},
	{"qcom,pmcx0102-gpio",(void*)(uintptr_t)14},
	{"qcom,pmd8028-gpio",(void*)(uintptr_t)4},
	{"qcom,pmd802x-gpio",(void*)(uintptr_t)4},
	{"qcom,pmg1110-gpio",(void*)(uintptr_t)4},
	{"qcom,pmh0101-gpio",(void*)(uintptr_t)18},
	{"qcom,pmh0104-gpio",(void*)(uintptr_t)8},
	{"qcom,pmh0110-gpio",(void*)(uintptr_t)14},
	{"qcom,pmi632-gpio",(void*)(uintptr_t)8},
	{"qcom,pmi8950-gpio",(void*)(uintptr_t)2},
	{"qcom,pmi8994-gpio",(void*)(uintptr_t)10},
	{"qcom,pmi8998-gpio",(void*)(uintptr_t)14},
	{"qcom,pmih0108-gpio",(void*)(uintptr_t)18},
	{"qcom,pmih010x-gpio",(void*)(uintptr_t)18},
	{"qcom,pmiv0104-gpio",(void*)(uintptr_t)10},
	{"qcom,pmk8350-gpio",(void*)(uintptr_t)4},
	{"qcom,pmk8550-gpio",(void*)(uintptr_t)6},
	{"qcom,pmk8850-gpio",(void*)(uintptr_t)8},
	{"qcom,pmm8155au-gpio",(void*)(uintptr_t)10},
	{"qcom,pmm8654au-gpio",(void*)(uintptr_t)12},
	{"qcom,pmp8074-gpio",(void*)(uintptr_t)12},
	{"qcom,pmr735a-gpio",(void*)(uintptr_t)4},
	{"qcom,pmr735b-gpio",(void*)(uintptr_t)4},
	{"qcom,pmr735d-gpio",(void*)(uintptr_t)2},
	{"qcom,pms405-gpio",(void*)(uintptr_t)12},
	{"qcom,pmx55-gpio",(void*)(uintptr_t)11},
	{"qcom,pmx65-gpio",(void*)(uintptr_t)16},
	{"qcom,pmx75-gpio",(void*)(uintptr_t)16},
	{"qcom,pmxr2230-gpio",(void*)(uintptr_t)12},
	{"qcom,spmi-gpio",NULL},
	{NULL,NULL},
};

static driver pmic_gpio_driver={
	.id="qcom-spmi-gpio",
	.name="Qualcomm SPMI PMIC GPIO/pinctrl",
	.type=DRIVER_PINCTRL,
	.data_size=sizeof(pmic_gpio_state),
	.probe=pmic_gpio_probe,
	.of=(of_match*)pmic_gpio_matches,
};

REGISTER_DRIVER(pmic_gpio_driver);
