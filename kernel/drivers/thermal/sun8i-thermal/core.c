/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner THS thermal sensors, based on Linux sun8i_thermal.c. */

#define TAG "sun8i-ths"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/core/regmap.h>
#include<kernel/storage/eeprom.h>
#include<kernel/sensors/thermal.h>
#include"sun8i-thermal.h"

#define THS_MAX_SENSORS             4U
#define THS_TEMP_MASK               0xfffU
#define THS_CALIBRATE_DEFAULT       0x800

#define SUN8I_THS_CTRL0             0x00U
#define SUN8I_THS_CTRL2             0x40U
#define SUN8I_THS_IC                0x44U
#define SUN8I_THS_IS                0x48U
#define SUN8I_THS_MFC               0x70U
#define SUN8I_THS_TEMP_CALIB        0x74U
#define SUN8I_THS_TEMP_DATA         0x80U

#define SUN50I_H6_THS_ENABLE        0x04U
#define SUN50I_H6_THS_PC            0x08U
#define SUN50I_H6_THS_DIC           0x10U
#define SUN50I_H6_THS_DIS           0x20U
#define SUN50I_H6_THS_MFC           0x30U
#define SUN50I_H6_THS_TEMP_CALIB    0xa0U
#define SUN50I_H6_THS_TEMP_DATA     0xc0U

#define THS_FILTER_ENABLE           BIT(2)
#define THS_FILTER_TYPE_4           1U
#define THS_H616_SRAM_OFFSET_ENABLE BIT(16)

static inline uint32_t ths_sensor_mask(const sun8i_ths*ths){
	return (uint32_t)(BIT(ths->variant->sensors)-1U);
}

static inline uint32_t ths_read(sun8i_ths*ths,unsigned offset){
	return mmio_read32(ths->base+offset);
}

static inline void ths_write(sun8i_ths*ths,unsigned offset,uint32_t value){
	mmio_write32(ths->base+offset,value);
}

static void ths_update_bits(
	sun8i_ths*ths,unsigned offset,uint32_t mask,uint32_t value
){
	uint32_t current=ths_read(ths,offset);
	ths_write(ths,offset,(current&~mask)|(value&mask));
}

static uint16_t ths_get_le16(const uint8_t*data,size_t word){
	return (uint16_t)data[word*2U]|(uint16_t)data[word*2U+1U]<<8U;
}

int ths_calc_linear(sun8i_ths*ths,unsigned channel,uint32_t code){
	int64_t temperature;
	(void)channel;
	temperature=(int64_t)ths->variant->offset-
		(int64_t)code*ths->variant->scale/10;
	if(temperature<INT_MIN)return INT_MIN;
	if(temperature>INT_MAX)return INT_MAX;
	return (int)temperature;
}

int ths_calc_h5(sun8i_ths*ths,unsigned channel,uint32_t code){
	(void)ths;
	if(code>=0x500U)return (int)(-(int64_t)1191*code/10+223000);
	if(!channel)return (int)(-(int64_t)1452*code/10+259000);
	return (int)(-(int64_t)1590*code/10+276000);
}

static int ths_get_temperature(
	thermal_device*thermal,unsigned channel,int*temperature
){
	sun8i_ths*ths=thermal?thermal->private:NULL;
	unsigned base;
	uint32_t code;
	int value;
	if(unlikely(!ths||!temperature))return EINVAL;
	if(channel>=ths->variant->sensors)return EINVAL;
	base=ths->variant->new_layout?SUN50I_H6_THS_TEMP_DATA:
		SUN8I_THS_TEMP_DATA;
	code=ths_read(ths,base+channel*sizeof(uint32_t))&THS_TEMP_MASK;
	if(!code)return EAGAIN;
	value=ths->variant->calc(ths,channel,code);
	if((ths->variant->ft_deviation>0&&
	value>INT_MAX-ths->variant->ft_deviation)||
	(ths->variant->ft_deviation<0&&
	value<INT_MIN-ths->variant->ft_deviation))return ERANGE;
	*temperature=value+ths->variant->ft_deviation;
	return 0;
}

