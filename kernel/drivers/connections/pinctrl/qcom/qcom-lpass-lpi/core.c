/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm LPASS low-power island TLMM, based on Linux pinctrl-lpass-lpi. */

#include"qcom-lpass-lpi.h"

#define LPI_GROUP_DEF(id_,slew_,f1_,f2_,f3_,f4_) { \
	.pin=(id_),\
	.slew_offset=(slew_),\
	.functions={ \
		LPI_MUX_GPIO,LPI_MUX_##f1_,LPI_MUX_##f2_, \
		LPI_MUX_##f3_,LPI_MUX_##f4_ \
	} \
}

#define LPI_NAME_DMIC1_CLK       "dmic1_clk"
#define LPI_NAME_DMIC1_DATA      "dmic1_data"
#define LPI_NAME_DMIC2_CLK       "dmic2_clk"
#define LPI_NAME_DMIC2_DATA      "dmic2_data"
#define LPI_NAME_DMIC3_CLK       "dmic3_clk"
#define LPI_NAME_DMIC3_DATA      "dmic3_data"
#define LPI_NAME_DMIC4_CLK       "dmic4_clk"
#define LPI_NAME_DMIC4_DATA      "dmic4_data"
#define LPI_NAME_I2S1_CLK        "i2s1_clk"
#define LPI_NAME_I2S1_DATA       "i2s1_data"
#define LPI_NAME_I2S1_WS         "i2s1_ws"
#define LPI_NAME_I2S2_CLK        "i2s2_clk"
#define LPI_NAME_I2S2_DATA       "i2s2_data"
#define LPI_NAME_I2S2_WS         "i2s2_ws"
#define LPI_NAME_I2S3_CLK        "i2s3_clk"
#define LPI_NAME_I2S3_DATA       "i2s3_data"
#define LPI_NAME_I2S3_WS         "i2s3_ws"
#define LPI_NAME_QUA_MI2S_DATA   "qua_mi2s_data"
#define LPI_NAME_QUA_MI2S_SCLK   "qua_mi2s_sclk"
#define LPI_NAME_QUA_MI2S_WS     "qua_mi2s_ws"
#define LPI_NAME_SWR_RX_CLK      "swr_rx_clk"
#define LPI_NAME_SWR_RX_DATA     "swr_rx_data"
#define LPI_NAME_SWR_TX_CLK      "swr_tx_clk"
#define LPI_NAME_SWR_TX_DATA     "swr_tx_data"
#define LPI_NAME_WSA_SWR_CLK     "wsa_swr_clk"
#define LPI_NAME_WSA_SWR_DATA    "wsa_swr_data"
#define LPI_NAME_WSA2_SWR_CLK    "wsa2_swr_clk"
#define LPI_NAME_WSA2_SWR_DATA   "wsa2_swr_data"
#define LPI_NAME_EXT_MCLK1_A     "ext_mclk1_a"
#define LPI_NAME_EXT_MCLK1_B     "ext_mclk1_b"
#define LPI_NAME_EXT_MCLK1_C     "ext_mclk1_c"

#define LPI_FUNCTION_DEF(prefix_,fname_) { \
	.selector=LPI_MUX_##fname_,\
	.name=LPI_NAME_##fname_, \
	.groups=prefix_##_##fname_##_groups, \
	.num_groups=ARRAY_SIZE(prefix_##_##fname_##_groups) \
}

static const pinctrl_pin_desc lpi_pins[]={
	{0,"gpio0"},{1,"gpio1"},{2,"gpio2"},{3,"gpio3"},{4,"gpio4"},
	{5,"gpio5"},{6,"gpio6"},{7,"gpio7"},{8,"gpio8"},{9,"gpio9"},
	{10,"gpio10"},{11,"gpio11"},{12,"gpio12"},{13,"gpio13"},
	{14,"gpio14"},{15,"gpio15"},{16,"gpio16"},{17,"gpio17"},
	{18,"gpio18"},
};

