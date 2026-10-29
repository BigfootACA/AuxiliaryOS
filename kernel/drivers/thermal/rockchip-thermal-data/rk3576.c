/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"variants.h"

static const tsadc_point rk3588_table[]={
	{0,-40000},{215,-40000},{285,25000},{350,85000},{395,125000},
	{0x1ff,125000},
};

const tsadc_variant rk3576_data=TSADC_VARIANT_TRIM(
	0,6,false,1,TSADC_INIT_V8,TSADC_CONTROL_V4,TSADC_IRQ_V4,true,923,
	TSADC_TABLE(rk3588_table,0x1ff,TSADC_INCREMENT)
);

REGISTER_TSADC_VARIANT(rk3576_data);
