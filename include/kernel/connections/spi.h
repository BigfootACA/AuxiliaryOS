/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-style synchronous SPI core interfaces
 *
 */

#ifndef _KERNEL_SPI_H
#define _KERNEL_SPI_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#ifdef __cplusplus
extern "C"{
#endif

#define SPI_NAME_SIZE 64
#define SPI_MAX_TRANSFERS 64

#define SPI_CPHA      BIT(0)
#define SPI_CPOL      BIT(1)
#define SPI_CS_HIGH   BIT(2)
#define SPI_LSB_FIRST BIT(3)
#define SPI_3WIRE     BIT(4)
#define SPI_LOOP      BIT(5)
#define SPI_NO_CS     BIT(6)
#define SPI_TX_DUAL   BIT(8)
#define SPI_RX_DUAL   BIT(9)
#define SPI_TX_QUAD   BIT(10)
#define SPI_RX_QUAD   BIT(11)
#define SPI_TX_OCTAL  BIT(12)
#define SPI_RX_OCTAL  BIT(13)

#define SPI_MODE_0 0
#define SPI_MODE_1 SPI_CPHA
#define SPI_MODE_2 SPI_CPOL
#define SPI_MODE_3 (SPI_CPOL|SPI_CPHA)
#define SPI_MODE_MASK (SPI_CPHA|SPI_CPOL|SPI_CS_HIGH|SPI_LSB_FIRST|\
	SPI_3WIRE|SPI_LOOP|SPI_NO_CS|SPI_TX_DUAL|SPI_RX_DUAL|\
	SPI_TX_QUAD|SPI_RX_QUAD|SPI_TX_OCTAL|SPI_RX_OCTAL)

#define SPI_NBITS_SINGLE 1
#define SPI_NBITS_DUAL   2
#define SPI_NBITS_QUAD   4
#define SPI_NBITS_OCTAL  8
#define SPI_BPW_MASK(bits) ((uint32_t)BIT((bits)-1))

typedef struct spi_controller spi_controller;
typedef struct spi_controller_ops spi_controller_ops;
typedef struct spi_device spi_device;
typedef struct spi_driver spi_driver;
typedef struct spi_device_id spi_device_id;
typedef struct spi_board_info spi_board_info;
typedef struct spi_message spi_message;
typedef struct spi_transfer spi_transfer;
typedef struct spi_mem_op spi_mem_op;

typedef enum spi_mem_data_dir{
	SPI_MEM_NO_DATA,
	SPI_MEM_DATA_IN,
	SPI_MEM_DATA_OUT,
}spi_mem_data_dir;

struct spi_mem_op{
	struct{
		uint8_t opcode;
		uint8_t buswidth;
	}cmd;
	struct{
		uint64_t val;
		uint8_t nbytes;
		uint8_t buswidth;
	}addr;
	struct{
		uint8_t nbytes;
		uint8_t buswidth;
	}dummy;
	struct{
		size_t nbytes;
		uint8_t buswidth;
		spi_mem_data_dir dir;
		union{
			void*in;
			const void*out;
		}buf;
	}data;
	uint32_t max_freq;
};

struct spi_transfer{
	const void*tx_buf;
	void*rx_buf;
	size_t len;
	uint32_t speed_hz;
	uint16_t delay_usecs;
	uint8_t bits_per_word;
	uint8_t tx_nbits;
	uint8_t rx_nbits;
	bool cs_change;
	spi_transfer*next;
};

struct spi_message{
	spi_transfer*head;
	spi_transfer*tail;
	unsigned count;
	size_t actual_length;
	int status;
	spi_device*spi;
};

struct spi_controller_ops{
	int(*setup)(spi_device*spi);
	void(*cleanup)(spi_device*spi);
	int(*prepare_message)(spi_controller*ctlr,spi_message*message);
	void(*set_cs)(spi_device*spi,bool active);
	int(*transfer_one)(spi_controller*ctlr,spi_device*spi,spi_transfer*transfer);
	int(*unprepare_message)(spi_controller*ctlr,spi_message*message);
	bool(*supports_mem_op)(
		spi_controller*ctlr,spi_device*spi,const spi_mem_op*op
	);
	int(*adjust_mem_op_size)(
		spi_controller*ctlr,spi_device*spi,spi_mem_op*op
	);
	int(*exec_mem_op)(
		spi_controller*ctlr,spi_device*spi,const spi_mem_op*op
	);
};

struct spi_controller{
	char name[SPI_NAME_SIZE];
	int bus_num;
	unsigned num_chipselect;
	uint32_t min_speed_hz;
	uint32_t max_speed_hz;
	uint32_t mode_bits;
	uint32_t bits_per_word_mask;
	const spi_controller_ops*ops;
	void*data;
	struct device*dev;
	union of_node*of_node;
	mutex bus_lock;
	spi_controller*next;
	bool registered;
	bool unregistering;
};

struct spi_device_id{
	char name[SPI_NAME_SIZE];
	uintptr_t driver_data;
};

struct spi_device{
	char name[SPI_NAME_SIZE];
	spi_controller*controller;
	unsigned chip_select;
	uint32_t max_speed_hz;
	uint32_t mode;
	uint8_t bits_per_word;
	union of_node of_node;
	spi_driver*driver;
	const spi_device_id*id;
	const struct of_match*of_match;
	void*controller_data;
	void*data;
	spi_device*next;
	bool registered;
	bool probing;
	bool allocated;
	/* The last probe returned EPROBE_DEFER; retried after device probe passes. */
	bool deferred;
};

typedef int(*spi_probe_fn)(spi_device*spi,const spi_device_id*id);
typedef int(*spi_remove_fn)(spi_device*spi);
struct spi_driver{
	char name[SPI_NAME_SIZE];
	const struct driver_acpi_ops*acpi;
	const spi_device_id*id_table;
	const struct of_match*of_match_table;
	spi_probe_fn probe;
	spi_remove_fn remove;
	spi_driver*next;
	bool registered;
};

struct spi_board_info{
	char modalias[SPI_NAME_SIZE];
	uint32_t max_speed_hz;
	int bus_num;
	unsigned chip_select;
	uint32_t mode;
	uint8_t bits_per_word;
	void*controller_data;
};

extern int spi_register_controller(spi_controller*ctlr);
extern int spi_unregister_controller(spi_controller*ctlr);
extern int spi_register_device(spi_device*spi);
extern int spi_unregister_device(spi_device*spi);
extern int spi_register_driver(spi_driver*driver);
extern int spi_unregister_driver(spi_driver*driver);
extern spi_device*spi_new_device(spi_controller*ctlr,const spi_board_info*info);
extern spi_device*spi_find_device(spi_controller*ctlr,unsigned chip_select);
extern int spi_setup(spi_device*spi);

extern void spi_message_init(spi_message*message);
extern int spi_message_add_tail(spi_transfer*transfer,spi_message*message);
extern int spi_sync(spi_device*spi,spi_message*message);
extern int spi_sync_transfer(spi_device*spi,spi_transfer*transfers,unsigned count);
extern int spi_write(spi_device*spi,const void*buf,size_t len);
extern int spi_read(spi_device*spi,void*buf,size_t len);
extern int spi_write_then_read(
	spi_device*spi,const void*txbuf,size_t txlen,void*rxbuf,size_t rxlen
);
extern int spi_mem_supports_op(spi_device*spi,const spi_mem_op*op);
extern int spi_mem_adjust_op_size(spi_device*spi,spi_mem_op*op);
extern int spi_mem_exec_op(spi_device*spi,const spi_mem_op*op);

#ifdef __cplusplus
}
#endif
#endif
