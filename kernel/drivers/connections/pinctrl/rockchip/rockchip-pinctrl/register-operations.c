#include"rockchip-pinctrl.h"

static const int rk_drive_strengths[5][8]={
	{2,4,8,12,-1,-1,-1,-1},
	{3,6,9,12,-1,-1,-1,-1},
	{5,10,15,20,-1,-1,-1,-1},
	{4,6,8,10,12,14,16,18},
	{4,7,10,13,16,19,22,26},
};

static const enum rk_pull_config rk_pull_values[PULL_TYPE_MAX][4]={
	{RK_PULL_DISABLE,RK_PULL_UP,RK_PULL_DOWN,RK_PULL_BUS_HOLD},
	{RK_PULL_DISABLE,RK_PULL_DOWN,RK_PULL_DISABLE,RK_PULL_UP},
};

struct rockchip_pin_bank*rk_bank_by_num(struct rockchip_pinctrl*info,unsigned number){
	unsigned i;
	if(!info||!info->ctrl)return NULL;
	for(i=0;i<info->ctrl->nr_banks;i++)
		if(info->ctrl->pin_banks[i].bank_num==number)
			return &info->ctrl->pin_banks[i];
	return NULL;
}

struct rockchip_pin_bank*rk_bank_by_pin(struct rockchip_pinctrl*info,unsigned pin){
	unsigned i;
	if(!info||!info->ctrl||pin>=info->ctrl->nr_pins)return NULL;
	for(i=0;i<info->ctrl->nr_banks;i++){
		struct rockchip_pin_bank*bank=&info->ctrl->pin_banks[i];
		if(pin>=bank->pin_base&&pin<bank->pin_base+bank->nr_pins)return bank;
	}
	return NULL;
}

static int rk_hiword_update(regmap*map,uint32_t reg,unsigned bit,unsigned width,uint32_t value){
	uint32_t field,mask,data;
	if(!map)return ENODEV;
	if(!width||width>16||bit>15||bit+width>16)return EINVAL;
	field=width==16?UINT16_MAX:(BIT(width)-1U);
	if(value>field)return EINVAL;
	mask=field<<bit;
	data=(mask<<16)|((value<<bit)&mask);
	return regmap_update_bits(map,reg,mask|(mask<<16),data);
}

int rk_validate_mux(struct rockchip_pin_bank*bank,unsigned pin,unsigned mux){
	struct rockchip_pin_ctrl*ctrl;
	unsigned group,mask,type,i;
	if(!bank||pin>=bank->nr_pins)return EINVAL;
	group=pin/8;
	if(group>=ARRAY_SIZE(bank->iomux))return EINVAL;
	type=(unsigned)bank->iomux[group].type;
	if(type&IOMUX_UNROUTED)return EINVAL;
	if((type&IOMUX_GPIO_ONLY)&&mux!=0)return ENOTSUP;
	mask=type&IOMUX_WIDTH_4BIT?0xf:
		type&IOMUX_WIDTH_3BIT?0x7:0x3;
	ctrl=bank->drvdata?bank->drvdata->ctrl:NULL;
	if(ctrl&&(bank->recalced_mask&BIT(pin)))
		for(i=0;i<ctrl->niomux_recalced;i++)
			if(ctrl->iomux_recalced[i].num==bank->bank_num&&ctrl->iomux_recalced[i].pin==pin){
				mask=ctrl->iomux_recalced[i].mask;
				break;
			}
	return mux<=mask?0:EINVAL;
}

static int rk_find_mux_route(struct rockchip_pin_bank*bank,unsigned pin,unsigned mux,struct rockchip_mux_route_data**result){
	struct rockchip_pin_ctrl*ctrl;
	unsigned i;
	if(!bank||!result||!(ctrl=bank->drvdata->ctrl))return EINVAL;
	for(i=0;i<ctrl->niomux_routes;i++){
		struct rockchip_mux_route_data*route=&ctrl->iomux_routes[i];
		if(route->bank_num==bank->bank_num&&route->pin==pin&&route->func==mux){
			*result=route;
			return 0;
		}
	}
	return ENOENT;
}

static void rk_get_recalced_mux(struct rockchip_pin_bank*bank,int pin,int*reg,uint8_t*bit,int*mask){
	struct rockchip_pin_ctrl*ctrl=bank->drvdata->ctrl;
	struct rockchip_mux_recalced_data*data;
	int i;
	for(i=0;i<(int)ctrl->niomux_recalced;i++){
		data=&ctrl->iomux_recalced[i];
		if(data->num==bank->bank_num&&data->pin==pin)break;
	}
	if(i>=(int)ctrl->niomux_recalced)return;
	*reg=data->reg;
	*mask=data->mask;
	*bit=data->bit;
}

