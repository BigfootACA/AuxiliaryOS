#define TAG "rk8xx"
#include "rk8xx-private.h"

#define WMASK(bit) ((uint8_t)(BIT(bit)|BIT((bit)+4)))
#define WDIS(bit)  ((uint8_t)BIT((bit)+4))

#define RANGE(_min,_first,_last,_step) \
	{(_min),(_first),(_last),(_step)}
#define LINEAR(_name,_supply,_count,_min,_step,_vreg,_vmask,_ereg,_emask,_en,_dis) \
	{(_name),(_supply),(_vreg),(_ereg),0,0,(_vmask),(_emask),(_en),(_dis),0,0,(_count),(_min),(_step),NULL,0}
#define RANGED(_name,_supply,_count,_ranges,_vreg,_vmask,_ereg,_emask,_en,_dis) \
	{(_name),(_supply),(_vreg),(_ereg),0,0,(_vmask),(_emask),(_en),(_dis),0,0,(_count),0,0,(_ranges),ARRAY_SIZE(_ranges)}
#define SWITCH(_name,_supply,_ereg,_emask,_en,_dis) \
	LINEAR((_name),(_supply),1,0,0,0,0,(_ereg),(_emask),(_en),(_dis))
#define APPLY_RANGE(_name,_supply,_count,_ranges,_vreg,_vmask,_ereg,_emask,_en,_dis,_areg,_abit) \
	{(_name),(_supply),(_vreg),(_ereg),(_areg),0,(_vmask),(_emask),(_en),(_dis),(_abit),0,(_count),0,0,(_ranges),ARRAY_SIZE(_ranges)}

static const rk8xx_range rk801_buck1_ranges[]={
	RANGE(500000,0,80,12500),RANGE(1800000,81,82,400000),
	RANGE(3300000,83,83,0),RANGE(5000000,84,84,0),
	RANGE(5250000,85,85,0),
};
static const rk8xx_range rk801_buck2_ranges[]={
	RANGE(800000,0,2,50000),RANGE(1800000,3,4,400000),
	RANGE(3300000,5,5,0),RANGE(5000000,6,6,0),
	RANGE(5250000,7,7,0),
};
static const rk8xx_range rk801_buck4_ranges[]={
	RANGE(500000,0,80,12500),RANGE(1800000,81,82,400000),
	RANGE(2500000,83,83,0),RANGE(2800000,84,84,0),
	RANGE(3000000,85,85,0),RANGE(3300000,86,86,0),
};
static const rk8xx_range rk805_buck_ranges[]={
	RANGE(712500,0,59,12500),RANGE(1800000,60,62,200000),
	RANGE(2300000,63,63,0),
};
static const rk8xx_range rk806_buck_ranges[]={
	RANGE(500000,0,159,6250),RANGE(1500000,160,235,25000),
	RANGE(3400000,236,255,0),
};
static const rk8xx_range rk806_ldo_ranges[]={
	RANGE(500000,0,231,12500),RANGE(3400000,232,255,0),
};
static const rk8xx_range rk808_ldo3_ranges[]={
	RANGE(800000,0,13,100000),RANGE(2500000,15,15,0),
};
static const rk8xx_range rk809_buck5_ranges[]={
	RANGE(1500000,0,0,0),RANGE(1800000,1,3,200000),
	RANGE(2800000,4,5,200000),RANGE(3300000,6,7,300000),
};
static const rk8xx_range rk816_buck4_ranges[]={
	RANGE(800000,0,26,100000),RANGE(3500000,27,31,0),
};
static const rk8xx_range rk817_buck12_ranges[]={
	RANGE(500000,0,80,12500),RANGE(1600000,81,89,100000),
};
static const rk8xx_range rk817_buck4_ranges[]={
	RANGE(500000,0,80,12500),RANGE(1600000,81,99,100000),
};

static const rk8xx_rail_info rk801_rails[]={
	RANGED("dcdc1","vcc1",86,rk801_buck1_ranges,0x09,0x7f,0x03,WMASK(0),WMASK(0),WDIS(0)),
	RANGED("dcdc2","vcc2",8,rk801_buck2_ranges,0x0a,0x7f,0x03,WMASK(1),WMASK(1),WDIS(1)),
	SWITCH("dcdc3","vcc3",0x03,WMASK(3),WMASK(3),WDIS(3)),
	RANGED("dcdc4","vcc4",87,rk801_buck4_ranges,0x0b,0x7f,0x03,WMASK(2),WMASK(2),WDIS(2)),
	LINEAR("ldo1","vcc5",59,500000,50000,0x0c,0x3f,0x04,WMASK(0),WMASK(0),WDIS(0)),
	LINEAR("ldo2","vcc6",59,500000,50000,0x0d,0x3f,0x04,WMASK(1),WMASK(1),WDIS(1)),
	SWITCH("switch","vcc7",0x04,WMASK(2),WMASK(2),WDIS(2)),
};