static const thermal_ops ths_thermal_ops={.get_temp=ths_get_temperature};

static int ths_calibrate_old(sun8i_ths*ths,const uint8_t*data,size_t length){
	if(length<(size_t)ths->variant->sensors*sizeof(uint16_t)||!(ths_get_le16(data,0)&THS_TEMP_MASK))return EINVAL;
	for(unsigned i=0;i<ths->variant->sensors;i++){
		unsigned shift=(i&1U)*16U;
		uint32_t mask=THS_TEMP_MASK<<shift;
		uint32_t value=(uint32_t)(ths_get_le16(data,i)&THS_TEMP_MASK)<<shift;
		ths_update_bits(ths,SUN8I_THS_TEMP_CALIB+(i/2U)*4U,mask,value);
	}
	return 0;
}

static int ths_calibrate_new(sun8i_ths*ths,const uint8_t*data,size_t length){
	size_t words=MIN((size_t)ths->variant->sensors+1U,(size_t)4U);
	int factory_temperature;
	if(length<words*sizeof(uint16_t)||!(ths_get_le16(data,0)&THS_TEMP_MASK))return EINVAL;
	factory_temperature=(ths_get_le16(data,0)&THS_TEMP_MASK)*100;
	for(unsigned i=0;i<ths->variant->sensors;i++){
		uint32_t sensor_code;
		unsigned shift=(i&1U)*16U;
		int sensor_temperature,calibration;
		if(i==3U)sensor_code=(ths_get_le16(data,1)>>12U)|
			((uint32_t)ths_get_le16(data,2)>>12U)<<4U|
			((uint32_t)ths_get_le16(data,3)>>12U)<<8U;
		else sensor_code=ths_get_le16(data,(size_t)i+1U)&THS_TEMP_MASK;
		sensor_temperature=ths->variant->calc(ths,i,sensor_code);
		calibration=THS_CALIBRATE_DEFAULT-
			(sensor_temperature-factory_temperature)*10/
			ths->variant->scale;
		if(calibration<0||calibration>(int)THS_TEMP_MASK){
			dev_warn(ths->dev,"sensor %u calibration is out of range",i);
			continue;
		}
		ths_update_bits(ths,SUN50I_H6_THS_TEMP_CALIB+(i/2U)*4U,THS_TEMP_MASK<<shift,(uint32_t)calibration<<shift);
	}
	return 0;
}

static int ths_calibrate(sun8i_ths*ths){
	nvmem_cell*cell;
	uint8_t*data;
	size_t length;
	int r;
	errno=0,cell=nvmem_cell_get(ths->dev,"calibration");
	if(!cell){
		r=errno;
		if(r==EPROBE_DEFER)return r;
		if(r&&r!=ENOENT&&r!=ENODEV)
			dev_warn(ths->dev,"calibration cell is unavailable: %s",strerror(r));
		errno=0;
		return 0;
	}
	data=nvmem_cell_read(cell,&length);
	if(!data){
		r=errno;
		if(!r)r=EIO;
	}
	else{
		r=ths->variant->new_layout?ths_calibrate_new(ths,data,length):
			ths_calibrate_old(ths,data,length);
		if(r==EINVAL){
			dev_warn(ths->dev,"ignoring invalid calibration data");
			r=0;
		}
	}
	free(data);
	nvmem_cell_put(cell);
	return r;
}

static int ths_sram_prepare(sun8i_ths*ths){
	int r;
	if(!ths->variant->needs_sram)return 0;
	errno=0,ths->sram=syscon_regmap_lookup_by_phandle(ths->dev,"allwinner,sram");
	if(!ths->sram){
		r=errno;
		if(!r)r=EPROBE_DEFER;
		return r;
	}
	if((r=regmap_read(ths->sram,0,&ths->sram_saved))!=0)return r;
	if((r=regmap_clear_bits(ths->sram,0,THS_H616_SRAM_OFFSET_ENABLE))!=0)return r;
	ths->sram_changed=true;
	return 0;
}

