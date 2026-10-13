/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVERS_STORAGE_MTD_W25Q_SPI_NOR_H
#define _KERNEL_DRIVERS_STORAGE_MTD_W25Q_SPI_NOR_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/connections/spi.h>
#include<kernel/storage/mtd.h>
#include<kernel/time/timer.h>
#include<kernel/power/regulator.h>
#include<kernel/connections/gpio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include"../w25q.h"
#include<platform.h>

#define SNOR_OP_WREN                 0x06
#define SNOR_OP_WRDI                 0x04
#define SNOR_OP_RDSR                 0x05
#define SNOR_OP_WRSR                 0x01
#define SNOR_OP_RDSR2                0x35
#define SNOR_OP_RDSR2_BIT7           0x3f
#define SNOR_OP_WRSR2_BIT7           0x3e
#define SNOR_OP_RDID                 0x9f
#define SNOR_OP_RDSFDP               0x5a
#define SNOR_OP_READ                 0x03
#define SNOR_OP_FAST_READ            0x0b
#define SNOR_OP_PP                   0x02
#define SNOR_OP_BE_4K                0x20
#define SNOR_OP_BE_4K_PMC            0xd7
#define SNOR_OP_BE_32K               0x52
#define SNOR_OP_SE                   0xd8
#define SNOR_OP_READ_4B              0x13
#define SNOR_OP_FAST_READ_4B         0x0c
#define SNOR_OP_READ_1_1_2_4B        0x3c
#define SNOR_OP_READ_1_1_4_4B        0x6c
#define SNOR_OP_PP_4B                0x12
#define SNOR_OP_PP_1_1_4_4B          0x34
#define SNOR_OP_BE_4K_4B             0x21
#define SNOR_OP_BE_32K_4B            0x5c
#define SNOR_OP_SE_4B                0xdc
#define SNOR_OP_EN4B                 0xb7
#define SNOR_OP_EX4B                 0xe9
#define SNOR_OP_BRWR                 0x17
#define SNOR_OP_WREAR                0xc5
#define SNOR_OP_RDFSR                0x70
#define SNOR_OP_CLFSR                0x50

#define SNOR_SR_BUSY                 BIT(0)
#define SNOR_SR_WEL                  BIT(1)
#define SNOR_SR_BP_MASK              (BIT(2)|BIT(3)|BIT(4)|BIT(5))
#define SNOR_FSR_READY               BIT(7)
#define SNOR_FSR_ERROR               (BIT(5)|BIT(4)|BIT(1))

#define SNOR_DEFAULT_PAGE_SIZE       256U
#define SNOR_DEFAULT_ERASE_SIZE      65536U
#define SNOR_MAX_PAGE_SIZE           4096U
#define SNOR_MAX_ID_LEN              6U
#define SNOR_MAX_ERASE_TYPES         4U
#define SNOR_MAX_PARAM_HEADERS       32U
#define SNOR_PROGRAM_TIMEOUT_MS      1000U
#define SNOR_ERASE_TIMEOUT_MS        120000U
#define SNOR_POLL_SPINS              1000000U
#define SNOR_16M                     (UINT64_C(16)*1024*1024)

#define SNOR_PART_QUAD               BIT(0)
#define SNOR_PART_4B_OPCODES         BIT(1)
#define SNOR_PART_4B_MODE            BIT(2)
#define SNOR_PART_4B_WREN            BIT(3)
#define SNOR_PART_4B_BRWR            BIT(4)
#define SNOR_PART_FSR                BIT(5)
#define SNOR_PART_SST_BYTE           BIT(6)
#define SNOR_PART_NO_ERASE           BIT(7)
#define SNOR_PART_PMC_ERASE          BIT(8)

#define SZ_K(_n) (UINT64_C(_n)*1024)
#define SZ_M(_n) (UINT64_C(_n)*1024*1024)

typedef enum snor_qer{
	SNOR_QER_NONE,
	SNOR_QER_SR2_BIT1,
	SNOR_QER_SR1_BIT6,
	SNOR_QER_SR2_BIT7,
	SNOR_QER_SR2_BIT1_NO_READ,
}snor_qer;

typedef enum snor_addr_mode{
	SNOR_ADDR_3B,
	SNOR_ADDR_4B_OPCODES,
	SNOR_ADDR_4B_MODE,
	SNOR_ADDR_4B_WREN_MODE,
	SNOR_ADDR_4B_BRWR,
	SNOR_ADDR_4B_ALWAYS,
}snor_addr_mode;

