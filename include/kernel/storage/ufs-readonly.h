/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_STORAGE_UFS_READONLY_H
#define KERNEL_STORAGE_UFS_READONLY_H
#include<kernel/storage/block.h>

#ifdef CONFIG_UFS
extern bool qcom_ufs_readonly_ready(gendisk*disk);
extern bool qcom_ufs_readonly_metadata(const gendisk*metadata,const gendisk*userdata,const char*partuuid);
extern int qcom_ufs_readonly_bind(gendisk*disk,const blk_crypto_key*key);
extern int qcom_ufs_readonly_finish(gendisk*disk,const blk_crypto_key*key);
#else
header_func bool qcom_ufs_readonly_ready(gendisk*disk){(void)disk;return false;}
header_func bool qcom_ufs_readonly_metadata(const gendisk*m,const gendisk*u,const char*uuid){(void)m;(void)u;(void)uuid;return false;}
header_func int qcom_ufs_readonly_bind(gendisk*disk,const blk_crypto_key*key){(void)disk;(void)key;return ENOTSUP;}
header_func int qcom_ufs_readonly_finish(gendisk*disk,const blk_crypto_key*key){(void)disk;(void)key;return ENOTSUP;}
#endif
#endif