static const char*const sc7280_DMIC1_CLK_groups[]={"gpio6"};
static const char*const sc7280_DMIC1_DATA_groups[]={"gpio7"};
static const char*const sc7280_DMIC2_CLK_groups[]={"gpio8"};
static const char*const sc7280_DMIC2_DATA_groups[]={"gpio9"};
static const char*const sc7280_DMIC3_CLK_groups[]={"gpio12"};
static const char*const sc7280_DMIC3_DATA_groups[]={"gpio13"};
static const char*const sc7280_I2S1_CLK_groups[]={"gpio6"};
static const char*const sc7280_I2S1_DATA_groups[]={"gpio8","gpio9"};
static const char*const sc7280_I2S1_WS_groups[]={"gpio7"};
static const char*const sc7280_I2S2_CLK_groups[]={"gpio10"};
static const char*const sc7280_I2S2_DATA_groups[]={"gpio12","gpio13"};
static const char*const sc7280_I2S2_WS_groups[]={"gpio11"};
static const char*const sc7280_QUA_MI2S_DATA_groups[]={"gpio2","gpio3","gpio4"};
static const char*const sc7280_QUA_MI2S_SCLK_groups[]={"gpio0"};
static const char*const sc7280_QUA_MI2S_WS_groups[]={"gpio1"};
static const char*const sc7280_SWR_RX_CLK_groups[]={"gpio3"};
static const char*const sc7280_SWR_RX_DATA_groups[]={"gpio4","gpio5"};
static const char*const sc7280_SWR_TX_CLK_groups[]={"gpio0"};
static const char*const sc7280_SWR_TX_DATA_groups[]={"gpio1","gpio2","gpio14"};
static const char*const sc7280_WSA_SWR_CLK_groups[]={"gpio10"};
static const char*const sc7280_WSA_SWR_DATA_groups[]={"gpio11"};

static const lpi_group sc7280_groups[]={
	LPI_GROUP_DEF(0,0,SWR_TX_CLK,QUA_MI2S_SCLK,NONE,NONE),
	LPI_GROUP_DEF(1,2,SWR_TX_DATA,QUA_MI2S_WS,NONE,NONE),
	LPI_GROUP_DEF(2,4,SWR_TX_DATA,QUA_MI2S_DATA,NONE,NONE),
	LPI_GROUP_DEF(3,8,SWR_RX_CLK,QUA_MI2S_DATA,NONE,NONE),
	LPI_GROUP_DEF(4,10,SWR_RX_DATA,QUA_MI2S_DATA,NONE,NONE),
	LPI_GROUP_DEF(5,12,SWR_RX_DATA,NONE,NONE,NONE),
	LPI_GROUP_DEF(6,LPI_NO_SLEW,DMIC1_CLK,I2S1_CLK,NONE,NONE),
	LPI_GROUP_DEF(7,LPI_NO_SLEW,DMIC1_DATA,I2S1_WS,NONE,NONE),
	LPI_GROUP_DEF(8,LPI_NO_SLEW,DMIC2_CLK,I2S1_DATA,NONE,NONE),
	LPI_GROUP_DEF(9,LPI_NO_SLEW,DMIC2_DATA,I2S1_DATA,NONE,NONE),
	LPI_GROUP_DEF(10,16,I2S2_CLK,WSA_SWR_CLK,NONE,NONE),
	LPI_GROUP_DEF(11,18,I2S2_WS,WSA_SWR_DATA,NONE,NONE),
	LPI_GROUP_DEF(12,LPI_NO_SLEW,DMIC3_CLK,I2S2_DATA,NONE,NONE),
	LPI_GROUP_DEF(13,LPI_NO_SLEW,DMIC3_DATA,I2S2_DATA,NONE,NONE),
	LPI_GROUP_DEF(14,6,SWR_TX_DATA,NONE,NONE,NONE),
};