static void ths_sram_restore(sun8i_ths*ths){
	if(!ths||!ths->sram_changed)return;
	(void)regmap_update_bits(ths->sram,0,THS_H616_SRAM_OFFSET_ENABLE,ths->sram_saved&THS_H616_SRAM_OFFSET_ENABLE);
	ths->sram_changed=false;
}

static void ths_irq_ack(sun8i_ths*ths){
	unsigned status_reg=ths->variant->new_layout?SUN50I_H6_THS_DIS:
		SUN8I_THS_IS;
	uint32_t status=ths_read(ths,status_reg);
	for(unsigned i=0;i<ths->variant->sensors;i++){
		uint32_t bit=ths->variant->new_layout?BIT(i):BIT(i+8U);
		if(status&bit)ths_write(ths,status_reg,bit);
	}
}

static bool ths_irq_handler(unsigned irq,void*arg){
	sun8i_ths*ths=arg;
	(void)irq;
	if(unlikely(!ths))return false;
	ths_irq_ack(ths);
	return true;
}

static int ths_hw_init(sun8i_ths*ths){
	uint32_t sensors=ths_sensor_mask(ths);
	int r;
	if(ths->variant->new_layout){
		if((r=ths_sram_prepare(ths))!=0)return r;
		ths_write(ths,SUN8I_THS_CTRL0,47U|(479U<<16U));
		ths_write(ths,SUN50I_H6_THS_MFC,THS_FILTER_ENABLE|THS_FILTER_TYPE_4);
		ths_write(ths,SUN50I_H6_THS_PC,365U<<12U);
		ths_write(ths,SUN50I_H6_THS_ENABLE,sensors);
		ths_write(ths,SUN50I_H6_THS_DIC,sensors);
	}else{
		ths_write(ths,SUN8I_THS_MFC,THS_FILTER_ENABLE|THS_FILTER_TYPE_4);
		ths_write(ths,SUN8I_THS_IC,365U<<12U|sensors<<8U);
		ths_write(ths,SUN8I_THS_CTRL0,479U);
		ths_write(ths,SUN8I_THS_CTRL2,479U<<16U|sensors);
	}
	ths->initialized=true;
	return 0;
}

static void ths_hw_stop(sun8i_ths*ths){
	if(!ths||!ths->initialized)return;
	if(ths->variant->new_layout){
		ths_write(ths,SUN50I_H6_THS_DIC,0);
		ths_write(ths,SUN50I_H6_THS_ENABLE,0);
	}else{
		ths_write(ths,SUN8I_THS_IC,0);
		ths_write(ths,SUN8I_THS_CTRL2,0);
	}
	ths_irq_ack(ths);
	ths->initialized=false;
}

static void ths_release_resources(sun8i_ths*ths){
	if(!ths)return;
	ths_hw_stop(ths);
	ths_sram_restore(ths);
	if(ths->mod_clock_on)
		clk_disable_unprepare(ths->mod_clock),ths->mod_clock_on=false;
	clk_put(ths->mod_clock),ths->mod_clock=NULL;
	if(ths->bus_clock_on)
		clk_disable_unprepare(ths->bus_clock),ths->bus_clock_on=false;
	clk_put(ths->bus_clock),ths->bus_clock=NULL;
	if(ths->reset_deasserted)
		(void)reset_control_assert(ths->reset),ths->reset_deasserted=false;
	reset_control_put(ths->reset),ths->reset=NULL;
	ths->sram=NULL;
}

