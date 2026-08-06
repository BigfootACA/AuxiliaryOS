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
#include<kernel/task.h>
#include<kernel/sync.h>

typedef struct eeprom_device eeprom_device;
typedef struct eeprom_ops eeprom_ops;
struct eeprom_ops{
	int(*read)(eeprom_device*eeprom,uint32_t offset,void*buf,size_t len);
	int(*write)(eeprom_device*eeprom,uint32_t offset,const void*buf,size_t len);
};
struct eeprom_device{
	const char*name;
	const eeprom_ops*ops;
	void*priv;
	uint32_t size;
	uint32_t write_size;
	bool read_only;
	mutex lock;
	eeprom_device*next;
	bool registered;
};

int eeprom_register_device(eeprom_device*eeprom);
int eeprom_unregister_device(eeprom_device*eeprom);
eeprom_device*eeprom_get(const char*name);
int eeprom_read(eeprom_device*eeprom,uint32_t offset,void*buf,size_t len);
int eeprom_write(eeprom_device*eeprom,uint32_t offset,const void*buf,size_t len);

#endif