static const lpi_function sc7280_functions[]={
	LPI_FUNCTION_DEF(sc7280,DMIC1_CLK),LPI_FUNCTION_DEF(sc7280,DMIC1_DATA),
	LPI_FUNCTION_DEF(sc7280,DMIC2_CLK),LPI_FUNCTION_DEF(sc7280,DMIC2_DATA),
	LPI_FUNCTION_DEF(sc7280,DMIC3_CLK),LPI_FUNCTION_DEF(sc7280,DMIC3_DATA),
	LPI_FUNCTION_DEF(sc7280,I2S1_CLK),LPI_FUNCTION_DEF(sc7280,I2S1_DATA),
	LPI_FUNCTION_DEF(sc7280,I2S1_WS),LPI_FUNCTION_DEF(sc7280,I2S2_CLK),
	LPI_FUNCTION_DEF(sc7280,I2S2_DATA),LPI_FUNCTION_DEF(sc7280,I2S2_WS),
	LPI_FUNCTION_DEF(sc7280,QUA_MI2S_DATA),
	LPI_FUNCTION_DEF(sc7280,QUA_MI2S_SCLK),
	LPI_FUNCTION_DEF(sc7280,QUA_MI2S_WS),
	LPI_FUNCTION_DEF(sc7280,SWR_RX_CLK),LPI_FUNCTION_DEF(sc7280,SWR_RX_DATA),
	LPI_FUNCTION_DEF(sc7280,SWR_TX_CLK),LPI_FUNCTION_DEF(sc7280,SWR_TX_DATA),
	LPI_FUNCTION_DEF(sc7280,WSA_SWR_CLK),
	LPI_FUNCTION_DEF(sc7280,WSA_SWR_DATA),
};

const lpi_variant sc7280_variant={
	.pins=lpi_pins,
	.num_pins=15,
	.groups=sc7280_groups,
	.num_groups=ARRAY_SIZE(sc7280_groups),
	.functions=sc7280_functions,
	.num_functions=ARRAY_SIZE(sc7280_functions),
};

static const char*const sc8280xp_DMIC1_CLK_groups[]={"gpio6"};
static const char*const sc8280xp_DMIC1_DATA_groups[]={"gpio7"};
static const char*const sc8280xp_DMIC2_CLK_groups[]={"gpio8"};
static const char*const sc8280xp_DMIC2_DATA_groups[]={"gpio9"};
static const char*const sc8280xp_DMIC3_CLK_groups[]={"gpio12"};
static const char*const sc8280xp_DMIC3_DATA_groups[]={"gpio13"};
static const char*const sc8280xp_DMIC4_CLK_groups[]={"gpio17"};
static const char*const sc8280xp_DMIC4_DATA_groups[]={"gpio18"};
static const char*const sc8280xp_I2S1_CLK_groups[]={"gpio6"};
static const char*const sc8280xp_I2S1_DATA_groups[]={"gpio8","gpio9"};
static const char*const sc8280xp_I2S1_WS_groups[]={"gpio7"};
static const char*const sc8280xp_I2S2_CLK_groups[]={"gpio10"};
static const char*const sc8280xp_I2S2_DATA_groups[]={"gpio15","gpio16"};
static const char*const sc8280xp_I2S2_WS_groups[]={"gpio11"};
static const char*const sc8280xp_I2S3_CLK_groups[]={"gpio12"};
static const char*const sc8280xp_I2S3_DATA_groups[]={"gpio17","gpio18"};
static const char*const sc8280xp_I2S3_WS_groups[]={"gpio13"};
static const char*const sc8280xp_QUA_MI2S_DATA_groups[]={"gpio2","gpio3","gpio4","gpio5"};
static const char*const sc8280xp_QUA_MI2S_SCLK_groups[]={"gpio0"};
static const char*const sc8280xp_QUA_MI2S_WS_groups[]={"gpio1"};
static const char*const sc8280xp_SWR_RX_CLK_groups[]={"gpio3"};
static const char*const sc8280xp_SWR_RX_DATA_groups[]={"gpio4","gpio5"};
static const char*const sc8280xp_SWR_TX_CLK_groups[]={"gpio0"};
static const char*const sc8280xp_SWR_TX_DATA_groups[]={"gpio1","gpio2","gpio14"};
static const char*const sc8280xp_WSA_SWR_CLK_groups[]={"gpio10"};
static const char*const sc8280xp_WSA_SWR_DATA_groups[]={"gpio11"};
static const char*const sc8280xp_WSA2_SWR_CLK_groups[]={"gpio15"};
static const char*const sc8280xp_WSA2_SWR_DATA_groups[]={"gpio16"};
static const char*const sc8280xp_EXT_MCLK1_A_groups[]={"gpio13"};
static const char*const sc8280xp_EXT_MCLK1_B_groups[]={"gpio9"};
static const char*const sc8280xp_EXT_MCLK1_C_groups[]={"gpio5"};

