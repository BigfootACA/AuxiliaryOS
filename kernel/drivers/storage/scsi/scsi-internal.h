/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_SCSI_INTERNAL_H
#define _KERNEL_DRIVERS_SCSI_INTERNAL_H
#include<kernel/storage/scsi.h>

static inline bool scsi_lun_allowed(scsi_host*host,unsigned lun){
	return lun<host->max_lun||(host->allow_boot_luns&&
		lun>=SCSI_WLUN_BOOT_FIRST&&lun<=SCSI_WLUN_BOOT_LAST);
}

extern int scsi_disk_add(scsi_device*device);
extern int scsi_disk_remove(scsi_device*device);
extern scsi_device*scsi_device_lookup_locked(
	scsi_host*host,unsigned target,unsigned lun
);
extern uint16_t scsi_get_be16(const void*value);
extern uint32_t scsi_get_be32(const void*value);
extern uint64_t scsi_get_be64(const void*value);
extern int scsi_execute_crypt_flags(
	scsi_device*device,const void*cdb,unsigned cdb_len,
	scsi_data_direction direction,void*data,size_t data_len,uint8_t*sense,
	const bio_crypt_ctx*crypt_ctx,blk_crypto_keyslot*crypt_keyslot,
	bool short_ok,size_t*transferred
);
extern void scsi_put_be16(void*value,uint16_t data);
extern void scsi_put_be32(void*value,uint32_t data);
extern void scsi_put_be64(void*value,uint64_t data);
#ifdef CONFIG_FULL_SELFTEST
extern unsigned scsi_test_scan_state_allocations(void);
unsigned int scsi_test_scan_live_states(scsi_host *host);
unsigned int scsi_test_scan_live_inquiries(scsi_host *host);
void scsi_test_fail_next_scan_lock(scsi_host *host);
#endif

#endif
