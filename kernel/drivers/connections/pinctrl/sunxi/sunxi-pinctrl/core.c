/* SPDX-License-Identifier: GPL-2.0-only */
/* Allwinner sunxi GPIO/pinctrl provider, adapted from Linux mainline. */
#include"sunxi-pinctrl.h"

#include"../sunxi-pinctrl-data.h"

static const sunxi_mux_table sun50i_h616_mux_tables[]={
	{sun50i_h616_mux_pins_0_139,ARRAY_SIZE(sun50i_h616_mux_pins_0_139)},
	{sun50i_h616_mux_pins_140_272,ARRAY_SIZE(sun50i_h616_mux_pins_140_272)},
};

static const sunxi_mux_table suniv_f1c100s_mux_tables[]={
	{suniv_f1c100s_mux_pins_0_164,ARRAY_SIZE(suniv_f1c100s_mux_pins_0_164)},
	{suniv_f1c100s_mux_pins_164_165,ARRAY_SIZE(suniv_f1c100s_mux_pins_164_165)},
};

#define SUNXI_SOC_COMMON(_prefix,_base) \
	.mux=_prefix##_mux, \
	.mux_count=ARRAY_SIZE(_prefix##_mux), \
	.functions=_prefix##_functions, \
	.function_count=ARRAY_SIZE(_prefix##_functions), \
	.valid=_prefix##_valid, \
	.banks=ARRAY_SIZE(_prefix##_valid), \
	.base_bank=(_base)

static const uint8_t sun8i_h3_irq_bank_map[]={0,1};
static const uint8_t sun8i_h3_r_irq_bank_map[]={0};
static const uint8_t sun50i_h616_irq_bank_map[]={0,2,3,4,5,6,7,8};
static const uint8_t suniv_f1c100s_irq_bank_map[]={0,1,2};

const sunxi_soc_data sun8i_h3_data={
	SUNXI_SOC_COMMON(sun8i_h3,0),
	.irq=sun8i_h3_irq,
	.irq_count=ARRAY_SIZE(sun8i_h3_irq),
	.irq_bank_map=sun8i_h3_irq_bank_map,
	.irq_banks=ARRAY_SIZE(sun8i_h3_irq_bank_map),
	.irq_read_needs_mux=true,
};
const sunxi_soc_data sun8i_h3_r_data={
	SUNXI_SOC_COMMON(sun8i_h3_r,11),
	.irq=sun8i_h3_r_irq,
	.irq_count=ARRAY_SIZE(sun8i_h3_r_irq),
	.irq_bank_map=sun8i_h3_r_irq_bank_map,
	.irq_banks=ARRAY_SIZE(sun8i_h3_r_irq_bank_map),
	.irq_read_needs_mux=true,
};
const sunxi_soc_data sun50i_h616_data={
	.mux_tables=sun50i_h616_mux_tables,
	.mux_table_count=ARRAY_SIZE(sun50i_h616_mux_tables),
	.functions=sun50i_h616_functions,
	.function_count=ARRAY_SIZE(sun50i_h616_functions),
	.valid=sun50i_h616_valid,
	.banks=ARRAY_SIZE(sun50i_h616_valid),
	.base_bank=0,
	.irq=sun50i_h616_irq,
	.irq_count=ARRAY_SIZE(sun50i_h616_irq),
	.irq_bank_map=sun50i_h616_irq_bank_map,
	.irq_banks=ARRAY_SIZE(sun50i_h616_irq_bank_map),
	.irq_read_needs_mux=true,
	.io_bias=SUNXI_IO_BIAS_POW_MODE_CTL,
};
const sunxi_soc_data sun50i_h616_r_data={
	SUNXI_SOC_COMMON(sun50i_h616_r,11),
};
const sunxi_soc_data suniv_f1c100s_data={
	.mux_tables=suniv_f1c100s_mux_tables,
	.mux_table_count=ARRAY_SIZE(suniv_f1c100s_mux_tables),
	.functions=suniv_f1c100s_functions,
	.function_count=ARRAY_SIZE(suniv_f1c100s_functions),
	.valid=suniv_f1c100s_valid,
	.banks=ARRAY_SIZE(suniv_f1c100s_valid),
	.base_bank=0,
	.irq=suniv_f1c100s_irq,
	.irq_count=ARRAY_SIZE(suniv_f1c100s_irq),
	.irq_bank_map=suniv_f1c100s_irq_bank_map,
	.irq_banks=ARRAY_SIZE(suniv_f1c100s_irq_bank_map),
};
#undef SUNXI_SOC_COMMON

uint32_t sunxi_read(struct sunxi_pinctrl_data*d,unsigned off){
	return mmio_read32((void*)(d->base+off));
}

void sunxi_write(struct sunxi_pinctrl_data*d,unsigned off,uint32_t v){
	mmio_write32((void*)(d->base+off),v);
}

unsigned sunxi_bank(unsigned offset){
	return offset/32;
}

unsigned sunxi_pin(unsigned offset){
	return offset%32;
}

unsigned sunxi_irq_hw_bank(const struct sunxi_pinctrl_data*d,unsigned bank){
	return d->soc->irq_bank_map?d->soc->irq_bank_map[bank]:bank;
}

unsigned sunxi_irq_cfg_reg(const struct sunxi_pinctrl_data*d,unsigned hwirq){
	unsigned bank=hwirq/SUNXI_IRQS_PER_BANK;
	return SUNXI_IRQ_CFG+sunxi_irq_hw_bank(d,bank)*SUNXI_IRQ_BANK_SIZE+
		((hwirq%SUNXI_IRQS_PER_BANK)/8U)*4U;
}

unsigned sunxi_irq_ctrl_reg(const struct sunxi_pinctrl_data*d,unsigned bank){
	return SUNXI_IRQ_CTRL+sunxi_irq_hw_bank(d,bank)*SUNXI_IRQ_BANK_SIZE;
}

unsigned sunxi_irq_status_reg(const struct sunxi_pinctrl_data*d,unsigned bank){
	return SUNXI_IRQ_STATUS+sunxi_irq_hw_bank(d,bank)*SUNXI_IRQ_BANK_SIZE;
}

bool sunxi_pin_valid(const struct sunxi_pinctrl_data*d,unsigned offset){
	unsigned bank=sunxi_bank(offset),pin=sunxi_pin(offset);
	return d&&d->soc&&bank<d->soc->banks&&
		(d->soc->valid[bank]&BIT(pin))!=0;
}

const sunxi_irq_entry*sunxi_irq_by_pin(const struct sunxi_pinctrl_data*d,unsigned pin){
	if(!d||!d->soc)return NULL;
	for(size_t i=0;i<d->soc->irq_count;i++)
		if(d->soc->irq[i].pin==pin)return &d->soc->irq[i];
	return NULL;
}

const sunxi_irq_entry*sunxi_irq_by_hwirq(const struct sunxi_pinctrl_data*d,unsigned hwirq){
	unsigned bank=hwirq/SUNXI_IRQS_PER_BANK;
	unsigned line=hwirq%SUNXI_IRQS_PER_BANK;
	if(!d||!d->soc||bank>=d->soc->irq_banks)return NULL;
	for(size_t i=0;i<d->soc->irq_count;i++)
		if(d->soc->irq[i].bank==bank&&d->soc->irq[i].line==line)
			return &d->soc->irq[i];
	return NULL;
}

int sunxi_mux_lookup(const struct sunxi_pinctrl_data*d,unsigned pin,const char*function,unsigned*mux){
	if(unlikely(!d||!d->soc||!function||!mux||!sunxi_pin_valid(d,pin)))
		return EINVAL;
	for(size_t table=0;table<(d->soc->mux_tables?d->soc->mux_table_count:1U);table++){
		const sunxi_mux_entry*entries=d->soc->mux_tables?d->soc->mux_tables[table].entries:d->soc->mux;
		size_t count=d->soc->mux_tables?d->soc->mux_tables[table].count:d->soc->mux_count;
		for(size_t i=0;i<count;i++){
			const sunxi_mux_entry*entry=&entries[i];
			if(entry->pin==pin&&strcmp(entry->function,function)==0){
				*mux=entry->mux;
				return 0;
			}
		}
	}
	return ENOTSUP;
}

uint32_t sunxi_mux_read(struct sunxi_pinctrl_data*d,unsigned offset){
	unsigned pin=sunxi_pin(offset);
	return (sunxi_read(d,sunxi_bank(offset)*SUNXI_BANK_SIZE+SUNXI_MUX+(pin/8)*4)>>(4*(pin%8)))&0xf;
}

void sunxi_mux_write_locked(struct sunxi_pinctrl_data*d,unsigned offset,unsigned mux){
	unsigned pin=sunxi_pin(offset),off=sunxi_bank(offset)*SUNXI_BANK_SIZE+
		SUNXI_MUX+(pin/8)*4;
	uint32_t v=sunxi_read(d,off),shift=4*(pin%8);
	v=(v&~(0xf<<shift))|((mux&0xf)<<shift);
	sunxi_write(d,off,v);
}

void sunxi_mux_write(struct sunxi_pinctrl_data*d,unsigned offset,unsigned mux){
	uintn_t flags=spinlock_lock_irqsave(&d->lock);
	sunxi_mux_write_locked(d,offset,mux);
	spinlock_unlock_irqrestore(&d->lock,flags);
}

int sunxi_set_io_bias(struct sunxi_pinctrl_data*d,unsigned bank,regulator*supply){
	uint32_t control,select;
	uintn_t flags;
	int uv;
	if(unlikely(!d||!d->soc||bank>=d->banks||!supply))return EINVAL;
	if(d->soc->io_bias==SUNXI_IO_BIAS_NONE)return 0;
	if(d->soc->io_bias!=SUNXI_IO_BIAS_POW_MODE_CTL)return ENOTSUP;
	if((uv=regulator_get_voltage(supply))<0)return uv;
	if(!uv)return 0;
	flags=spinlock_lock_irqsave(&d->lock);
	control=sunxi_read(d,SUNXI_POW_MODE_CTL)&~BIT(bank);
	if(uv>1800000&&uv<=2500000)control|=BIT(bank);
	sunxi_write(d,SUNXI_POW_MODE_CTL,control);
	select=sunxi_read(d,SUNXI_POW_MODE_SEL)&~BIT(bank);
	if(uv<=1800000)select|=BIT(bank);
	sunxi_write(d,SUNXI_POW_MODE_SEL,select);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}

int sunxi_supply_enable(struct sunxi_pinctrl_data*d,unsigned bank){
	char name[16];
	regulator*supply;
	int disable_r,r;
	if(unlikely(!d||bank>=d->banks))return EINVAL;
	if(__atomic_load_n(&d->supply_checked[bank],__ATOMIC_ACQUIRE))return 0;
	if((r=mutex_lock(&d->supply_lock))!=0)return r;
	if(d->supply_checked[bank]){
		mutex_unlock(&d->supply_lock);
		return 0;
	}
	if((supply=d->supplies[bank])){
		r=sunxi_set_io_bias(d,bank,supply);
		if(!r)__atomic_store_n(&d->supply_checked[bank],true,__ATOMIC_RELEASE);
		mutex_unlock(&d->supply_lock);
		return r;
	}
	if(snprintf(name,sizeof(name),"vcc-p%c",(char)('a'+d->soc->base_bank+bank))>=(int)sizeof(name)){
		mutex_unlock(&d->supply_lock);
		return ENAMETOOLONG;
	}
	errno=0;
	supply=regulator_get(d->dev,name);
	if(!supply){
		r=errno?:EPROBE_DEFER;
		mutex_unlock(&d->supply_lock);
		return r;
	}
	if((r=regulator_enable(supply))!=0){
		regulator_put(supply);
		mutex_unlock(&d->supply_lock);
		return r;
	}
	if((r=sunxi_set_io_bias(d,bank,supply))!=0){
		disable_r=regulator_disable(supply);
		if(disable_r&&disable_r!=EPERM&&disable_r!=EALREADY)
			d->supplies[bank]=supply;
		else regulator_put(supply);
		mutex_unlock(&d->supply_lock);
		return r;
	}
	d->supplies[bank]=supply;
	__atomic_store_n(&d->supply_checked[bank],true,__ATOMIC_RELEASE);
	mutex_unlock(&d->supply_lock);
	return 0;
}

int sunxi_supply_scan(struct sunxi_pinctrl_data*d){
	char property[24];
	int count;
	if(unlikely(!d||!d->dev||!d->soc))return EINVAL;
	for(unsigned bank=0;bank<d->banks;bank++){
		if(snprintf(property,sizeof(property),"vcc-p%c-supply",(char)('a'+d->soc->base_bank+bank))>=(int)sizeof(property))
			return ENAMETOOLONG;
		count=of_count_u32(&d->dev->of,property);
		if(count==-FDT_ERR_NOTFOUND)d->supply_checked[bank]=true;
		else if(count!=1)return EINVAL;
	}
	return 0;
}

int sunxi_supply_release(struct sunxi_pinctrl_data*d){
	int first=0,r;
	if(!d)return EINVAL;
	if((r=mutex_lock(&d->supply_lock))!=0)return r;
	for(unsigned bank=d->banks;bank>0;bank--){
		unsigned index=bank-1U;
		regulator*supply=d->supplies[index];
		if(!supply)continue;
		r=regulator_disable(supply);
		if(r&&r!=EPERM&&r!=EALREADY){
			if(!first)first=r;
			continue;
		}
		regulator_put(supply);
		d->supplies[index]=NULL;
	}
	mutex_unlock(&d->supply_lock);
	return first;
}

static unsigned sunxi_debounce_div(uint64_t rate,uint64_t wanted,uint64_t*best_diff){
	uint64_t divided,diff;
	unsigned best=0;
	*best_diff=rate>wanted?rate-wanted:wanted-rate;
	for(unsigned div=1;div<8;div++){
		divided=rate>>div;
		diff=divided>wanted?divided-wanted:wanted-divided;
		if(diff<*best_diff){
			*best_diff=diff;
			best=div;
		}
	}
	return best;
}

int sunxi_setup_debounce(struct sunxi_pinctrl_data*d){
	uint64_t hosc_rate,losc_rate,wanted,hosc_diff,losc_diff;
	clk*hosc=NULL,*losc=NULL;
	uint32_t debounce,value;
	unsigned div,src;
	int count,r=0;
	if(unlikely(!d||!d->dev||!d->soc))return EINVAL;
	if(!d->soc->irq_banks)return 0;
	if(of_count_phandle_with_args(&d->dev->of,"clocks","#clock-cells")!=3)return 0;
	count=of_count_u32(&d->dev->of,"input-debounce");
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count<0||(unsigned)count<d->soc->irq_banks)return EINVAL;
	if(!(losc=clk_get(d->dev,"losc"))){
		r=errno?:EPROBE_DEFER;
		goto done;
	}
	if(!(hosc=clk_get(d->dev,"hosc"))){
		r=errno?:EPROBE_DEFER;
		goto done;
	}
	losc_rate=clk_get_rate(losc);
	hosc_rate=clk_get_rate(hosc);
	if(!losc_rate||!hosc_rate){
		r=ERANGE;
		goto done;
	}
	for(unsigned bank=0;bank<d->soc->irq_banks;bank++){
		unsigned candidate;
		if((r=of_read_u32_index(&d->dev->of,"input-debounce",(int)bank,&debounce))!=0)goto done;
		if(!debounce)continue;
		wanted=(UINT64_C(1000000)+(uint64_t)debounce/2U)/debounce;
		div=sunxi_debounce_div(losc_rate,wanted,&losc_diff);
		src=0;
		candidate=sunxi_debounce_div(hosc_rate,wanted,&hosc_diff);
		if(hosc_diff<losc_diff){
			div=candidate;
			src=1;
		}
		value=src|(div<<4);
		sunxi_write(d,SUNXI_IRQ_DEBOUNCE+sunxi_irq_hw_bank(d,bank)*SUNXI_IRQ_BANK_SIZE,value);
	}
done:
	clk_put(hosc);
	clk_put(losc);
	return r;
}

int sunxi_gpio_request(gpio_chip*chip,unsigned offset){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	if(!d||offset>=chip->ngpio||!sunxi_pin_valid(d,offset))return EINVAL;
	return sunxi_supply_enable(d,sunxi_bank(offset));
}

void sunxi_gpio_free(gpio_chip*chip,unsigned offset){
	(void)chip;
	(void)offset;
}

int sunxi_gpio_direction(gpio_chip*chip,unsigned offset){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	uint32_t mux;
	if(!d||offset>=chip->ngpio||!sunxi_pin_valid(d,offset))return EINVAL;
	mux=sunxi_mux_read(d,offset);
	if(mux==0)return GPIO_DIRECTION_INPUT;
	if(mux==1)return GPIO_DIRECTION_OUTPUT;
	return ENOTSUP;
}

int sunxi_gpio_input(gpio_chip*chip,unsigned offset){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	if(!d||offset>=chip->ngpio||!sunxi_pin_valid(d,offset))return EINVAL;
	sunxi_mux_write(d,offset,0);
	return 0;
}

int sunxi_gpio_output(gpio_chip*chip,unsigned offset,bool value){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	unsigned pin;
	uint32_t off,v;
	uintn_t flags;
	if(!d||offset>=chip->ngpio||!sunxi_pin_valid(d,offset))return EINVAL;
	pin=sunxi_pin(offset);
	off=sunxi_bank(offset)*SUNXI_BANK_SIZE+SUNXI_DATA;
	flags=spinlock_lock_irqsave(&d->lock);
	v=sunxi_read(d,off);
	v=value?(v|BIT(pin)):(v&~BIT(pin));
	sunxi_write(d,off,v);
	sunxi_mux_write_locked(d,offset,1);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}

int sunxi_gpio_get(gpio_chip*chip,unsigned offset){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	const sunxi_irq_entry*entry;
	unsigned pin;
	uint32_t value;
	uintn_t flags;
	if(!d||offset>=chip->ngpio||!sunxi_pin_valid(d,offset))return EINVAL;
	pin=sunxi_pin(offset);
	entry=sunxi_irq_by_pin(d,offset);
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->soc->irq_read_needs_mux&&entry&&sunxi_mux_read(d,offset)==entry->mux){
		sunxi_mux_write_locked(d,offset,0);
		value=sunxi_read(d,sunxi_bank(offset)*SUNXI_BANK_SIZE+SUNXI_DATA);
		sunxi_mux_write_locked(d,offset,entry->mux);
	}else value=sunxi_read(d,sunxi_bank(offset)*SUNXI_BANK_SIZE+SUNXI_DATA);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return !!(value&BIT(pin));
}

int sunxi_gpio_set(gpio_chip*chip,unsigned offset,bool value){
	struct sunxi_pinctrl_data*d=gpiochip_get_data(chip);
	unsigned pin;
	uint32_t off,v;
	uintn_t flags;
	if(!d||offset>=chip->ngpio||!sunxi_pin_valid(d,offset))return EINVAL;
	pin=sunxi_pin(offset);
	off=sunxi_bank(offset)*SUNXI_BANK_SIZE+SUNXI_DATA;
	flags=spinlock_lock_irqsave(&d->lock);
	v=sunxi_read(d,off);
	v=value?(v|BIT(pin)):(v&~BIT(pin));
	sunxi_write(d,off,v);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}
