#ifndef KERNEL_DRIVERS_STORAGE_MTD_SPINAND_SPINAND_PRIVATE_H
#define KERNEL_DRIVERS_STORAGE_MTD_SPINAND_SPINAND_PRIVATE_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/connections/spi.h>
#include<kernel/storage/mtd.h>
#include<kernel/task/sync.h>

#define SPINAND_CMD_RESET          0xff
#define SPINAND_CMD_READ_ID        0x9f
#define SPINAND_CMD_GET_FEATURE    0x0f
#define SPINAND_CMD_SET_FEATURE    0x1f
#define SPINAND_CMD_WRITE_ENABLE   0x06
#define SPINAND_CMD_WRITE_DISABLE  0x04
#define SPINAND_CMD_PAGE_READ      0x13
#define SPINAND_CMD_READ_CACHE     0x03
#define SPINAND_CMD_PROGRAM_LOAD   0x02
#define SPINAND_CMD_PROGRAM_UPDATE 0x84
#define SPINAND_CMD_PROGRAM_EXEC   0x10
#define SPINAND_CMD_BLOCK_ERASE    0xd8
#define SPINAND_CMD_SELECT_TARGET  0xc2

#define SPINAND_REG_BLOCK_LOCK 0xa0
#define SPINAND_REG_CFG        0xb0
#define SPINAND_REG_STATUS     0xc0
#define SPINAND_REG_DIE_SELECT 0xd0

#define SPINAND_CFG_ECC_ENABLE     BIT(4)
#define SPINAND_STATUS_BUSY        BIT(0)
#define SPINAND_STATUS_WEL         BIT(1)
#define SPINAND_STATUS_ERASE_FAIL  BIT(2)
#define SPINAND_STATUS_PROG_FAIL   BIT(3)

#define SPINAND_RESET_TIMEOUT_MS   400U
#define SPINAND_READ_TIMEOUT_MS    400U
#define SPINAND_PROGRAM_TIMEOUT_MS 1000U
#define SPINAND_ERASE_TIMEOUT_MS   5000U
#define SPINAND_POLL_SPINS         1000000U
#define SPINAND_MAX_TARGETS        4U

#define SPINAND_F_CACHE_ADDR3 BIT(0)
#define SPINAND_F_PROG_PLANE  BIT(1)
#define SPINAND_F_READ_PLANE  BIT(2)
#define SPINAND_F_NO_RAW      BIT(3)

enum spinand_id_method{
	SPINAND_ID_OPCODE,
	SPINAND_ID_OPCODE_ADDR,
	SPINAND_ID_OPCODE_DUMMY,
};

enum spinand_ecc_scheme{
	SPINAND_ECC_STANDARD,
	SPINAND_ECC_STATUS3_CORRECTED,
	SPINAND_ECC_MASK7_BAD2,
	SPINAND_ECC_MASK7_BAD7,
	SPINAND_ECC_SKYHIGH,
	SPINAND_ECC_FORESEE_SQA,
	SPINAND_ECC_XTX_A,
};

enum spinand_target_method{
	SPINAND_TARGET_NONE,
	SPINAND_TARGET_MICRON,
	SPINAND_TARGET_WINBOND,
};

typedef struct spinand_chip{
	const char*model;
	uint8_t manufacturer;
	uint8_t id[4];
	uint8_t id_len;
	uint8_t id_method;
	uint16_t page_size;
	uint16_t oob_size;
	uint16_t pages_per_block;
	uint32_t blocks_per_lun;
	uint8_t planes_per_lun;
	uint8_t luns_per_target;
	uint8_t targets;
	uint8_t ecc_strength;
	uint16_t ecc_step_size;
	uint8_t ecc_scheme;
	uint8_t flags;
	uint8_t target_method;
}spinand_chip;

typedef struct spinand_data{
	spi_device*spi;
	const spinand_chip*chip;
	mtd_info mtd;
	mutex lock;
	char name[64];
	uint8_t*cache;
	uint8_t saved_cfg[SPINAND_MAX_TARGETS];
	uint8_t saved_lock[SPINAND_MAX_TARGETS];
	bool state_saved[SPINAND_MAX_TARGETS];
	uint8_t selected_target;
	bool mtd_detached;
	bool removed;
}spinand_data;

extern const spinand_chip*spinand_match_id(const uint8_t*id,uint8_t method);
extern bool spinand_has_property(spinand_data*d,const char*name);
extern int spinand_exec(
	spinand_data*d,uint8_t opcode,uint8_t address_width,uint64_t address,uint8_t dummy_bytes,
	spi_mem_data_dir direction,void*buffer,size_t length
);
extern int spinand_get_feature(spinand_data*d,uint8_t reg,uint8_t*value);
extern int spinand_set_feature(spinand_data*d,uint8_t reg,uint8_t value);
extern int spinand_wait_ready(spinand_data*d,uint32_t timeout_ms,uint8_t*result);
extern int spinand_write_enable(spinand_data*d);
extern int spinand_write_disable(spinand_data*d);
extern int spinand_select_target(spinand_data*d,unsigned target);
extern int spinand_read_id(spinand_data*d,uint8_t method,uint8_t*id);
extern int spinand_reset(spinand_data*d);
extern int spinand_local_row(spinand_data*d,uint64_t absolute_page,uint32_t*row);
extern int spinand_read_page_cache(spinand_data*d,uint64_t page,uint32_t column,void*buf,size_t length,bool raw,uint8_t*status);
extern int spinand_program_page(spinand_data*d,uint64_t page,const void*buf,size_t length,bool raw,uint8_t*status);
extern int spinand_ecc_result(spinand_data*d,uint8_t status,unsigned*corrected);
extern int spinand_mtd_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf);
extern int spinand_mtd_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf);
extern int spinand_mtd_block_isbad(mtd_info*mtd,uint64_t offset);
extern int spinand_mtd_block_markbad(mtd_info*mtd,uint64_t offset);
extern int spinand_mtd_read_oob(mtd_info*mtd,uint64_t from,uint32_t ooboffs,size_t len,size_t*retlen,void*buf);
extern int spinand_mtd_write_oob(mtd_info*mtd,uint64_t to,uint32_t ooboffs,size_t len,size_t*retlen,const void*buf);
extern int spinand_mtd_erase(mtd_info*mtd,mtd_erase_info*erase);
extern int spinand_init_target(spinand_data*d,unsigned target);
extern int spinand_restore_targets(spinand_data*d);

#endif
