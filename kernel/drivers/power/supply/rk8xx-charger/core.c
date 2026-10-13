#define TAG "rk8xx-charger"
#include "rk8xx-charger.h"

#define RK817_GG_ADC_CONFIG0 0x50
#define RK817_GG_GG_CON 0x56
#define RK817_GG_RELAX_THRE_H 0x58
#define RK817_GG_OCV_THRE_VOL 0x62
#define RK817_GG_Q_PRES_H3 0x74
#define RK817_GG_BAT_VOL_H 0x78
#define RK817_GG_BAT_CUR_H 0x7a
#define RK817_GG_USB_VOL_H 0x7e
#define RK817_GG_Q_MAX_H3 0x82
#define RK817_GG_SLEEP_CUR_H 0x8f
#define RK817_GG_CAL_OFFSET_H 0x91
#define RK817_GG_VCALIB0_H 0x93
#define RK817_GG_VCALIB1_H 0x95
#define RK817_GG_IOFFSET_H 0x97
#define RK817_GG_DATA3 0xa0
#define RK817_CHRG_OUT 0xe4
#define RK817_CHRG_IN 0xe5
#define RK817_CHRG_TERM 0xe6
#define RK817_CHRG_STS 0xeb
#define RK817_SYS_STS 0xf0
#define RK817_CHRG_VOL_MASK 0x70
#define RK817_CHRG_CUR_MASK 0x07
#define RK817_CHRG_EN BIT(6)
#define RK817_BAT_PRESENT BIT(7)
#define RK817_PLUGGED BIT(6)
#define RK817_USB_VLIM_EN BIT(7)
#define RK817_USB_VLIM_MASK 0x70
#define RK817_USB_ILIM_EN BIT(3)
#define RK817_USB_ILIM_MASK 0x07

static const int rk817_charge_currents[]={
	1000000,1500000,2000000,2500000,2750000,3000000,3500000,500000,
};
static const int rk817_input_currents[]={
	80000,450000,850000,1500000,1750000,2000000,2500000,3000000,
};

static uint16_t rk817_be16(const uint8_t*data){
	return (uint16_t)((uint16_t)data[0]<<8)|data[1];
}

static uint32_t rk817_be32(const uint8_t*data){
	return ((uint32_t)data[0]<<24)|((uint32_t)data[1]<<16)|
		((uint32_t)data[2]<<8)|data[3];
}

static uint32_t rk817_le24(const uint8_t*data){
	return (uint32_t)data[0]|((uint32_t)data[1]<<8)|((uint32_t)data[2]<<16);
}

static void rk817_put_le24(uint32_t value,uint8_t*data){
	data[0]=(uint8_t)value;
	data[1]=(uint8_t)(value>>8);
	data[2]=(uint8_t)(value>>16);
}

static void rk817_put_be32(uint32_t value,uint8_t*data){
	data[0]=(uint8_t)(value>>24);
	data[1]=(uint8_t)(value>>16);
	data[2]=(uint8_t)(value>>8);
	data[3]=(uint8_t)value;
}

static int rk817_store_fcc(rk817_charger*charger,int fcc_mah){
	uint8_t nvram[3];
	if(unlikely(!charger||fcc_mah<0||fcc_mah>0xffffff))return EINVAL;
	rk817_put_le24((uint32_t)fcc_mah,nvram);
	return rk8xx_bulk_write(charger->pmic,RK817_GG_DATA3,nvram,sizeof(nvram));
}

static int rk817_read16(rk817_charger*charger,uint16_t reg,uint16_t*value){
	uint8_t data[2];
	int r;
	if((r=rk8xx_bulk_read(charger->pmic,reg,data,sizeof(data)))!=0)return r;
	*value=rk817_be16(data);
	return 0;
}

static int rk817_read32(rk817_charger*charger,uint16_t reg,uint32_t*value){
	uint8_t data[4];
	int r;
	if((r=rk8xx_bulk_read(charger->pmic,reg,data,sizeof(data)))!=0)return r;
	*value=rk817_be32(data);
	return 0;
}

static int rk817_current_selector(int ua){
	int best=-1;
	for(unsigned i=0;i<ARRAY_SIZE(rk817_charge_currents);i++)
		if(rk817_charge_currents[i]<=ua&&(best<0||rk817_charge_currents[i]>rk817_charge_currents[best]))best=(int)i;
	return best;
}

static int rk817_input_current_selector(int ua){
	int best=-1;
	for(unsigned i=0;i<ARRAY_SIZE(rk817_input_currents);i++)
		if(rk817_input_currents[i]<=ua&&(best<0||rk817_input_currents[i]>rk817_input_currents[best]))best=(int)i;
	return best;
}

