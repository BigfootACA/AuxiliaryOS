/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible userspace ABI for memory technology devices.
 */

#ifndef _UAPI_MTD_MTD_ABI_H
#define _UAPI_MTD_MTD_ABI_H

#include<assert.h>
#include<stddef.h>
#include<linux/types.h>
#include<sys/ioctl.h>

struct erase_info_user{
	__u32 start;
	__u32 length;
};

struct erase_info_user64{
	__u64 start;
	__u64 length;
};

struct mtd_oob_buf{
	__u32 start;
	__u32 length;
	unsigned char*ptr;
};

struct mtd_oob_buf64{
	__u64 start;
	__u32 pad;
	__u32 length;
	__u64 usr_ptr;
};

enum{
	MTD_OPS_PLACE_OOB=0,
	MTD_OPS_AUTO_OOB=1,
	MTD_OPS_RAW=2,
};

struct mtd_write_req{
	__u64 start;
	__u64 len;
	__u64 ooblen;
	__u64 usr_data;
	__u64 usr_oob;
	__u8 mode;
	__u8 padding[7];
};

struct mtd_read_req_ecc_stats{
	__u32 uncorrectable_errors;
	__u32 corrected_bitflips;
	__u32 max_bitflips;
};

struct mtd_read_req{
	__u64 start;
	__u64 len;
	__u64 ooblen;
	__u64 usr_data;
	__u64 usr_oob;
	__u8 mode;
	__u8 padding[7];
	struct mtd_read_req_ecc_stats ecc_stats;
};

#define MTD_ABSENT       0
#define MTD_RAM          1
#define MTD_ROM          2
#define MTD_NORFLASH     3
#define MTD_NANDFLASH    4
#define MTD_DATAFLASH    6
#define MTD_UBIVOLUME    7
#define MTD_MLCNANDFLASH 8

#define MTD_WRITEABLE     0x00000400U
#define MTD_BIT_WRITEABLE 0x00000800U
#define MTD_NO_ERASE      0x00001000U
#define MTD_POWERUP_LOCK  0x00002000U
#define MTD_SLC_ON_MLC_EMULATION 0x00004000U

#define MTD_CAP_ROM      0
#define MTD_CAP_RAM      (MTD_WRITEABLE|MTD_BIT_WRITEABLE|MTD_NO_ERASE)
#define MTD_CAP_NORFLASH (MTD_WRITEABLE|MTD_BIT_WRITEABLE)
#define MTD_CAP_NANDFLASH MTD_WRITEABLE
#define MTD_CAP_NVRAM    (MTD_WRITEABLE|MTD_BIT_WRITEABLE|MTD_NO_ERASE)

struct mtd_info_user{
	__u8 type;
	__u32 flags;
	__u32 size;
	__u32 erasesize;
	__u32 writesize;
	__u32 oobsize;
	__u64 padding;
};

struct region_info_user{
	__u32 offset;
	__u32 erasesize;
	__u32 numblocks;
	__u32 regionindex;
};

struct otp_info{
	__u32 start;
	__u32 length;
	__u32 locked;
};

#define MTD_NANDECC_OFF         0
#define MTD_NANDECC_PLACE       1
#define MTD_NANDECC_AUTOPLACE   2
#define MTD_NANDECC_PLACEONLY   3
#define MTD_NANDECC_AUTOPL_USR  4

#define MTD_OTP_OFF     0
#define MTD_OTP_FACTORY 1
#define MTD_OTP_USER    2

struct nand_oobinfo{
	__u32 useecc;
	__u32 eccbytes;
	__u32 oobfree[8][2];
	__u32 eccpos[32];
};

struct nand_oobfree{
	__u32 offset;
	__u32 length;
};

#define MTD_MAX_OOBFREE_ENTRIES 8
#define MTD_MAX_ECCPOS_ENTRIES  64

struct nand_ecclayout_user{
	__u32 eccbytes;
	__u32 eccpos[MTD_MAX_ECCPOS_ENTRIES];
	__u32 oobavail;
	struct nand_oobfree oobfree[MTD_MAX_OOBFREE_ENTRIES];
};

struct mtd_ecc_stats{
	__u32 corrected;
	__u32 failed;
	__u32 badblocks;
	__u32 bbtblocks;
};

enum mtd_file_modes{
	MTD_FILE_MODE_NORMAL=MTD_OTP_OFF,
	MTD_FILE_MODE_OTP_FACTORY=MTD_OTP_FACTORY,
	MTD_FILE_MODE_OTP_USER=MTD_OTP_USER,
	MTD_FILE_MODE_RAW,
};

#define MEMGETINFO        _IOR('M',1,struct mtd_info_user)
#define MEMERASE          _IOW('M',2,struct erase_info_user)
#define MEMWRITEOOB       _IOWR('M',3,struct mtd_oob_buf)
#define MEMREADOOB        _IOWR('M',4,struct mtd_oob_buf)
#define MEMLOCK           _IOW('M',5,struct erase_info_user)
#define MEMUNLOCK         _IOW('M',6,struct erase_info_user)
#define MEMGETREGIONCOUNT _IOR('M',7,int)
#define MEMGETREGIONINFO  _IOWR('M',8,struct region_info_user)
#define MEMGETOOBSEL      _IOR('M',10,struct nand_oobinfo)
#define MEMGETBADBLOCK    _IOW('M',11,__s64)
#define MEMSETBADBLOCK    _IOW('M',12,__s64)
#define OTPSELECT         _IOR('M',13,int)
#define OTPGETREGIONCOUNT _IOW('M',14,int)
#define OTPGETREGIONINFO  _IOW('M',15,struct otp_info)
#define OTPLOCK           _IOR('M',16,struct otp_info)
#define ECCGETLAYOUT      _IOR('M',17,struct nand_ecclayout_user)
#define ECCGETSTATS       _IOR('M',18,struct mtd_ecc_stats)
#define MTDFILEMODE       _IO('M',19)
#define MEMERASE64        _IOW('M',20,struct erase_info_user64)
#define MEMWRITEOOB64     _IOWR('M',21,struct mtd_oob_buf64)
#define MEMREADOOB64      _IOWR('M',22,struct mtd_oob_buf64)
#define MEMISLOCKED       _IOR('M',23,struct erase_info_user)
#define MEMWRITE          _IOWR('M',24,struct mtd_write_req)
#define OTPERASE          _IOW('M',25,struct otp_info)
#define MEMREAD           _IOWR('M',26,struct mtd_read_req)

