/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_THERMAL_ROCKCHIP_THERMAL_DATA_VARIANTS_H
#define KERNEL_DRIVERS_THERMAL_ROCKCHIP_THERMAL_DATA_VARIANTS_H

#include"../rockchip-thermal/rockchip-tsadc.h"

#define TSADC_TABLE(_name,_mask,_sort) \
	{(_name),ARRAY_SIZE(_name),(_mask),(_sort)}
#define TSADC_VARIANT(_off,_num,_grf,_mode,_init,_ctl,_irq,_new,_table) \
	{(_off),(_num),(_grf),(_new),(_mode),0,95000,(_init),(_ctl),(_irq),0,_table}
#define TSADC_VARIANT_TRIM(_off,_num,_grf,_mode,_init,_ctl,_irq,_new,_slope,_table) \
	{(_off),(_num),(_grf),(_new),(_mode),0,95000,(_init),(_ctl),(_irq),(_slope),_table}

#define REGISTER_TSADC_VARIANT(_variant) \
	INITDATA(tsadc_variant_##_variant,INITDATA_TSADC_VARIANT,&(_variant))

#endif
