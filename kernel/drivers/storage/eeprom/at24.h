/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * AT24-compatible serial EEPROM interface
 */

#ifndef _DRIVERS_STORAGE_EEPROM_AT24_H
#define _DRIVERS_STORAGE_EEPROM_AT24_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

#ifdef __cplusplus
extern "C"{
#endif

struct i2c_client;

extern size_t at24_size(struct i2c_client*client);
extern size_t at24_page_size(struct i2c_client*client);
extern bool at24_is_readonly(struct i2c_client*client);
extern int at24_read(struct i2c_client*client,uint32_t offset,void*buf,size_t len);
extern int at24_write(struct i2c_client*client,uint32_t offset,const void*buf,size_t len);
extern int at24_register_driver(void);
extern int at24_unregister_driver(void);

#ifdef __cplusplus
}
#endif

#endif
