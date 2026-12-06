/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_STORAGE_UFS_READONLY_H
#define KERNEL_STORAGE_UFS_READONLY_H
#include<kernel/storage/block.h>

typedef enum qcom_ufs_write_window_stage{
	QCOM_UFS_WRITE_WINDOW_USERDATA=1,
	QCOM_UFS_WRITE_WINDOW_GPT,
	QCOM_UFS_WRITE_WINDOW_AUXOS_META,
}qcom_ufs_write_window_stage;

#ifdef CONFIG_UFS
extern bool qcom_ufs_readonly_ready(gendisk*disk);
extern bool qcom_ufs_readonly_metadata(const gendisk*metadata,const gendisk*userdata,const char*partuuid);
extern int qcom_ufs_readonly_bind(gendisk*disk,const blk_crypto_key*key);
extern int qcom_ufs_readonly_finish(gendisk*disk,const blk_crypto_key*key);
extern int qcom_ufs_readonly_open_window(gendisk*disk,
	qcom_ufs_write_window_stage stage,sector_t start,sector_t sectors);
extern int qcom_ufs_readonly_close_window(gendisk*disk);
#else
header_func bool qcom_ufs_readonly_ready(gendisk*disk){(void)disk;return false;}
header_func bool qcom_ufs_readonly_metadata(const gendisk*m,const gendisk*u,const char*uuid){(void)m;(void)u;(void)uuid;return false;}
header_func int qcom_ufs_readonly_bind(gendisk*disk,const blk_crypto_key*key){(void)disk;(void)key;return ENOTSUP;}
header_func int qcom_ufs_readonly_finish(gendisk*disk,const blk_crypto_key*key){(void)disk;(void)key;return ENOTSUP;}
header_func int qcom_ufs_readonly_open_window(gendisk*disk,
	qcom_ufs_write_window_stage stage,sector_t start,sector_t sectors){
	(void)disk;(void)stage;(void)start;(void)sectors;return ENOTSUP;
}
header_func int qcom_ufs_readonly_close_window(gendisk*disk){(void)disk;return ENOTSUP;}
#endif
#endif