static_assert(sizeof(struct erase_info_user)==8,
	"erase_info_user size mismatch");
static_assert(sizeof(struct erase_info_user64)==16,
	"erase_info_user64 size mismatch");
static_assert(sizeof(struct mtd_oob_buf)==8+sizeof(void*),
	"mtd_oob_buf size mismatch");
static_assert(sizeof(struct mtd_oob_buf64)==24,
	"mtd_oob_buf64 size mismatch");
static_assert(sizeof(struct mtd_write_req)==48,
	"mtd_write_req size mismatch");
static_assert(sizeof(struct mtd_read_req_ecc_stats)==12,
	"mtd_read_req_ecc_stats size mismatch");
static_assert(sizeof(struct mtd_read_req)==64,
	"mtd_read_req size mismatch");
static_assert(offsetof(struct mtd_info_user,flags)==4,
	"mtd_info_user flags offset mismatch");
static_assert(offsetof(struct mtd_info_user,padding)==24,
	"mtd_info_user padding offset mismatch");
static_assert(sizeof(struct mtd_info_user)==32,
	"mtd_info_user size mismatch");
static_assert(sizeof(struct region_info_user)==16,
	"region_info_user size mismatch");
static_assert(sizeof(struct otp_info)==12,"otp_info size mismatch");
static_assert(sizeof(struct nand_oobinfo)==200,"nand_oobinfo size mismatch");
static_assert(sizeof(struct nand_ecclayout_user)==328,
	"nand_ecclayout_user size mismatch");
static_assert(sizeof(struct mtd_ecc_stats)==16,"mtd_ecc_stats size mismatch");
static_assert(MEMGETINFO==0x80204d01UL,"MEMGETINFO command mismatch");
static_assert(MEMERASE==0x40084d02UL,"MEMERASE command mismatch");
static_assert(MEMWRITEOOB==(sizeof(void*)==8?0xc0104d03UL:0xc00c4d03UL),
	"MEMWRITEOOB command mismatch");
static_assert(MEMREADOOB==(sizeof(void*)==8?0xc0104d04UL:0xc00c4d04UL),
	"MEMREADOOB command mismatch");
static_assert(MEMLOCK==0x40084d05UL,"MEMLOCK command mismatch");
static_assert(MEMUNLOCK==0x40084d06UL,"MEMUNLOCK command mismatch");
static_assert(MEMGETREGIONCOUNT==0x80044d07UL,
	"MEMGETREGIONCOUNT command mismatch");
static_assert(MEMGETREGIONINFO==0xc0104d08UL,
	"MEMGETREGIONINFO command mismatch");
static_assert(MEMGETOOBSEL==0x80c84d0aUL,"MEMGETOOBSEL command mismatch");
static_assert(MEMGETBADBLOCK==0x40084d0bUL,
	"MEMGETBADBLOCK command mismatch");
static_assert(MEMSETBADBLOCK==0x40084d0cUL,"MEMSETBADBLOCK command mismatch");
static_assert(OTPSELECT==0x80044d0dUL,"OTPSELECT command mismatch");
static_assert(OTPGETREGIONCOUNT==0x40044d0eUL,
	"OTPGETREGIONCOUNT command mismatch");
static_assert(OTPGETREGIONINFO==0x400c4d0fUL,
	"OTPGETREGIONINFO command mismatch");
static_assert(OTPLOCK==0x800c4d10UL,"OTPLOCK command mismatch");
static_assert(ECCGETLAYOUT==0x81484d11UL,"ECCGETLAYOUT command mismatch");
static_assert(ECCGETSTATS==0x80104d12UL,"ECCGETSTATS command mismatch");
static_assert(MTDFILEMODE==0x4d13UL,"MTDFILEMODE command mismatch");
static_assert(MEMERASE64==0x40104d14UL,"MEMERASE64 command mismatch");
static_assert(MEMWRITEOOB64==0xc0184d15UL,"MEMWRITEOOB64 command mismatch");
static_assert(MEMREADOOB64==0xc0184d16UL,"MEMREADOOB64 command mismatch");
static_assert(MEMISLOCKED==0x80084d17UL,"MEMISLOCKED command mismatch");
static_assert(MEMWRITE==0xc0304d18UL,"MEMWRITE command mismatch");
static_assert(OTPERASE==0x400c4d19UL,"OTPERASE command mismatch");
static_assert(MEMREAD==0xc0404d1aUL,"MEMREAD command mismatch");

static inline int mtd_type_is_nand_user(const struct mtd_info_user*mtd){
	return mtd->type==MTD_NANDFLASH||mtd->type==MTD_MLCNANDFLASH;
}

#endif