static const lpi_group sc8280xp_groups[]={
	LPI_GROUP_DEF(0,0,SWR_TX_CLK,QUA_MI2S_SCLK,NONE,NONE),
	LPI_GROUP_DEF(1,2,SWR_TX_DATA,QUA_MI2S_WS,NONE,NONE),
	LPI_GROUP_DEF(2,4,SWR_TX_DATA,QUA_MI2S_DATA,NONE,NONE),
	LPI_GROUP_DEF(3,8,SWR_RX_CLK,QUA_MI2S_DATA,NONE,NONE),
	LPI_GROUP_DEF(4,10,SWR_RX_DATA,QUA_MI2S_DATA,NONE,NONE),
	LPI_GROUP_DEF(5,12,SWR_RX_DATA,EXT_MCLK1_C,QUA_MI2S_DATA,NONE),
	LPI_GROUP_DEF(6,LPI_NO_SLEW,DMIC1_CLK,I2S1_CLK,NONE,NONE),
	LPI_GROUP_DEF(7,LPI_NO_SLEW,DMIC1_DATA,I2S1_WS,NONE,NONE),
	LPI_GROUP_DEF(8,LPI_NO_SLEW,DMIC2_CLK,I2S1_DATA,NONE,NONE),
	LPI_GROUP_DEF(9,LPI_NO_SLEW,DMIC2_DATA,I2S1_DATA,EXT_MCLK1_B,NONE),
	LPI_GROUP_DEF(10,16,I2S2_CLK,WSA_SWR_CLK,NONE,NONE),
	LPI_GROUP_DEF(11,18,I2S2_WS,WSA_SWR_DATA,NONE,NONE),
	LPI_GROUP_DEF(12,LPI_NO_SLEW,DMIC3_CLK,I2S3_CLK,NONE,NONE),
	LPI_GROUP_DEF(13,LPI_NO_SLEW,DMIC3_DATA,I2S3_WS,EXT_MCLK1_A,NONE),
	LPI_GROUP_DEF(14,6,SWR_TX_DATA,NONE,NONE,NONE),
	LPI_GROUP_DEF(15,20,I2S2_DATA,WSA2_SWR_CLK,NONE,NONE),
	LPI_GROUP_DEF(16,22,I2S2_DATA,WSA2_SWR_DATA,NONE,NONE),
	LPI_GROUP_DEF(17,LPI_NO_SLEW,DMIC4_CLK,I2S3_DATA,NONE,NONE),
	LPI_GROUP_DEF(18,LPI_NO_SLEW,DMIC4_DATA,I2S3_DATA,NONE,NONE),
};

