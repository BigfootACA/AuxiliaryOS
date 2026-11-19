#ifndef PARTMGR_TRANSACTION_H
#define PARTMGR_TRANSACTION_H

#include<stddef.h>
#include<stdint.h>

typedef int(*partmgr_transaction_read)(void*context,uint64_t lba,void*data,size_t size);
typedef int(*partmgr_transaction_write)(void*context,uint64_t lba,const void*data,size_t size);
typedef int(*partmgr_transaction_sync)(void*context);

struct partmgr_transaction;

extern struct partmgr_transaction*partmgr_transaction_create(
	size_t sector_size,partmgr_transaction_read read_sector,
	partmgr_transaction_write write_sector,partmgr_transaction_sync sync_disk,void*context
);
extern int partmgr_transaction_uses(const struct partmgr_transaction*transaction,size_t sector_size,
	partmgr_transaction_read read_sector,void*context);
extern int partmgr_transaction_set(struct partmgr_transaction*transaction,uint64_t lba,const void*data);
extern int partmgr_transaction_set_checked(struct partmgr_transaction*transaction,uint64_t lba,
	const void*expected,const void*data);
extern int partmgr_transaction_watch(struct partmgr_transaction*transaction,uint64_t lba,const void*expected);
extern int partmgr_transaction_commit(struct partmgr_transaction*transaction,int*rollback_error);
extern int partmgr_transaction_check(struct partmgr_transaction*transaction);
extern int partmgr_transaction_revert(struct partmgr_transaction*transaction,int*rollback_error);
extern void partmgr_transaction_destroy(struct partmgr_transaction*transaction);

#endif