static int rk817_set_max_charge_current(rk817_charger*charger,int ua){
	int selector=rk817_current_selector(ua);
	if(selector<0)return EINVAL;
	return rk8xx_update_bits(charger->pmic,RK817_CHRG_OUT,RK817_CHRG_CUR_MASK,(uint8_t)selector);
}

static int rk817_set_max_charge_voltage(rk817_charger*charger,int uv){
	int selector;
	if(uv<4100000)return EINVAL;
	if(uv>4450000)uv=4450000;
	selector=(uv-4100000)/50000;
	return rk8xx_update_bits(charger->pmic,RK817_CHRG_OUT,RK817_CHRG_VOL_MASK,(uint8_t)(selector<<4));
}

int rk817_set_input_current(rk817_charger*charger,int ua){
	int selector=rk817_input_current_selector(ua);
	int r;
	if(selector<0)return EINVAL;
	if((r=rk8xx_update_bits(charger->pmic,RK817_CHRG_IN,RK817_USB_ILIM_MASK,(uint8_t)selector)))return r;
	return rk8xx_update_bits(charger->pmic,RK817_CHRG_IN,RK817_USB_ILIM_EN,RK817_USB_ILIM_EN);
}

int rk817_set_input_voltage(rk817_charger*charger,int uv){
	int selector,r;
	if(uv<4000000)return EINVAL;
	if(uv>4700000)uv=4700000;
	selector=(uv-4000000)/100000;
	if((r=rk8xx_update_bits(charger->pmic,RK817_CHRG_IN,RK817_USB_VLIM_MASK,(uint8_t)(selector<<4))))return r;
	return rk8xx_update_bits(charger->pmic,RK817_CHRG_IN,RK817_USB_VLIM_EN,RK817_USB_VLIM_EN);
}

static int rk817_calibrate_voltage(rk817_charger*charger){
	uint16_t low,high;
	int r;
	if((r=rk817_read16(charger,RK817_GG_VCALIB0_H,&low))||(r=rk817_read16(charger,RK817_GG_VCALIB1_H,&high)))return r;
	charger->voltage_k=(uint32_t)(1725000U/(high!=low?high-low:1));
	charger->voltage_b=4025-(int32_t)(charger->voltage_k*high/1000);
	return 0;
}

static int rk817_read_voltage(rk817_charger*charger,uint16_t reg,int*uv){
	uint16_t raw;
	int64_t value;
	int r;
	if((r=rk817_read16(charger,reg,&raw))!=0)return r;
	value=(int64_t)charger->voltage_k*raw+(int64_t)charger->voltage_b*1000;
	if(reg==RK817_GG_USB_VOL_H)value=value*60/46;
	if(value<0)value=0;
	*uv=value>INT_MAX?INT_MAX:(int)value;
	return 0;
}

static int rk817_read_charge(rk817_charger*charger,int*uah){
	uint32_t raw;
	uint64_t charge;
	int r;
	if((r=rk817_read32(charger,RK817_GG_Q_PRES_H3,&raw))!=0)return r;
	charge=(uint64_t)raw*172U/(unsigned)charger->res_div/3600U;
	if(charge>(uint64_t)charger->fcc_mah*1000U)
		charge=(uint64_t)charger->fcc_mah*1000U;
	*uah=charge>INT_MAX?INT_MAX:(int)charge;
	return 0;
}

