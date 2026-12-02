/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stdbool.h>
#include<stdint.h>
#include<libfdt.h>
#include<kernel/core/sections.h>
#include<kernel/firmware/machine.h>
#include<kernel/firmware/smbios-dt.h>

extern const uint8_t smbios_embedded_data[];
extern const uint64_t smbios_embedded_size;

static const void*selected;
static bool chosen;

/* Selection depends only on the boot FDT, so a racing caller picks the same one. */
const void*machine_description(void){
	if(__atomic_load_n(&chosen,__ATOMIC_ACQUIRE))
		return __atomic_load_n(&selected,__ATOMIC_ACQUIRE);
	const void*dt=smbios_dt_select(smbios_embedded_data,smbios_embedded_size,fdt_address);
	__atomic_store_n(&selected,dt,__ATOMIC_RELEASE);
	__atomic_store_n(&chosen,true,__ATOMIC_RELEASE);
	return dt;
}

int machine_description_node(const char*path){
	const void*dt=machine_description();
	if(!dt)return -FDT_ERR_NOTFOUND;
	if(!path)return -FDT_ERR_BADPATH;
	return fdt_path_offset(dt,path);
}