typedef struct snor_part{
	uint8_t id[SNOR_MAX_ID_LEN];
	uint8_t id_len;
	uint8_t addr_width;
	uint16_t flags;
	snor_qer qer;
	uint64_t size;
	uint32_t sector_size;
	uint16_t page_size;
	const char*name;
}snor_part;

typedef struct snor_erase_type{
	uint32_t size;
	uint8_t opcode;
	uint8_t opcode_4b;
	uint8_t index;
}snor_erase_type;

typedef struct w25q_data{
	spi_device*spi;
	const snor_part*part;
	device dev;
	regulator*vcc;
	gpio_desc*reset_gpio;
	gpio_desc*wp_gpio;
	mtd_info mtd;
	mutex lock;
	char name[64];
	uint8_t id[SNOR_MAX_ID_LEN];
	uint8_t id_len;
	uint8_t address_width;
	uint8_t read_opcode;
	uint8_t read_width;
	uint8_t read_dummy_cycles;
	uint8_t program_opcode;
	uint8_t program_width;
	uint8_t sfdp_major;
	uint8_t sfdp_minor;
	uint8_t erase_count;
	uint16_t page_size;
	uint16_t part_flags;
	uint64_t size;
	snor_erase_type erase_types[SNOR_MAX_ERASE_TYPES];
	snor_qer qer;
	snor_addr_mode addr_mode;
	uint8_t saved_sr1;
	uint8_t saved_sr2;
	bool sfdp_valid;
	bool dedicated_quad_program;
	bool vcc_enabled;
	bool reset_requested;
	bool wp_requested;
	bool entered_4b;
	bool qe_changed;
	bool read_only;
	bool no_erase;
	bool removed;
}w25q_data;

extern const snor_part mr25h128;
extern const snor_part mr25h256;
extern const snor_part mr25h10;
extern const snor_part mr25h40;
extern spi_driver w25q_driver;

extern const snor_part*snor_find_part(const uint8_t*id,size_t id_len);
extern bool snor_has_long_id_prefix(const uint8_t*id,size_t id_len);
extern void snor_apply_part(w25q_data*data,const snor_part*part);
extern bool snor_has_property(w25q_data*data,const char*name);
extern bool snor_uses_mem_ops(spi_device*spi);
extern void snor_init_mem_op(
	w25q_data*data,spi_mem_op*op,uint8_t opcode,uint8_t address_width,uint64_t address,uint8_t dummy_cycles,
	uint8_t dummy_width,spi_mem_data_dir direction,void*buffer,size_t length,uint8_t data_width
);
extern int snor_mem_exec(
	w25q_data*data,uint8_t opcode,uint8_t address_width,uint64_t address,uint8_t dummy_cycles,uint8_t dummy_width,
	spi_mem_data_dir direction,void*buffer,size_t*length,uint8_t data_width,bool adjust
);
extern int snor_reg_read(w25q_data*data,uint8_t opcode,void*buffer,size_t len);
extern int snor_reg_write(w25q_data*data,uint8_t opcode,const void*buffer,size_t len);
extern int snor_read_status(w25q_data*data,uint8_t*status);
extern int snor_wait_ready(w25q_data*data,uint32_t timeout_ms);
extern int snor_write_enable(w25q_data*data);
extern int snor_write_disable(w25q_data*data);
extern size_t snor_command(uint8_t opcode,uint8_t address_width,uint64_t address,uint8_t dummy_cycles,uint8_t*out);
extern int snor_parse_sfdp(w25q_data*data,uint32_t*bfpt,size_t*bfpt_count);
extern void snor_apply_fixups(w25q_data*data,const uint32_t*bfpt,size_t count);
extern void snor_filter_erase_types(w25q_data*data);
extern void snor_sort_erase_types(w25q_data*data);
extern int snor_set_4byte_mode(w25q_data*data,bool enable);
extern int snor_set_quad_enable(w25q_data*data,bool enable,bool save);
extern int snor_restore_quad_enable(w25q_data*data);
extern void snor_select_protocols(w25q_data*data,const uint32_t*bfpt,size_t count);
extern int snor_mtd_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf);
extern int snor_mtd_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf);
extern int snor_mtd_erase(mtd_info*mtd,mtd_erase_info*erase);
extern int snor_get_optional_resources(w25q_data*data);
extern void snor_release_resources(w25q_data*data);
extern void snor_restore_hardware(w25q_data*data);

#endif
