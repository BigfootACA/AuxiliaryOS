/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_EDAC_QCOM_LLCC_IO_H
#define KERNEL_DRIVERS_SOC_EDAC_QCOM_LLCC_IO_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/qcom/llcc.h>

static inline bool llcc_edac_region_has(const llcc_mmio_region*region,size_t offset,size_t length){
	return region&&region->base&&offset<=region->size&&
		length<=region->size-offset;
}

static inline int llcc_edac_read(const llcc_mmio_region*region,size_t offset,uint32_t*value){
	if(unlikely(!value||!llcc_edac_region_has(region,offset,sizeof(*value))))
		return ERANGE;
	*value=mmio_read32(region->base+offset);
	return 0;
}

static inline int llcc_edac_write(const llcc_mmio_region*region,size_t offset,uint32_t value){
	if(unlikely(!llcc_edac_region_has(region,offset,sizeof(value))))return ERANGE;
	mmio_write32(region->base+offset,value);
	return 0;
}

static inline int llcc_edac_update(const llcc_mmio_region*region,size_t offset,uint32_t mask,uint32_t value){
	uint32_t old,updated;
	CHKRET(llcc_edac_read(region,offset,&old));
	updated=(old&~mask)|(value&mask);
	if(updated==old)return 0;
	return llcc_edac_write(region,offset,updated);
}

#endif