static const lpi_function sc8280xp_functions[]={
	LPI_FUNCTION_DEF(sc8280xp,DMIC1_CLK),
	LPI_FUNCTION_DEF(sc8280xp,DMIC1_DATA),
	LPI_FUNCTION_DEF(sc8280xp,DMIC2_CLK),
	LPI_FUNCTION_DEF(sc8280xp,DMIC2_DATA),
	LPI_FUNCTION_DEF(sc8280xp,DMIC3_CLK),
	LPI_FUNCTION_DEF(sc8280xp,DMIC3_DATA),
	LPI_FUNCTION_DEF(sc8280xp,DMIC4_CLK),
	LPI_FUNCTION_DEF(sc8280xp,DMIC4_DATA),
	LPI_FUNCTION_DEF(sc8280xp,I2S1_CLK),
	LPI_FUNCTION_DEF(sc8280xp,I2S1_DATA),
	LPI_FUNCTION_DEF(sc8280xp,I2S1_WS),
	LPI_FUNCTION_DEF(sc8280xp,I2S2_CLK),
	LPI_FUNCTION_DEF(sc8280xp,I2S2_DATA),
	LPI_FUNCTION_DEF(sc8280xp,I2S2_WS),
	LPI_FUNCTION_DEF(sc8280xp,I2S3_CLK),
	LPI_FUNCTION_DEF(sc8280xp,I2S3_DATA),
	LPI_FUNCTION_DEF(sc8280xp,I2S3_WS),
	LPI_FUNCTION_DEF(sc8280xp,QUA_MI2S_DATA),
	LPI_FUNCTION_DEF(sc8280xp,QUA_MI2S_SCLK),
	LPI_FUNCTION_DEF(sc8280xp,QUA_MI2S_WS),
	LPI_FUNCTION_DEF(sc8280xp,SWR_RX_CLK),
	LPI_FUNCTION_DEF(sc8280xp,SWR_RX_DATA),
	LPI_FUNCTION_DEF(sc8280xp,SWR_TX_CLK),
	LPI_FUNCTION_DEF(sc8280xp,SWR_TX_DATA),
	LPI_FUNCTION_DEF(sc8280xp,WSA_SWR_CLK),
	LPI_FUNCTION_DEF(sc8280xp,WSA_SWR_DATA),
	LPI_FUNCTION_DEF(sc8280xp,WSA2_SWR_CLK),
	LPI_FUNCTION_DEF(sc8280xp,WSA2_SWR_DATA),
	LPI_FUNCTION_DEF(sc8280xp,EXT_MCLK1_A),
	LPI_FUNCTION_DEF(sc8280xp,EXT_MCLK1_B),
	LPI_FUNCTION_DEF(sc8280xp,EXT_MCLK1_C),
};

const lpi_variant sc8280xp_variant={
	.pins=lpi_pins,
	.num_pins=19,
	.groups=sc8280xp_groups,
	.num_groups=ARRAY_SIZE(sc8280xp_groups),
	.functions=sc8280xp_functions,
	.num_functions=ARRAY_SIZE(sc8280xp_functions),
};
const lpi_group*lpi_group_for_pin(const lpi_variant*variant,unsigned pin,unsigned*selector){
	if(unlikely(!variant||!variant->groups||pin>=variant->num_pins))return NULL;
	for(unsigned i=0;i<variant->num_groups;i++)if(variant->groups[i].pin==pin){
		if(selector)*selector=i;
		return &variant->groups[i];
	}
	return NULL;
}

static size_t lpi_pin_offset(const lpi_pinctrl*p,unsigned pin){
	const lpi_group*group=lpi_group_for_pin(p->variant,pin,NULL);
	return p->variant->flags&LPI_FLAG_USE_PREDEFINED_PIN_OFFSET?
		(size_t)group->pin_offset:(size_t)pin*LPI_TLMM_REG_OFFSET;
}

bool lpi_reg_fits(const lpi_pinctrl*p,unsigned pin,unsigned offset){
	size_t reg;
	if(unlikely(!p||!lpi_group_for_pin(p->variant,pin,NULL)||p->size<sizeof(uint32_t)))return false;
	reg=lpi_pin_offset(p,pin);
	if(reg>SIZE_MAX-offset)return false;
	reg+=offset;
	return reg<=p->size-sizeof(uint32_t);
}