static int ths_get_resources(sun8i_ths*ths){
	int r;
	if(ths->variant->has_bus_clock_reset){
		ths->reset=reset_control_get(ths->dev,NULL);
		if(!ths->reset){
			r=errno;
			if(!r)r=EPROBE_DEFER;
			return r;
		}
		if((r=reset_control_deassert(ths->reset))!=0)return r;
		ths->reset_deasserted=true;
		ths->bus_clock=clk_get(ths->dev,"bus");
		if(!ths->bus_clock){
			r=errno;
			if(!r)r=EPROBE_DEFER;
			return r;
		}
		if((r=clk_prepare_enable(ths->bus_clock))!=0)return r;
		ths->bus_clock_on=true;
	}
	if(ths->variant->has_mod_clock){
		ths->mod_clock=clk_get(ths->dev,"mod");
		if(!ths->mod_clock){
			r=errno;
			if(!r)r=EPROBE_DEFER;
			return r;
		}
		if((r=clk_prepare_enable(ths->mod_clock))!=0)return r;
		ths->mod_clock_on=true;
		if((r=clk_set_rate(ths->mod_clock,24000000))!=0)return r;
	}
	return 0;
}

static int ths_unregister_irq(sun8i_ths*ths){
	int r;
	if(!ths||!ths->irq_registered)return 0;
	if((r=irq_unregister_handler(ths->irq,ths_irq_handler,ths))!=0&&r!=ENOENT)
		return r;
	ths->irq_registered=false;
	return 0;
}

int ths_probe(device*dev){
	sun8i_ths*ths;
	irq_type type;
	uint64_t required;
	int r,cleanup_r;
	if(unlikely(!dev||!(ths=dev->data)||!dev->res||!dev->of.match||!(ths->variant=dev->of.match->data)))return ENODEV;
	if(unlikely(!ths->variant->sensors||ths->variant->sensors>THS_MAX_SENSORS||!ths->variant->calc))return ENODEV;
	required=(ths->variant->new_layout?SUN50I_H6_THS_TEMP_DATA:
		SUN8I_THS_TEMP_DATA)+(uint64_t)ths->variant->sensors*4U;
	if(dev->res->length<required||dev->res->length>SIZE_MAX)return ERANGE;
	ths->dev=dev,ths->base=(uint8_t*)(uintptr_t)dev->res->base;
	ths->length=(size_t)dev->res->length;
	if((r=ths_get_resources(ths))!=0)goto fail;
	if((r=ths_calibrate(ths))!=0)goto fail;
	if((r=ths_hw_init(ths))!=0)goto fail;
	ths->thermal=(thermal_device){
		.name=dev->id,
		.dev=dev,
		.ops=&ths_thermal_ops,
		.private=ths,
		.channel_base=0,
		.channels=ths->variant->sensors,
	};
	if((r=thermal_device_register(&ths->thermal))!=0)goto fail;
	if((r=of_irq_get(&dev->of,0,&ths->irq,&type))!=0)goto fail;
	ths_irq_ack(ths);
	if((r=irq_register(ths->irq,ths_irq_handler,ths,"sun8i-ths"))!=0)
		goto fail;
	ths->irq_registered=true;
	dev_info(dev,"Allwinner THS (%u channel%s%s)",ths->variant->sensors,ths->variant->sensors==1?"":"s",ths->variant->new_layout?", H6 layout":"");
	return 0;
fail:
	if(ths->thermal.registered&&(cleanup_r=thermal_device_unregister(&ths->thermal))!=0)return cleanup_r;
	if((cleanup_r=ths_unregister_irq(ths))!=0)return cleanup_r;
	ths_release_resources(ths);
	return r;
}

int ths_remove(device*dev){
	sun8i_ths*ths=dev?dev->data:NULL;
	int r;
	if(unlikely(!ths||ths->dev!=dev))return EINVAL;
	if(ths->thermal.registered&&(r=thermal_device_unregister(&ths->thermal))!=0)return r;
	ths_hw_stop(ths);
	if((r=ths_unregister_irq(ths))!=0)return r;
	ths_release_resources(ths);
	return 0;
}
