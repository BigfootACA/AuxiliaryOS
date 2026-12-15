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
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<linux/i2c.h>
#include<kernel/core/of.h>
#include<kernel/task/sync.h>
#ifdef __cplusplus
extern "C"{
#endif

#define I2C_NAME_SIZE 64
#define I2C_CLIENT_PEC 0x0004

typedef struct i2c_msg i2c_msg;
typedef struct i2c_algorithm i2c_algorithm;
typedef struct i2c_adapter i2c_adapter;
typedef struct i2c_client i2c_client;
typedef struct i2c_device i2c_device;
typedef struct i2c_remote_connection i2c_remote_connection;
typedef struct i2c_driver i2c_driver;
typedef struct i2c_device_id i2c_device_id;
typedef struct i2c_mux i2c_mux;
typedef struct device device;
typedef void(*i2c_adapter_release_fn)(i2c_adapter*adap);
typedef int(*i2c_mux_select_fn)(i2c_mux*mux,unsigned channel);
typedef int(*i2c_mux_deselect_fn)(i2c_mux*mux,unsigned channel);

#define HAVE_i2c_msg

#if defined(HAVE_i2c_msg)&&defined(HAVE_uint32_t)
struct i2c_algorithm{
	int(*master_xfer)(i2c_adapter*adap,i2c_msg*msgs,int num,int*done);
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
	completion transfer_idle;
	i2c_adapter*next;
	int retries;
	unsigned timeout_ms;
	unsigned users;
	unsigned transfer_users;
	i2c_adapter_release_fn release;
	bool registered;
	bool unregistering;
	task *remove_task;
	bool release_pending;
	bool release_ready;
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
	device *dev;
	unsigned int owned_users;
	i2c_driver*driver;
	const i2c_device_id*id;
	const of_match*of_match;
	void*data;
	i2c_client*next;
	bool registered;
	bool probing;
	bool allocated;
	bool deferred;
	/* Published, but its first bind attempt has not finished. */
	bool settling;
	bool absent;
};
#define HAVE_i2c_client

/* A functional driver owns this handle until its users are quiescent. */
struct i2c_device {
	device *dev;
	i2c_client *client;
};

#define HAVE_i2c_device

typedef int(*i2c_probe_fn)(i2c_client*client,const i2c_device_id*id);
typedef int(*i2c_remove_fn)(i2c_client*client);
struct i2c_driver{
	char name[I2C_NAME_SIZE];
	const struct driver_acpi_ops*acpi;
	const i2c_device_id*id_table;
	const of_match*of_match_table;
	i2c_probe_fn probe;
	i2c_remove_fn remove;
	i2c_driver*next;
	bool registered;
	/* Optional fixed client address. Zero leaves ID and OF matching unrestricted. */
	unsigned int probe_addr;
};
#define HAVE_i2c_driver
#endif

#if defined(HAVE_i2c_adapter)
struct i2c_mux{
	i2c_adapter*parent;
	i2c_mux_select_fn select;
	i2c_mux_deselect_fn deselect;
	void*priv;
	mutex lock;
	i2c_adapter**adapters;
	unsigned channels;
	unsigned created;
};
#define HAVE_i2c_mux
#endif

#if defined(HAVE_i2c_adapter)
/* Enumeration errors may leave an owned adapter registered when teardown is
 * busy; callers retain it and must retry i2c_del_adapter(). */
extern int i2c_add_adapter(i2c_adapter*adap);
extern int i2c_del_adapter(i2c_adapter*adap);
extern int i2c_shutdown_adapter(i2c_adapter*adap);
extern int i2c_finalize_adapter(i2c_adapter*adap);
extern i2c_adapter*i2c_get_adapter(int nr);
extern void i2c_put_adapter(i2c_adapter*adap);
extern bool i2c_addr_busy(i2c_adapter*adap,uint16_t addr);
extern uint32_t i2c_get_functionality(i2c_adapter*adap);
extern int i2c_mux_init(
	i2c_mux*mux,i2c_adapter*parent,unsigned channels,void*priv,
	i2c_mux_select_fn select,i2c_mux_deselect_fn deselect
);
extern int i2c_mux_add_adapter(i2c_mux*mux,unsigned channel,of_node*node);
extern int i2c_mux_del_adapters(i2c_mux*mux);
#endif
#if defined(HAVE_i2c_msg)
extern int i2c_transfer(i2c_adapter*adap,i2c_msg*msgs,int num,int*done);
/* Unset members take the adapter's own policy. */
struct i2c_transfer_policy{
	unsigned timeout_ms;
	unsigned retries;
	bool timeout_set;
	bool retries_set;
};
extern int i2c_transfer_ex(i2c_adapter*adap,i2c_msg*msgs,int num,int*done,
	const struct i2c_transfer_policy*policy);
#endif
#if defined(HAVE_i2c_client)
/* Initialize in the real OF device's generic probe callback. */
int i2c_device_init(device *dev, struct i2c_device *connection);
int i2c_device_release(struct i2c_device *connection);

/* Exact remote adapter/address ownership; no synthetic client is registered. */
int i2c_remote_connection_acquire(device *consumer, const of_node *adapter_node,
				  uint16_t address, i2c_remote_connection **out);
int i2c_remote_transfer(i2c_remote_connection *connection, i2c_msg *messages,
			int count, int *done);
/* Callers serialize entry against successful release with their own lock.
 * Active transfers close admission with EBUSY and retain the handle for retry.
 * A lifecycle-mutation refusal leaves the connection unchanged.
 */
int i2c_remote_connection_release(i2c_remote_connection *connection);


extern int i2c_register_client(i2c_client*client);
extern int i2c_unregister_client(i2c_client*client);
extern int i2c_register_driver(i2c_driver*driver);
extern int i2c_unregister_driver(i2c_driver*driver);
extern i2c_client*i2c_new_client_device(i2c_adapter*adap,const char*name,uint16_t addr);
extern i2c_client*i2c_find_client(i2c_adapter*adap,uint16_t addr);
extern int i2c_client_probe_settled(const of_node*node);
extern bool i2c_of_node_absent(of_node*node);
#endif

extern int i2c_smbus_xfer(
	i2c_adapter*adap,uint16_t addr,uint16_t flags,
	uint8_t read_write,uint8_t command,uint32_t size,
	union i2c_smbus_data*data
);
extern int i2c_smbus_read_byte(i2c_client*client,uint8_t*value);
extern int i2c_smbus_write_byte(i2c_client*client,uint8_t value);
extern int i2c_smbus_read_byte_data(
	i2c_client*client,uint8_t command,uint8_t*value
);
extern int i2c_smbus_write_byte_data(i2c_client*client,uint8_t command,uint8_t value);
extern int i2c_smbus_read_word_data(
	i2c_client*client,uint8_t command,uint16_t*value
);
extern int i2c_smbus_write_word_data(i2c_client*client,uint8_t command,uint16_t value);

#ifdef __cplusplus
}
#endif
#endif