uint32_t lpi_read(lpi_pinctrl*p,unsigned pin,unsigned offset){
	return mmio_read32(p->base+lpi_pin_offset(p,pin)+offset);
}

void lpi_write(lpi_pinctrl*p,unsigned pin,unsigned offset,uint32_t value){
	mmio_write32(p->base+lpi_pin_offset(p,pin)+offset,value);
}

int lpi_mux_position(const lpi_group*group,unsigned function,unsigned*position){
	if(unlikely(!group||!position))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(group->functions);i++)if(group->functions[i]==function){
		*position=i;
		return 0;
	}
	return EINVAL;
}

int lpi_set_mux_position(lpi_pinctrl*p,unsigned group,unsigned position){
	const lpi_group*pin_group;
	unsigned pin;
	uint32_t config,value;
	uintn_t flags;
	if(unlikely(!p||group>=p->variant->num_groups||position>0xfU))return EINVAL;
	pin_group=&p->variant->groups[group],pin=pin_group->pin;
	flags=spinlock_lock_irqsave(&p->lock);
	config=lpi_read(p,pin,LPI_GPIO_CFG_REG);
	if(!position&&(config&LPI_GPIO_OE)&&!p->ever_gpio[pin]){
		value=lpi_read(p,pin,LPI_GPIO_VALUE_REG);
		if(value&LPI_GPIO_VALUE_IN)value|=LPI_GPIO_VALUE_OUT;
		else value&=~LPI_GPIO_VALUE_OUT;
		lpi_write(p,pin,LPI_GPIO_VALUE_REG,value);
		p->ever_gpio[pin]=true;
	}
	config=(config&~LPI_GPIO_FUNCTION_MASK)|(position<<LPI_GPIO_FUNCTION_SHIFT);
	lpi_write(p,pin,LPI_GPIO_CFG_REG,config);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}

int lpi_set_pin_mux_position(lpi_pinctrl*p,unsigned pin,unsigned position){
	unsigned group;
	if(unlikely(!p||!lpi_group_for_pin(p->variant,pin,&group)))return EINVAL;
	return lpi_set_mux_position(p,group,position);
}

int lpi_config_slew(lpi_pinctrl*p,unsigned pin,uint32_t rate){
	const lpi_group*group;
	uint32_t value,mask;
	uint8_t*reg;
	uintn_t flags;
	if(unlikely(!p||pin>=p->variant->num_pins||rate>LPI_SLEW_RATE_MAX))return EINVAL;
	group=lpi_group_for_pin(p->variant,pin,NULL);
	if(unlikely(!group))return EINVAL;
	if(group->slew_offset==LPI_NO_SLEW)return 0;
	if(unlikely(group->slew_offset<0||group->slew_offset>30))return ERANGE;
	if(p->variant->flags&LPI_FLAG_SLEW_RATE_SAME_REG){
		if(!lpi_reg_fits(p,pin,LPI_GPIO_CFG_REG))return ERANGE;
		reg=p->base+lpi_pin_offset(p,pin)+LPI_GPIO_CFG_REG;
	}else{
		if(unlikely(!p->slew_base||p->slew_size<LPI_SLEW_RATE_CTL_REG+sizeof(uint32_t)))return ERANGE;
		reg=p->slew_base+LPI_SLEW_RATE_CTL_REG;
	}
	mask=3U<<(unsigned)group->slew_offset;
	flags=spinlock_lock_irqsave(&p->lock);
	value=mmio_read32(reg);
	value=(value&~mask)|(rate<<(unsigned)group->slew_offset);
	mmio_write32(reg,value);
	spinlock_unlock_irqrestore(&p->lock,flags);
	return 0;
}
