/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_SMBIOS_DT_H
#define KERNEL_FIRMWARE_SMBIOS_DT_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define SMBIOS_DT_LIMIT (1024U*1024U)

typedef struct smbios_dt_result{
	uint8_t*data;
	size_t size;
	uint8_t version[3];
}smbios_dt_result;

// where the large working buffers of a build come from, from the heap unless overridden
extern void*smbios_dt_alloc(size_t size);
extern void smbios_dt_free(void*buffer);
/* Outputs are committed only on success; the caller frees result.data. */
extern int smbios_dt_build(const void*dt,size_t size,const void*root,const char*board,
	const void*baseline,size_t baseline_size,smbios_dt_result*result,char*error,size_t error_size);
extern int smbios_dt_match(const void*dt,size_t size,const void*root,const char*board,int*rank);
extern const void*smbios_dt_select(const void*data,size_t size,const void*root,const char*board,bool*by_board);
extern int smbios_dt_validate(const void*data,size_t size);
extern int smbios_generate_records(const void*tree,uint8_t**data,size_t*size);
extern int smbios_description_load(const char*path);
extern int smbios_description_clear(void);
extern int smbios_description_start(void);

#endif