int rk817_battery_get(power_supply*psy,enum power_supply_property property,union power_supply_propval*value){
	rk817_charger*charger=power_supply_get_drvdata(psy);
	uint16_t current;
	uint8_t status,out;
	int charge,r;
	if(unlikely(!charger||!value))return EINVAL;
	switch(property){
		case POWER_SUPPLY_PROP_PRESENT:
			if((r=rk8xx_read(charger->pmic,RK817_CHRG_STS,&status))==0)
				value->intval=!!(status&RK817_BAT_PRESENT);
			return r;
		case POWER_SUPPLY_PROP_STATUS:
		case POWER_SUPPLY_PROP_CHARGE_TYPE:
		case POWER_SUPPLY_PROP_HEALTH:
			if((r=rk8xx_read(charger->pmic,RK817_CHRG_STS,&status))!=0)return r;
			status=(status>>4)&7;
			if(property==POWER_SUPPLY_PROP_STATUS){
				if((r=rk817_read16(charger,RK817_GG_BAT_CUR_H,&current))!=0)
					return r;
				if((int16_t)current<0)
					value->intval=POWER_SUPPLY_STATUS_DISCHARGING;
				else if(status==4)value->intval=POWER_SUPPLY_STATUS_FULL;
				else if(status>=1&&status<=3)value->intval=POWER_SUPPLY_STATUS_CHARGING;
				else if(status==0)value->intval=POWER_SUPPLY_STATUS_NOT_CHARGING;
				else value->intval=POWER_SUPPLY_STATUS_UNKNOWN;
			}else if(property==POWER_SUPPLY_PROP_CHARGE_TYPE){
				if(status==2)value->intval=POWER_SUPPLY_CHARGE_TYPE_TRICKLE;
				else if(status==1||status==3)value->intval=POWER_SUPPLY_CHARGE_TYPE_STANDARD;
				else if(status==0||status==4)value->intval=POWER_SUPPLY_CHARGE_TYPE_NONE;
				else value->intval=POWER_SUPPLY_CHARGE_TYPE_UNKNOWN;
			}else{
				if(status==5)value->intval=POWER_SUPPLY_HEALTH_OVERVOLTAGE;
				else if(status==6)value->intval=POWER_SUPPLY_HEALTH_OVERHEAT;
				else if(status==7)value->intval=POWER_SUPPLY_HEALTH_SAFETY_TIMER_EXPIRE;
				else value->intval=POWER_SUPPLY_HEALTH_GOOD;
			}
			return 0;
		case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
			value->intval=charger->design_uah;return 0;
		case POWER_SUPPLY_PROP_CHARGE_EMPTY_DESIGN:value->intval=0;return 0;
		case POWER_SUPPLY_PROP_CHARGE_FULL:
			value->intval=charger->fcc_mah*1000;return 0;
		case POWER_SUPPLY_PROP_CHARGE_NOW:
			return rk817_read_charge(charger,&value->intval);
		case POWER_SUPPLY_PROP_CAPACITY:
			if((r=rk817_read_charge(charger,&charge))!=0)return r;
			value->intval=charger->fcc_mah>0?
				(charge/charger->fcc_mah+5)/10:0;
			if(value->intval>100)value->intval=100;
			return 0;
		case POWER_SUPPLY_PROP_VOLTAGE_AVG:
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:
			return rk817_read_voltage(charger,RK817_GG_BAT_VOL_H,&value->intval);
		case POWER_SUPPLY_PROP_CURRENT_AVG:
		case POWER_SUPPLY_PROP_CURRENT_NOW:
			if((r=rk817_read16(charger,RK817_GG_BAT_CUR_H,&current))==0)
				value->intval=(int16_t)current*172/charger->res_div;
			return r;
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX:
			if((r=rk8xx_read(charger->pmic,RK817_CHRG_OUT,&out))!=0)return r;
			value->intval=property==POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX?
				rk817_charge_currents[out&7]:4100000+((out>>4)&7)*50000;
			return 0;
		case POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN:
			value->intval=charger->min_uv;return 0;
		case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:
			value->intval=charger->max_uv;return 0;
		default:return ENOTSUP;
	}
}

int rk817_battery_set(power_supply*psy,enum power_supply_property property,const union power_supply_propval*value){
	rk817_charger*charger=power_supply_get_drvdata(psy);
	if(unlikely(!charger||!value))return EINVAL;
	switch(property){
		case POWER_SUPPLY_PROP_CHARGE_FULL:
			if(value->intval<500000||value->intval>charger->design_uah)return EINVAL;
			{
				int fcc_mah=value->intval/1000;
				int r=rk817_store_fcc(charger,fcc_mah);
				if(!r)charger->fcc_mah=fcc_mah;
				return r;
			}
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
			return rk817_set_max_charge_current(charger,value->intval);
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX:
			return rk817_set_max_charge_voltage(charger,value->intval);
		default:return ENOTSUP;
	}
}

int rk817_battery_writeable(power_supply*psy,enum power_supply_property property){
	(void)psy;
	return property==POWER_SUPPLY_PROP_CHARGE_FULL||
		property==POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX||
		property==POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX;
}

int rk817_input_get(power_supply*psy,enum power_supply_property property,union power_supply_propval*value){
	rk817_charger*charger=power_supply_get_drvdata(psy);
	uint8_t reg;
	int r;
	if(unlikely(!charger||!value))return EINVAL;
	switch(property){
		case POWER_SUPPLY_PROP_ONLINE:
			if((r=rk8xx_read(charger->pmic,RK817_SYS_STS,&reg))==0)
				value->intval=!!(reg&RK817_PLUGGED);
			return r;
		case POWER_SUPPLY_PROP_USB_TYPE:
			value->intval=POWER_SUPPLY_USB_TYPE_DCP;return 0;
		case POWER_SUPPLY_PROP_VOLTAGE_AVG:
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:
			return rk817_read_voltage(charger,RK817_GG_USB_VOL_H,&value->intval);
		case POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN:value->intval=3800000;return 0;
		case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:value->intval=5500000;return 0;
		case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
			if((r=rk8xx_read(charger->pmic,RK817_CHRG_IN,&reg))==0)
				value->intval=(reg&RK817_USB_ILIM_EN)?
					rk817_input_currents[reg&7]:0;
			return r;
		case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
			if((r=rk8xx_read(charger->pmic,RK817_CHRG_IN,&reg))==0)
				value->intval=(reg&RK817_USB_VLIM_EN)?
					4000000+((reg>>4)&7)*100000:0;
			return r;
		default:return ENOTSUP;
	}
}

