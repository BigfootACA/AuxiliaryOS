// SPDX-License-Identifier: GPL-2.0
#include"qcom-edp.h"
#include<kernel/mm/mmio.h>

bool edp_region_valid(const edp_region*region,unsigned offset){
	return region&&region->base&&offset<=region->length&&region->length-offset>=sizeof(uint32_t);
}

void edp_write(const edp_region*region,unsigned offset,uint32_t value){
	mmio_write32(region->base+offset,value);
}

uint32_t edp_read(const edp_region*region,unsigned offset){
	return mmio_read32(region->base+offset);
}