int rk_set_mux(struct rockchip_pin_bank*bank,unsigned pin,unsigned mux){
	struct rockchip_pinctrl*info;
	struct rockchip_pin_ctrl*ctrl;
	struct rockchip_mux_route_data*route;
	regmap*map,*route_map;
	unsigned group,type,bit,mask;
	uint32_t reg;
	int r,calc_mask;
	if((r=rk_validate_mux(bank,pin,mux))!=0)return r;
	info=bank->drvdata,ctrl=info->ctrl,group=pin/8;
	type=(unsigned)bank->iomux[group].type;
	if(type&IOMUX_GPIO_ONLY)return 0;
	if(type&IOMUX_SOURCE_PMU)map=info->regmap_pmu;
	else if(type&IOMUX_L_SOURCE_PMU)
		map=pin%8<4?info->regmap_pmu:info->regmap_base;
	else map=info->regmap_base;
	if(ctrl->type==RV1103B&&bank->bank_num==2&&pin>=12)return 0;
	if(ctrl->type==RK3506){
		if(bank->bank_num==1)map=info->regmap_ioc1;
		else if(bank->bank_num==4)return 0;
	}
	if(!map)return ENODEV;
	reg=(uint32_t)bank->iomux[group].offset;
	if(type&IOMUX_WIDTH_4BIT){
		if(pin%8>=4)reg+=4;
		bit=(pin%4)*4,mask=0xf;
	}else if(type&IOMUX_WIDTH_3BIT){
		if(pin%8>=5)reg+=4;
		bit=(pin%5)*3,mask=0x7;
	}else bit=(pin%8)*2,mask=0x3;
	if(bank->recalced_mask&BIT(pin)){
		int calc_reg=(int)reg;
		uint8_t calc_bit=(uint8_t)bit;
		calc_mask=(int)mask;
		rk_get_recalced_mux(bank,(int)pin,&calc_reg,&calc_bit,&calc_mask);
		if(calc_reg<0||calc_mask<=0)return EINVAL;
		reg=(uint32_t)calc_reg,bit=calc_bit,mask=(unsigned)calc_mask;
		if(mux>mask)return EINVAL;
	}
	if(ctrl->type==RK3576&&bank->bank_num==0&&pin>=RK_PB4&&pin<=RK_PB7)
		reg+=0x1ff4;
	if(ctrl->type==RK3588){
		if(bank->bank_num==0&&pin>=RK_PB4){
			uint32_t pmu_reg=reg+0x4000-0xc;
			if(mux<8)return rk_hiword_update(map,pmu_reg,bit,4,mux);
			if((r=rk_hiword_update(map,pmu_reg,bit,4,8))!=0)return r;
			return rk_hiword_update(info->regmap_base,reg+0x8000,bit,4,mux);
		}
		if(bank->bank_num>0)reg+=0x8000;
	}
	if((bank->route_mask&BIT(pin))&&rk_find_mux_route(bank,pin,mux,&route)==0){
		route_map=map;
		if(route->route_location==ROCKCHIP_ROUTE_PMU)route_map=info->regmap_pmu;
		else if(route->route_location==ROCKCHIP_ROUTE_GRF)
			route_map=info->regmap_base;
		if(!route_map)return ENODEV;
		if((r=regmap_write(route_map,route->route_offset,route->route_val))!=0)
			return r;
	}
	return rk_hiword_update(map,reg,bit,mask==0xf?4:mask==0x7?3:2,mux);
}

bool rk_pull_supported(struct rockchip_pin_ctrl*ctrl,enum rk_pull_config pull){
	if(!ctrl)return false;
	if(ctrl->type==RK2928||ctrl->type==RK3128)
		return pull==RK_PULL_DISABLE||pull==RK_PULL_PIN_DEFAULT;
	if(ctrl->type==RK3066B)return pull==RK_PULL_DISABLE;
	return ctrl->pull_calc_reg&&pull!=RK_PULL_PIN_DEFAULT;
}

int rk_set_pull(struct rockchip_pin_bank*bank,unsigned pin,enum rk_pull_config pull){
	struct rockchip_pinctrl*info;
	struct rockchip_pin_ctrl*ctrl;
	regmap*map=NULL;
	uint8_t bit=0;
	uint32_t data;
	int reg=0,r,encoded=-1;
	unsigned i,type;
	if(!bank||pin>=bank->nr_pins)return EINVAL;
	info=bank->drvdata,ctrl=info->ctrl;
	if(!rk_pull_supported(ctrl,pull))return ENOTSUP;
	if(ctrl->type==RK3066B)return 0;
	if(!ctrl->pull_calc_reg)return ENOTSUP;
	if((r=ctrl->pull_calc_reg(bank,(int)pin,&map,&reg,&bit))!=0)return r;
	if(!map||reg<0)return ENODEV;
	if(ctrl->type==RK2928||ctrl->type==RK3128){
		data=BIT(bit+16);
		if(pull==RK_PULL_DISABLE)data|=BIT(bit);
		return regmap_write(map,(uint32_t)reg,data);
	}
	type=(unsigned)bank->pull_type[pin/8];
	if(type>=PULL_TYPE_MAX)return EINVAL;
	if(ctrl->type==RV1103B&&bank->bank_num==2&&pin>=12)type=1;
	for(i=0;i<ARRAY_SIZE(rk_pull_values[type]);i++)if(rk_pull_values[type][i]==pull){
		encoded=(int)i;
		break;
	}
	if(encoded<0)return ENOTSUP;
	if(ctrl->type==RK3568&&bank->bank_num==0&&pin>=27&&pin<=30&&encoded==1)encoded=3;
	return rk_hiword_update(map,(uint32_t)reg,bit,2,(uint32_t)encoded);
}