int rk817_input_set(power_supply*psy,enum power_supply_property property,const union power_supply_propval*value){
	rk817_charger*charger=power_supply_get_drvdata(psy);
	if(unlikely(!charger||!value))return EINVAL;
	if(property==POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT)
		return rk817_set_input_current(charger,value->intval);
	if(property==POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT)
		return rk817_set_input_voltage(charger,value->intval);
	return ENOTSUP;
}

int rk817_input_writeable(power_supply*psy,enum power_supply_property property){
	(void)psy;
	return property==POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT||
		property==POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT;
}

const enum power_supply_property rk817_battery_properties[]={
	POWER_SUPPLY_PROP_PRESENT,POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_CHARGE_TYPE,POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_CHARGE_FULL,POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_EMPTY_DESIGN,POWER_SUPPLY_PROP_CHARGE_NOW,
	POWER_SUPPLY_PROP_CAPACITY,POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_AVG,POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_AVG,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN,POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
};
const enum power_supply_property rk817_input_properties[]={
	POWER_SUPPLY_PROP_ONLINE,POWER_SUPPLY_PROP_USB_TYPE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,POWER_SUPPLY_PROP_VOLTAGE_AVG,
	POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN,POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT,
};

int rk817_configure_charger(rk817_charger*charger,const power_supply_battery_info*info){
	uint8_t nvram[3],offset[2],qmax[4];
	uint32_t value,qmax_raw;
	uint64_t qmax_calc;
	int term_ma,term_sel,r;
	if((r=rk817_calibrate_voltage(charger))!=0)return r;
	/* Mirror the BSP/mainline current calibration before sampling current. */
	if((r=rk8xx_bulk_read(charger->pmic,RK817_GG_IOFFSET_H,offset,sizeof(offset))))return r;
	if((r=rk8xx_bulk_write(charger->pmic,RK817_GG_CAL_OFFSET_H,offset,sizeof(offset))))return r;
	if((r=rk8xx_write(charger->pmic,RK817_GG_ADC_CONFIG0,0xfc)))return r;
	if((r=rk8xx_write(charger->pmic,RK817_GG_GG_CON,0x04)))return r;
	if((r=rk8xx_write(charger->pmic,RK817_GG_OCV_THRE_VOL,0xff)))return r;
	if((r=rk817_set_max_charge_voltage(charger,info->constant_charge_voltage_max_uv)))return r;
	if((r=rk817_set_max_charge_current(charger,info->constant_charge_current_max_ua)))return r;
	term_ma=info->charge_term_current_ua/1000;
	if(term_ma<150||term_ma>400)term_ma=200;
	term_sel=(term_ma-100)/100;
	if((r=rk8xx_update_bits(charger->pmic,RK817_CHRG_TERM,BIT(2)|0x03,(uint8_t)term_sel)))return r;
	if((r=rk817_set_input_voltage(charger,4500000)))return r;
	if((r=rk817_set_input_current(charger,1500000)))return r;
	/* QMAX uses the gas-gauge ADC representation of design capacity. */
	qmax_calc=(uint64_t)(info->charge_full_design_uah/1000)*
		(unsigned)charger->res_div*3600U*1000U/172U;
	if(qmax_calc>UINT32_MAX)return ERANGE;
	qmax_raw=(uint32_t)qmax_calc;
	rk817_put_be32(qmax_raw,qmax);
	if((r=rk8xx_bulk_write(charger->pmic,RK817_GG_Q_MAX_H3,qmax,sizeof(qmax))))return r;
	if(!rk8xx_bulk_read(charger->pmic,RK817_GG_DATA3,nvram,sizeof(nvram)))
		value=rk817_le24(nvram);
	else value=0;
	if(value>=500&&value<=(uint32_t)charger->design_uah/1000)
		charger->fcc_mah=(int)value;
	else{
		charger->fcc_mah=charger->design_uah/1000;
		if((r=rk817_store_fcc(charger,charger->fcc_mah))!=0)return r;
	}
	return 0;
}
