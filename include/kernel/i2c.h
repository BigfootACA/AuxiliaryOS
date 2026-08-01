/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-style I2C core interfaces
 *
 */

#ifndef _KERNEL_I2C_H
#define _KERNEL_I2C_H
#ifdef __cplusplus
extern "C"{
#endif

#define I2C_M_RD       0x0001
#define I2C_M_TEN      0x0010
#define I2C_M_RECV_LEN 0x0400
#define I2C_M_NO_RD_ACK 0x0800
#define I2C_M_IGNORE_NAK 0x1000
#define I2C_M_REV_DIR_ADDR 0x2000
#define I2C_M_NOSTART  0x4000
#define I2C_M_STOP     0x8000

#define I2C_FUNC_I2C                 BIT(0)
#define I2C_FUNC_SMBUS_BYTE          BIT(1)
#define I2C_FUNC_SMBUS_BYTE_DATA     BIT(2)
#define I2C_FUNC_SMBUS_WORD_DATA     BIT(3)

#define I2C_NAME_SIZE 64

#define I2C_SMBUS_WRITE 0
#define I2C_SMBUS_READ  1

typedef struct i2c_msg i2c_msg;
typedef struct i2c_algorithm i2c_algorithm;
typedef struct i2c_adapter i2c_adapter;
typedef struct i2c_client i2c_client;
typedef struct i2c_driver i2c_driver;
typedef struct i2c_device_id i2c_device_id;

#if defined(HAVE_uint8_t)&&defined(HAVE_uint16_t)
struct i2c_msg{
	uint16_t addr;
	uint16_t flags;
	uint16_t len;
	uint8_t*buf;
};
#define HAVE_i2c_msg
#endif

#if defined(HAVE_i2c_msg)&&defined(HAVE_uint32_t)
struct i2c_algorithm{
	int(*master_xfer)(i2c_adapter*adap,i2c_msg*msgs,int num);
	uint32_t(*functionality)(i2c_adapter*adap);
};
#define HAVE_i2c_algorithm
#endif

#if defined(HAVE_i2c_algorithm)&&defined(HAVE_mutex)
struct i2c_adapter{
	char name[I2C_NAME_SIZE];
	int nr;
	const i2c_algorithm*algo;
	void*algo_data;
	device*dev;
	of_node*of_node;
	mutex bus_lock;
	i2c_adapter*next;
	bool registered;
};
#define HAVE_i2c_adapter
#endif

#if defined(HAVE_uintptr_t)
struct i2c_device_id{
	char name[I2C_NAME_SIZE];
	uintptr_t driver_data;
};
#define HAVE_i2c_device_id
#endif

#if defined(HAVE_i2c_adapter)&&defined(HAVE_i2c_device_id)
struct i2c_client{
	char name[I2C_NAME_SIZE];
	uint16_t addr;
	uint16_t flags;
	i2c_adapter*adapter;
	of_node of_node;
	i2c_driver*driver;
	const i2c_device_id*id;
	const of_match*of_match;
	void*data;
	i2c_client*next;
	bool registered;
	bool probing;
	bool allocated;
};
#define HAVE_i2c_client

typedef int(*i2c_probe_fn)(i2c_client*client,const i2c_device_id*id);
typedef void(*i2c_remove_fn)(i2c_client*client);
struct i2c_driver{
	char name[I2C_NAME_SIZE];
	const i2c_device_id*id_table;
	const of_match*of_match_table;
	i2c_probe_fn probe;
	i2c_remove_fn remove;
	i2c_driver*next;
	bool registered;
};
#define HAVE_i2c_driver
#endif

#if defined(HAVE_i2c_adapter)
extern int i2c_add_adapter(i2c_adapter*adap);
extern int i2c_del_adapter(i2c_adapter*adap);
extern uint32_t i2c_get_functionality(i2c_adapter*adap);
#endif
#if defined(HAVE_i2c_msg)
extern int i2c_transfer(i2c_adapter*adap,i2c_msg*msgs,int num);
#endif
#if defined(HAVE_i2c_client)
extern int i2c_register_client(i2c_client*client);
extern int i2c_unregister_client(i2c_client*client);
extern int i2c_register_driver(i2c_driver*driver);
extern int i2c_unregister_driver(i2c_driver*driver);
extern i2c_client*i2c_new_client_device(i2c_adapter*adap,const char*name,uint16_t addr);
extern i2c_client*i2c_find_client(i2c_adapter*adap,uint16_t addr);
#endif

extern int i2c_smbus_read_byte(i2c_client*client);
extern int i2c_smbus_write_byte(i2c_client*client,uint8_t value);
extern int i2c_smbus_read_byte_data(i2c_client*client,uint8_t command);
extern int i2c_smbus_write_byte_data(i2c_client*client,uint8_t command,uint8_t value);
extern int i2c_smbus_read_word_data(i2c_client*client,uint8_t command);
extern int i2c_smbus_write_word_data(i2c_client*client,uint8_t command,uint16_t value);
extern int i2c_dummy_register(void);
extern int i2c_selftest(void);

#ifdef __cplusplus
}
#endif
#endif
