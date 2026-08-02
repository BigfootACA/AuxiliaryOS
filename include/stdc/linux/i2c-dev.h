/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _UAPI_LINUX_I2C_DEV_H
#define _UAPI_LINUX_I2C_DEV_H

#include<assert.h>
#include<stddef.h>
#include<linux/i2c.h>

#define I2C_RETRIES     0x0701
#define I2C_TIMEOUT     0x0702
#define I2C_SLAVE       0x0703
#define I2C_TENBIT      0x0704
#define I2C_FUNCS       0x0705
#define I2C_SLAVE_FORCE 0x0706
#define I2C_RDWR        0x0707
#define I2C_PEC         0x0708
#define I2C_SMBUS       0x0720

struct i2c_smbus_ioctl_data{
	__u8 read_write;
	__u8 command;
	__u32 size;
	union i2c_smbus_data*data;
};

struct i2c_rdwr_ioctl_data{
	struct i2c_msg*msgs;
	__u32 nmsgs;
};

#define I2C_RDWR_IOCTL_MAX_MSGS 42
#define I2C_RDRW_IOCTL_MAX_MSGS I2C_RDWR_IOCTL_MAX_MSGS

static_assert(offsetof(struct i2c_smbus_ioctl_data,read_write)==0,
	"i2c_smbus_ioctl_data read_write offset mismatch");
static_assert(offsetof(struct i2c_smbus_ioctl_data,command)==1,
	"i2c_smbus_ioctl_data command offset mismatch");
static_assert(offsetof(struct i2c_smbus_ioctl_data,size)==4,
	"i2c_smbus_ioctl_data size offset mismatch");
static_assert(offsetof(struct i2c_smbus_ioctl_data,data)==8,
	"i2c_smbus_ioctl_data pointer offset mismatch");
static_assert(offsetof(struct i2c_rdwr_ioctl_data,msgs)==0,
	"i2c_rdwr_ioctl_data pointer offset mismatch");
#if __SIZEOF_POINTER__==4
static_assert(sizeof(struct i2c_smbus_ioctl_data)==12,
	"ARM32 i2c_smbus_ioctl_data size mismatch");
static_assert(_Alignof(struct i2c_smbus_ioctl_data)==4,
	"ARM32 i2c_smbus_ioctl_data alignment mismatch");
static_assert(offsetof(struct i2c_rdwr_ioctl_data,nmsgs)==4,
	"ARM32 i2c_rdwr_ioctl_data nmsgs offset mismatch");
static_assert(sizeof(struct i2c_rdwr_ioctl_data)==8,
	"ARM32 i2c_rdwr_ioctl_data size mismatch");
static_assert(_Alignof(struct i2c_rdwr_ioctl_data)==4,
	"ARM32 i2c_rdwr_ioctl_data alignment mismatch");
#elif __SIZEOF_POINTER__==8
static_assert(sizeof(struct i2c_smbus_ioctl_data)==16,
	"ARM64 i2c_smbus_ioctl_data size mismatch");
static_assert(_Alignof(struct i2c_smbus_ioctl_data)==8,
	"ARM64 i2c_smbus_ioctl_data alignment mismatch");
static_assert(offsetof(struct i2c_rdwr_ioctl_data,nmsgs)==8,
	"ARM64 i2c_rdwr_ioctl_data nmsgs offset mismatch");
static_assert(sizeof(struct i2c_rdwr_ioctl_data)==16,
	"ARM64 i2c_rdwr_ioctl_data size mismatch");
static_assert(_Alignof(struct i2c_rdwr_ioctl_data)==8,
	"ARM64 i2c_rdwr_ioctl_data alignment mismatch");
#else
#error unsupported pointer size
#endif

#endif
