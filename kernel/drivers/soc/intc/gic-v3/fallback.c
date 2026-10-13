/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "gic-v3"
#include"gic-v3-internal.h"

int gic_v3_probe(device*dev){
	(void)dev;
	return ENOTSUP;
}

int gic_v3_lpi_prepare(gic_v3*gic){
	(void)gic;
	return ENOTSUP;
}

int gic_v3_lpi_set_enabled(gic_v3*gic,uint32_t intid,bool enabled){
	(void)gic,(void)intid,(void)enabled;
	return ENOTSUP;
}

int gic_v3_collection_target(gic_v3*gic,unsigned cpu_index,bool physical,uint64_t*target){
	(void)gic,(void)cpu_index,(void)physical,(void)target;
	return ENOTSUP;
}

irq_domain*gic_v3_irq_domain(gic_v3*gic){
	(void)gic;
	return NULL;
}

unsigned gic_v3_lpi_id_bits(gic_v3*gic){
	(void)gic;
	return 0;
}