static const rk8xx_rail_info rk805_rails[]={
	RANGED("DCDC_REG1","vcc1",64,rk805_buck_ranges,0x2f,0x3f,0x23,BIT(0),BIT(0),0),
	RANGED("DCDC_REG2","vcc2",64,rk805_buck_ranges,0x33,0x3f,0x23,BIT(1),BIT(1),0),
	SWITCH("DCDC_REG3","vcc3",0x23,BIT(2),BIT(2),0),
	LINEAR("DCDC_REG4","vcc4",27,800000,100000,0x38,0x1f,0x23,BIT(3),BIT(3),0),
	LINEAR("LDO_REG1","vcc5",27,800000,100000,0x3b,0x1f,0x27,BIT(0),BIT(0),0),
	LINEAR("LDO_REG2","vcc5",27,800000,100000,0x3d,0x1f,0x27,BIT(1),BIT(1),0),
	LINEAR("LDO_REG3","vcc6",27,800000,100000,0x3f,0x1f,0x27,BIT(2),BIT(2),0),
};

#define RK806_DCDC(_n,_vreg,_ereg,_bit) \
	{("dcdc-reg" #_n),("vcc" #_n),(_vreg),(_ereg),0,(uint16_t)(0x0e + ((_n)-1)/8), \
	0xff,WMASK(_bit),WMASK(_bit),WDIS(_bit),0,(uint8_t)BIT(((_n)-1)%8), \
	256,0,0,rk806_buck_ranges,ARRAY_SIZE(rk806_buck_ranges)}
#define RK806_LDO(_name,_supply,_vreg,_ereg,_bit) \
	RANGED((_name),(_supply),256,rk806_ldo_ranges,(_vreg),0xff,(_ereg),WMASK(_bit),WMASK(_bit),WDIS(_bit))
static const rk8xx_rail_info rk806_rails[]={
	RK806_DCDC(1,0x1a,0x00,0),RK806_DCDC(2,0x1b,0x00,1),
	RK806_DCDC(3,0x1c,0x00,2),RK806_DCDC(4,0x1d,0x00,3),
	RK806_DCDC(5,0x1e,0x01,0),RK806_DCDC(6,0x1f,0x01,1),
	RK806_DCDC(7,0x20,0x01,2),RK806_DCDC(8,0x21,0x01,3),
	RK806_DCDC(9,0x22,0x02,0),RK806_DCDC(10,0x23,0x02,1),
	RK806_LDO("nldo-reg1","vcc13",0x43,0x03,0),
	RK806_LDO("nldo-reg2","vcc13",0x44,0x03,1),
	RK806_LDO("nldo-reg3","vcc13",0x45,0x03,2),
	RK806_LDO("nldo-reg4","vcc14",0x46,0x03,3),
	RK806_LDO("nldo-reg5","vcc14",0x47,0x05,2),
	RK806_LDO("pldo-reg1","vcc11",0x4e,0x04,1),
	RK806_LDO("pldo-reg2","vcc11",0x4f,0x04,2),
	RK806_LDO("pldo-reg3","vcc11",0x50,0x04,3),
	RK806_LDO("pldo-reg4","vcc12",0x51,0x05,0),
	RK806_LDO("pldo-reg5","vcc12",0x52,0x05,1),
	RK806_LDO("pldo-reg6","vcca",0x53,0x04,0),
};

static const rk8xx_rail_info rk808_rails[]={
	LINEAR("DCDC_REG1","vcc1",64,712500,12500,0x2f,0x3f,0x23,BIT(0),BIT(0),0),
	LINEAR("DCDC_REG2","vcc2",64,712500,12500,0x33,0x3f,0x23,BIT(1),BIT(1),0),
	SWITCH("DCDC_REG3","vcc3",0x23,BIT(2),BIT(2),0),
	LINEAR("DCDC_REG4","vcc4",16,1800000,100000,0x38,0x0f,0x23,BIT(3),BIT(3),0),
	LINEAR("LDO_REG1","vcc6",17,1800000,100000,0x3b,0x1f,0x24,BIT(0),BIT(0),0),
	LINEAR("LDO_REG2","vcc6",17,1800000,100000,0x3d,0x1f,0x24,BIT(1),BIT(1),0),
	RANGED("LDO_REG3","vcc7",16,rk808_ldo3_ranges,0x3f,0x0f,0x24,BIT(2),BIT(2),0),
	LINEAR("LDO_REG4","vcc9",17,1800000,100000,0x41,0x1f,0x24,BIT(3),BIT(3),0),
	LINEAR("LDO_REG5","vcc9",17,1800000,100000,0x43,0x1f,0x24,BIT(4),BIT(4),0),
	LINEAR("LDO_REG6","vcc10",18,800000,100000,0x45,0x1f,0x24,BIT(5),BIT(5),0),
	LINEAR("LDO_REG7","vcc7",18,800000,100000,0x47,0x1f,0x24,BIT(6),BIT(6),0),
	LINEAR("LDO_REG8","vcc11",17,1800000,100000,0x49,0x1f,0x24,BIT(7),BIT(7),0),
	SWITCH("SWITCH_REG1","vcc8",0x23,BIT(5),BIT(5),0),
	SWITCH("SWITCH_REG2","vcc12",0x23,BIT(6),BIT(6),0),
};

#define RK817_BUCK(_name,_supply,_vreg,_bit,_ranges,_count) \
	RANGED((_name),(_supply),(_count),(_ranges),(_vreg),0x7f,0xb1,WMASK(_bit),WMASK(_bit),WDIS(_bit))
#define RK817_LDO(_n,_supply,_ereg,_bit) \
	LINEAR("LDO_REG" #_n,(_supply),113,600000,25000,(uint16_t)(0xcc+((_n)-1)*2),0x7f,(_ereg),WMASK(_bit),WMASK(_bit),WDIS(_bit))
static const rk8xx_rail_info rk817_rails[]={
	RK817_BUCK("DCDC_REG1","vcc1",0xbb,0,rk817_buck12_ranges,90),
	RK817_BUCK("DCDC_REG2","vcc2",0xbe,1,rk817_buck12_ranges,90),
	RK817_BUCK("DCDC_REG3","vcc3",0xc1,2,rk817_buck12_ranges,90),
	RK817_BUCK("DCDC_REG4","vcc4",0xc4,3,rk817_buck4_ranges,100),
	RK817_LDO(1,"vcc5",0xb2,0),RK817_LDO(2,"vcc5",0xb2,1),
	RK817_LDO(3,"vcc5",0xb2,2),RK817_LDO(4,"vcc6",0xb2,3),
	RK817_LDO(5,"vcc6",0xb3,0),RK817_LDO(6,"vcc6",0xb3,1),
	RK817_LDO(7,"vcc7",0xb3,2),RK817_LDO(8,"vcc7",0xb3,3),
	RK817_LDO(9,"vcc7",0xb4,0),
	LINEAR("BOOST","vcc8",8,4700000,100000,0xde,0x07,0xb4,WMASK(1),WMASK(1),WDIS(1)),
	SWITCH("OTG_SWITCH","vcc9",0xb4,WMASK(2),WMASK(2),WDIS(2)),
};

static const rk8xx_rail_info rk809_rails[]={
	RK817_BUCK("DCDC_REG1","vcc1",0xbb,0,rk817_buck12_ranges,90),
	RK817_BUCK("DCDC_REG2","vcc2",0xbe,1,rk817_buck12_ranges,90),
	APPLY_RANGE("DCDC_REG3","vcc3",90,rk817_buck12_ranges,0xc1,0x7f,0xb1,WMASK(2),WMASK(2),WDIS(2),0xb9,BIT(6)),
	RK817_BUCK("DCDC_REG4","vcc4",0xc4,3,rk817_buck4_ranges,100),
	RANGED("DCDC_REG5","vcc9",8,rk809_buck5_ranges,0xde,0x07,0xb4,WMASK(1),WMASK(1),WDIS(1)),
	RK817_LDO(1,"vcc5",0xb2,0),RK817_LDO(2,"vcc5",0xb2,1),
	RK817_LDO(3,"vcc5",0xb2,2),RK817_LDO(4,"vcc6",0xb2,3),
	RK817_LDO(5,"vcc6",0xb3,0),RK817_LDO(6,"vcc6",0xb3,1),
	RK817_LDO(7,"vcc7",0xb3,2),RK817_LDO(8,"vcc7",0xb3,3),
	RK817_LDO(9,"vcc7",0xb4,0),
	SWITCH("SWITCH_REG1","vcc9",0xb4,WMASK(2),WMASK(2),WDIS(2)),
	SWITCH("SWITCH_REG2","vcc8",0xb4,WMASK(3),WMASK(3),WDIS(3)),
};

static const rk8xx_rail_info rk816_rails[]={
	APPLY_RANGE("dcdc1","vcc1",64,rk805_buck_ranges,0x2f,0x3f,0x23,WMASK(0),WMASK(0),WDIS(0),0x24,BIT(7)),
	APPLY_RANGE("dcdc2","vcc2",64,rk805_buck_ranges,0x33,0x3f,0x23,WMASK(1),WMASK(1),WDIS(1),0x24,BIT(7)),
	SWITCH("dcdc3","vcc3",0x23,WMASK(2),WMASK(2),WDIS(2)),
	RANGED("dcdc4","vcc4",32,rk816_buck4_ranges,0x38,0x1f,0x23,WMASK(3),WMASK(3),WDIS(3)),
	LINEAR("ldo1","vcc5",27,800000,100000,0x3b,0x1f,0x27,WMASK(0),WMASK(0),WDIS(0)),
	LINEAR("ldo2","vcc5",27,800000,100000,0x3d,0x1f,0x27,WMASK(1),WMASK(1),WDIS(1)),
	LINEAR("ldo3","vcc5",27,800000,100000,0x3f,0x1f,0x27,WMASK(2),WMASK(2),WDIS(2)),
	LINEAR("ldo4","vcc6",27,800000,100000,0x41,0x1f,0x27,WMASK(3),WMASK(3),WDIS(3)),
	LINEAR("ldo5","vcc6",27,800000,100000,0x43,0x1f,0x28,WMASK(0),WMASK(0),WDIS(0)),
	LINEAR("ldo6","vcc6",27,800000,100000,0x45,0x1f,0x28,WMASK(1),WMASK(1),WDIS(1)),
};

static const rk8xx_rail_info rk818_rails[]={
	LINEAR("DCDC_REG1","vcc1",64,712500,12500,0x2f,0x3f,0x23,BIT(0),BIT(0),0),
	LINEAR("DCDC_REG2","vcc2",64,712500,12500,0x33,0x3f,0x23,BIT(1),BIT(1),0),
	SWITCH("DCDC_REG3","vcc3",0x23,BIT(2),BIT(2),0),
	LINEAR("DCDC_REG4","vcc4",19,1800000,100000,0x38,0x1f,0x23,BIT(3),BIT(3),0),
	LINEAR("DCDC_BOOST","boost",8,4700000,100000,0x54,0xe0,0x23,BIT(4),BIT(4),0),
	LINEAR("LDO_REG1","vcc6",17,1800000,100000,0x3b,0x1f,0x24,BIT(0),BIT(0),0),
	LINEAR("LDO_REG2","vcc6",17,1800000,100000,0x3d,0x1f,0x24,BIT(1),BIT(1),0),
	RANGED("LDO_REG3","vcc7",16,rk808_ldo3_ranges,0x3f,0x0f,0x24,BIT(2),BIT(2),0),
	LINEAR("LDO_REG4","vcc8",17,1800000,100000,0x41,0x1f,0x24,BIT(3),BIT(3),0),
	LINEAR("LDO_REG5","vcc7",17,1800000,100000,0x43,0x1f,0x24,BIT(4),BIT(4),0),
	LINEAR("LDO_REG6","vcc8",18,800000,100000,0x45,0x1f,0x24,BIT(5),BIT(5),0),
	LINEAR("LDO_REG7","vcc7",18,800000,100000,0x47,0x1f,0x24,BIT(6),BIT(6),0),
	LINEAR("LDO_REG8","vcc8",17,1800000,100000,0x49,0x1f,0x24,BIT(7),BIT(7),0),
	LINEAR("LDO_REG9","vcc9",17,1800000,100000,0x54,0x1f,0x23,BIT(5),BIT(5),0),
	SWITCH("SWITCH_REG","vcc9",0x23,BIT(6),BIT(6),0),
	SWITCH("HDMI_SWITCH","h_5v",0x52,BIT(0),BIT(0),0),
	SWITCH("OTG_SWITCH","usb",0x23,BIT(7),BIT(7),0),
};

void rk8xx_variant_rails(enum rk8xx_variant variant,const rk8xx_rail_info **rails, unsigned *count){
	switch(variant){
		case RK801:*rails=rk801_rails,*count=ARRAY_SIZE(rk801_rails);break;
		case RK805:*rails=rk805_rails,*count=ARRAY_SIZE(rk805_rails);break;
		case RK806:*rails=rk806_rails,*count=ARRAY_SIZE(rk806_rails);break;
		case RK808:*rails=rk808_rails,*count=ARRAY_SIZE(rk808_rails);break;
		case RK809:*rails=rk809_rails,*count=ARRAY_SIZE(rk809_rails);break;
		case RK816:*rails=rk816_rails,*count=ARRAY_SIZE(rk816_rails);break;
		case RK817:*rails=rk817_rails,*count=ARRAY_SIZE(rk817_rails);break;
		case RK818:*rails=rk818_rails,*count=ARRAY_SIZE(rk818_rails);break;
		default:*rails=NULL,*count=0;break;
	}
}

unsigned rk8xx_mask_shift(uint8_t mask){
	unsigned shift=0;
	if(!mask)return 0;
	while(!(mask&1)){
		mask>>=1;
		shift++;
	}
	return shift;
}

int rk8xx_read_unlocked(rk8xx_data*data,uint16_t reg,uint8_t*value){
	if(data->i2c){
		if(reg>UINT8_MAX)return ERANGE;
		return i2c_smbus_read_byte_data(data->i2c,(uint8_t)reg,value);
	}else{
		uint8_t tx[3]={0,(uint8_t)reg,(uint8_t)(reg>>8)};
		return spi_write_then_read(data->spi,tx,sizeof(tx),value,1);
	}
}

int rk8xx_write_unlocked(rk8xx_data*data,uint16_t reg,uint8_t value){
	if(data->i2c){
		if(reg>UINT8_MAX)return ERANGE;
		return i2c_smbus_write_byte_data(data->i2c,(uint8_t)reg,value);
	}else{
		uint8_t command=BIT(7),payload[3]={
			(uint8_t)reg,(uint8_t)(reg>>8),value,
		};
		spi_transfer xfers[2];
		spi_message message;
		memzero(xfers,sizeof(xfers));
		spi_message_init(&message);
		xfers[0].tx_buf=&command;
		xfers[0].len=1;
		xfers[1].tx_buf=payload;
		xfers[1].len=sizeof(payload);
		spi_message_add_tail(&xfers[0],&message);
		spi_message_add_tail(&xfers[1],&message);
		return spi_sync(data->spi,&message);
	}
}

int rk8xx_read(rk8xx_data*data,uint16_t reg,uint8_t*value){
	int r;
	mutex_lock_uninterruptible(&data->lock);
	r=rk8xx_read_unlocked(data,reg,value);
	mutex_unlock(&data->lock);
	return r;
}

int rk8xx_write(rk8xx_data*data,uint16_t reg,uint8_t value){
	int r;
	mutex_lock_uninterruptible(&data->lock);
	r=rk8xx_write_unlocked(data,reg,value);
	mutex_unlock(&data->lock);
	return r;
}

int rk8xx_bulk_read(rk8xx_data*data,uint16_t reg,uint8_t*buffer,size_t count){
	int r=0;
	if(unlikely(!data||(!buffer&&count)||count>UINT16_MAX-reg))return EINVAL;
	mutex_lock_uninterruptible(&data->lock);
	for(size_t i=0;i<count;i++)
		if((r=rk8xx_read_unlocked(data,(uint16_t)(reg+i),&buffer[i]))!=0)break;
	mutex_unlock(&data->lock);
	return r;
}

int rk8xx_bulk_write(rk8xx_data*data,uint16_t reg,const uint8_t*buffer,size_t count){
	int r=0;
	if(unlikely(!data||(!buffer&&count)||count>UINT16_MAX-reg))return EINVAL;
	mutex_lock_uninterruptible(&data->lock);
	for(size_t i=0;i<count;i++)
		if((r=rk8xx_write_unlocked(data,(uint16_t)(reg+i),buffer[i]))!=0)break;
	mutex_unlock(&data->lock);
	return r;
}

int rk8xx_update_bits(rk8xx_data*data,uint16_t reg,uint8_t mask,uint8_t value){
	uint8_t old,new_value;
	int r;
	mutex_lock_uninterruptible(&data->lock);
	if(!(r=rk8xx_read_unlocked(data,reg,&old))){
		new_value=(old&~mask)|(value&mask);
		if(new_value!=old)r=rk8xx_write_unlocked(data,reg,new_value);
	}
	mutex_unlock(&data->lock);
	return r;
}
