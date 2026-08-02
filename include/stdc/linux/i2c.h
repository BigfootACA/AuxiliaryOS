/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _UAPI_LINUX_I2C_H
#define _UAPI_LINUX_I2C_H

#include<assert.h>
#include<stddef.h>
#include<linux/types.h>

struct i2c_msg{
	__u16 addr;
	__u16 flags;
#define I2C_M_RD           0x0001
#define I2C_M_TEN          0x0010
#define I2C_M_DMA_SAFE     0x0200
#define I2C_M_RECV_LEN     0x0400
#define I2C_M_NO_RD_ACK    0x0800
#define I2C_M_IGNORE_NAK   0x1000
#define I2C_M_REV_DIR_ADDR 0x2000
#define I2C_M_NOSTART      0x4000
#define I2C_M_STOP         0x8000
	__u16 len;
	__u8*buf;
};

static_assert(offsetof(struct i2c_msg,addr)==0,"i2c_msg addr offset mismatch");
static_assert(offsetof(struct i2c_msg,flags)==2,"i2c_msg flags offset mismatch");
static_assert(offsetof(struct i2c_msg,len)==4,"i2c_msg len offset mismatch");
static_assert(offsetof(struct i2c_msg,buf)==8,"i2c_msg buffer offset mismatch");
#if __SIZEOF_POINTER__==4
static_assert(sizeof(struct i2c_msg)==12,"ARM32 i2c_msg size mismatch");
static_assert(_Alignof(struct i2c_msg)==4,"ARM32 i2c_msg alignment mismatch");
#elif __SIZEOF_POINTER__==8
static_assert(sizeof(struct i2c_msg)==16,"ARM64 i2c_msg size mismatch");
static_assert(_Alignof(struct i2c_msg)==8,"ARM64 i2c_msg alignment mismatch");
#else
#error unsupported pointer size
#endif

#define I2C_FUNC_I2C                    0x00000001U
#define I2C_FUNC_10BIT_ADDR             0x00000002U
#define I2C_FUNC_PROTOCOL_MANGLING       0x00000004U
#define I2C_FUNC_SMBUS_PEC               0x00000008U
#define I2C_FUNC_NOSTART                 0x00000010U
#define I2C_FUNC_SLAVE                   0x00000020U
#define I2C_FUNC_SMBUS_BLOCK_PROC_CALL  0x00008000U
#define I2C_FUNC_SMBUS_QUICK             0x00010000U
#define I2C_FUNC_SMBUS_READ_BYTE         0x00020000U
#define I2C_FUNC_SMBUS_WRITE_BYTE        0x00040000U
#define I2C_FUNC_SMBUS_READ_BYTE_DATA    0x00080000U
#define I2C_FUNC_SMBUS_WRITE_BYTE_DATA   0x00100000U
#define I2C_FUNC_SMBUS_READ_WORD_DATA    0x00200000U
#define I2C_FUNC_SMBUS_WRITE_WORD_DATA   0x00400000U
#define I2C_FUNC_SMBUS_PROC_CALL         0x00800000U
#define I2C_FUNC_SMBUS_READ_BLOCK_DATA   0x01000000U
#define I2C_FUNC_SMBUS_WRITE_BLOCK_DATA  0x02000000U
#define I2C_FUNC_SMBUS_READ_I2C_BLOCK    0x04000000U
#define I2C_FUNC_SMBUS_WRITE_I2C_BLOCK   0x08000000U
#define I2C_FUNC_SMBUS_HOST_NOTIFY       0x10000000U

#define I2C_FUNC_SMBUS_BYTE (I2C_FUNC_SMBUS_READ_BYTE|I2C_FUNC_SMBUS_WRITE_BYTE)
#define I2C_FUNC_SMBUS_BYTE_DATA \
	(I2C_FUNC_SMBUS_READ_BYTE_DATA|I2C_FUNC_SMBUS_WRITE_BYTE_DATA)
#define I2C_FUNC_SMBUS_WORD_DATA \
	(I2C_FUNC_SMBUS_READ_WORD_DATA|I2C_FUNC_SMBUS_WRITE_WORD_DATA)
#define I2C_FUNC_SMBUS_BLOCK_DATA \
	(I2C_FUNC_SMBUS_READ_BLOCK_DATA|I2C_FUNC_SMBUS_WRITE_BLOCK_DATA)
#define I2C_FUNC_SMBUS_I2C_BLOCK \
	(I2C_FUNC_SMBUS_READ_I2C_BLOCK|I2C_FUNC_SMBUS_WRITE_I2C_BLOCK)

#define I2C_FUNC_SMBUS_EMUL (I2C_FUNC_SMBUS_QUICK|I2C_FUNC_SMBUS_BYTE|\
	I2C_FUNC_SMBUS_BYTE_DATA|I2C_FUNC_SMBUS_WORD_DATA|\
	I2C_FUNC_SMBUS_PROC_CALL|I2C_FUNC_SMBUS_WRITE_BLOCK_DATA|\
	I2C_FUNC_SMBUS_I2C_BLOCK|I2C_FUNC_SMBUS_PEC)
#define I2C_FUNC_SMBUS_EMUL_ALL (I2C_FUNC_SMBUS_EMUL|\
	I2C_FUNC_SMBUS_READ_BLOCK_DATA|I2C_FUNC_SMBUS_BLOCK_PROC_CALL)

#define I2C_SMBUS_BLOCK_MAX 32
union i2c_smbus_data{
	__u8 byte;
	__u16 word;
	__u8 block[I2C_SMBUS_BLOCK_MAX+2];
};

static_assert(sizeof(union i2c_smbus_data)==34,
	"i2c_smbus_data size mismatch");
static_assert(_Alignof(union i2c_smbus_data)==2,
	"i2c_smbus_data alignment mismatch");
static_assert(offsetof(union i2c_smbus_data,byte)==0,
	"i2c_smbus_data byte offset mismatch");
static_assert(offsetof(union i2c_smbus_data,word)==0,
	"i2c_smbus_data word offset mismatch");
static_assert(offsetof(union i2c_smbus_data,block)==0,
	"i2c_smbus_data block offset mismatch");

#define I2C_SMBUS_READ  1
#define I2C_SMBUS_WRITE 0

#define I2C_SMBUS_QUICK            0
#define I2C_SMBUS_BYTE             1
#define I2C_SMBUS_BYTE_DATA        2
#define I2C_SMBUS_WORD_DATA        3
#define I2C_SMBUS_PROC_CALL        4
#define I2C_SMBUS_BLOCK_DATA       5
#define I2C_SMBUS_I2C_BLOCK_BROKEN 6
#define I2C_SMBUS_BLOCK_PROC_CALL  7
#define I2C_SMBUS_I2C_BLOCK_DATA   8

#endif
