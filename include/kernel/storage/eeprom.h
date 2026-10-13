/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_EEPROM_H
#define _KERNEL_EEPROM_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>

typedef struct eeprom_device eeprom_device;
typedef struct eeprom_ops eeprom_ops;
typedef struct nvmem_cell nvmem_cell;
typedef struct device device;
typedef union of_node of_node;
struct eeprom_ops{
	int(*read)(eeprom_device*eeprom,uint32_t offset,void*buf,size_t len);
	int(*write)(eeprom_device*eeprom,uint32_t offset,const void*buf,size_t len);
};
struct eeprom_device{
	const char*name;
	device*dev;
	const eeprom_ops*ops;
	void*priv;
	void*of_fdt;
	int of_node;
	uint32_t size;
	uint32_t write_size;
	bool read_only;
	mutex lock;
	eeprom_device*next;
	unsigned users;
	bool registered;
	bool of_node_valid;
};

extern int eeprom_register_device(eeprom_device*eeprom);
extern int eeprom_unregister_device(eeprom_device*eeprom);
extern eeprom_device*eeprom_get(const char*name);
extern int eeprom_read(eeprom_device*eeprom,uint32_t offset,void*buf,size_t len);
extern int eeprom_write(eeprom_device*eeprom,uint32_t offset,const void*buf,size_t len);

extern nvmem_cell*of_nvmem_cell_get(of_node*consumer,const char*name);
extern nvmem_cell*of_nvmem_cell_get_index(of_node*consumer,unsigned index);
extern nvmem_cell*nvmem_cell_get(device*consumer,const char*name);
extern nvmem_cell*nvmem_cell_get_index(device*consumer,unsigned index);
extern void nvmem_cell_put(nvmem_cell*cell);
extern size_t nvmem_cell_size(const nvmem_cell*cell);
/* The caller owns the buffer returned by nvmem_cell_read(). */
extern void*nvmem_cell_read(nvmem_cell*cell,size_t*len);
extern int nvmem_cell_read_buf(nvmem_cell*cell,void*buf,size_t len);
extern int nvmem_cell_write(nvmem_cell*cell,const void*buf,size_t len);
extern int nvmem_cell_read_u8(device*consumer,const char*name,uint8_t*value);
extern int nvmem_cell_read_u16(device*consumer,const char*name,uint16_t*value);
extern int nvmem_cell_read_u32(device*consumer,const char*name,uint32_t*value);
extern int nvmem_cell_read_u64(device*consumer,const char*name,uint64_t*value);
extern int nvmem_cell_read_variable_le_u32(
	device*consumer,const char*name,uint32_t*value
);
extern int nvmem_cell_read_variable_le_u64(
	device*consumer,const char*name,uint64_t*value
);

#endif