bool rk_drive_argument_valid(struct rockchip_pin_bank*bank,unsigned pin,uint32_t strength){
	enum rockchip_pinctrl_type type=bank->drvdata->ctrl->type;
	int drv_type=bank->drv[pin/8].drv_type;
	unsigned i;
	if(type==RK3588||type==RV1126)return strength<=15;
	if(type==RK3576)return strength<=15;
	if(type==RV1103B||type==RK3506||type==RK3528||type==RK3562||type==RK3568)return strength<=15;
	if(drv_type<0||drv_type>=5)return false;
	for(i=0;i<ARRAY_SIZE(rk_drive_strengths[drv_type]);i++)
		if(rk_drive_strengths[drv_type][i]==(int)strength)return true;
	return false;
}

int rk_set_drive(struct rockchip_pin_bank*bank,unsigned pin,uint32_t strength){
	struct rockchip_pinctrl*info;
	struct rockchip_pin_ctrl*ctrl;
	regmap*map=NULL;
	uint8_t bit=0;
	uint32_t value;
	int reg=0,r,encoded=-1,drv_type;
	unsigned i,width;
	if(!bank||pin>=bank->nr_pins)return EINVAL;
	info=bank->drvdata,ctrl=info->ctrl;
	if(!ctrl->drv_calc_reg)return ENOTSUP;
	if(!rk_drive_argument_valid(bank,pin,strength))return EINVAL;
	if((r=ctrl->drv_calc_reg(bank,(int)pin,&map,&reg,&bit))!=0)return r;
	if(!map||reg<0)return ENODEV;
	drv_type=bank->drv[pin/8].drv_type;
	if(ctrl->type==RK3588)width=4,encoded=(int)strength;
	else if(ctrl->type==RV1126)width=4,encoded=(int)strength;
	else if(ctrl->type==RK3576){
		width=4;
		encoded=(int)(((strength&BIT(2))>>2)|
			((strength&BIT(0))<<2)|(strength&BIT(1)));
	}else if(ctrl->type==RV1103B||ctrl->type==RK3506||ctrl->type==RK3528||ctrl->type==RK3562||ctrl->type==RK3568){
		width=8;
		encoded=strength>=7?0xff:(int)(BIT(strength+1)-1U);
	}else{
		if(drv_type<0||drv_type>=5)return ENOTSUP;
		for(i=0;i<ARRAY_SIZE(rk_drive_strengths[drv_type]);i++)if(rk_drive_strengths[drv_type][i]==(int)strength){
			encoded=(int)i;
			break;
		}
		if(encoded<0)return EINVAL;
		width=drv_type==DRV_TYPE_IO_1V8_3V0_AUTO||
			drv_type==DRV_TYPE_IO_3V3_ONLY?3:2;
	}
	if(ctrl->type==RK3506&&((bank->bank_num==0&&pin==24)||
	bank->bank_num==4))width=2,encoded=(int)strength;
	if(ctrl->type==RV1103B&&bank->bank_num==2&&pin>=12)
		width=2,encoded=(int)strength;
	if(width==3&&bit==15){
		if((r=rk_hiword_update(map,(uint32_t)reg,15,1,(uint32_t)encoded&1U))!=0)return r;
		return rk_hiword_update(map,(uint32_t)reg+4,0,2,((uint32_t)encoded>>1)&3U);
	}
	if(width==3&&bit>=18)reg+=4,bit-=16;
	value=(uint32_t)encoded&(uint32_t)(BIT(width)-1U);
	return rk_hiword_update(map,(uint32_t)reg,bit,width,value);
}

int rk_set_schmitt(struct rockchip_pin_bank*bank,unsigned pin,bool enable){
	struct rockchip_pinctrl*info;
	struct rockchip_pin_ctrl*ctrl;
	regmap*map=NULL;
	uint8_t bit=0;
	unsigned width=1;
	uint32_t value=enable?1U:0U;
	int reg=0,r;
	if(!bank||pin>=bank->nr_pins)return EINVAL;
	info=bank->drvdata,ctrl=info->ctrl;
	if(!ctrl->schmitt_calc_reg)return ENOTSUP;
	if((r=ctrl->schmitt_calc_reg(bank,(int)pin,&map,&reg,&bit))!=0)return r;
	if(!map||reg<0)return ENODEV;
	if(ctrl->type==RK3562||ctrl->type==RK3568)
		width=2,value=enable?2U:1U;
	if(ctrl->type==RK3506&&((bank->bank_num==0&&pin==24)||
	bank->bank_num==4))width=2,value=enable?3U:0U;
	if(ctrl->type==RV1103B&&bank->bank_num==2&&pin>=12)
		width=2,value=enable?3U:0U;
	return rk_hiword_update(map,(uint32_t)reg,bit,width,value);
}
