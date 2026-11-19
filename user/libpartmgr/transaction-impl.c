#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"transaction.h"

struct transaction_entry{
	uint64_t lba;
	unsigned char*original;
	unsigned char*updated;
	int watch_only;
};

struct partmgr_transaction{
	size_t sector_size,count,capacity;
	struct transaction_entry*entries;
	partmgr_transaction_read read_sector;
	partmgr_transaction_write write_sector;
	partmgr_transaction_sync sync_disk;
	void*context;
	int finished;
};

struct partmgr_transaction*partmgr_transaction_create(
	size_t sector_size,partmgr_transaction_read read_sector,
	partmgr_transaction_write write_sector,partmgr_transaction_sync sync_disk,void*context
){
	struct partmgr_transaction*transaction;
	if(!sector_size||!read_sector||!write_sector||!sync_disk){errno=EINVAL;return NULL;}
	transaction=calloc(1,sizeof(*transaction));
	if(!transaction)return NULL;
	transaction->sector_size=sector_size;
	transaction->read_sector=read_sector;
	transaction->write_sector=write_sector;
	transaction->sync_disk=sync_disk;
	transaction->context=context;
	return transaction;
}

int partmgr_transaction_uses(const struct partmgr_transaction*transaction,size_t sector_size,
	partmgr_transaction_read read_sector,void*context){
	return transaction&&transaction->sector_size==sector_size&&
		transaction->read_sector==read_sector&&transaction->context==context;
}

static int transaction_set(struct partmgr_transaction*transaction,uint64_t lba,
	const void*expected,const void*data){
	struct transaction_entry*entry,*entries;
	unsigned char*original,*updated;
	size_t capacity;
	int error;
	if(!transaction||!data)return EINVAL;
	if(transaction->finished)return EALREADY;
	for(size_t index=0;index<transaction->count;index++){
		entry=&transaction->entries[index];
		if(entry->lba==lba){
			if(expected&&memcmp(entry->original,expected,transaction->sector_size))return ESTALE;
			memcpy(entry->updated,data,transaction->sector_size);
			entry->watch_only=0;
			return 0;
		}
	}
	original=malloc(transaction->sector_size);
	updated=malloc(transaction->sector_size);
	if(!original||!updated){free(original);free(updated);return ENOMEM;}
	error=transaction->read_sector(transaction->context,lba,original,transaction->sector_size);
	if(error){free(original);free(updated);return error;}
	if(expected&&memcmp(original,expected,transaction->sector_size)){
		free(original);free(updated);return ESTALE;
	}
	memcpy(updated,data,transaction->sector_size);
	if(transaction->count==transaction->capacity){
		if(transaction->capacity>SIZE_MAX/2/sizeof(*entries)){
			free(original);free(updated);return EOVERFLOW;
		}
		capacity=transaction->capacity?transaction->capacity*2:4;
		entries=realloc(transaction->entries,capacity*sizeof(*entries));
		if(!entries){free(original);free(updated);return ENOMEM;}
		transaction->entries=entries;
		transaction->capacity=capacity;
	}
	entry=&transaction->entries[transaction->count++];
	entry->lba=lba;
	entry->original=original;
	entry->updated=updated;
	entry->watch_only=0;
	return 0;
}

int partmgr_transaction_set(struct partmgr_transaction*transaction,uint64_t lba,const void*data){
	return transaction_set(transaction,lba,NULL,data);
}

int partmgr_transaction_set_checked(struct partmgr_transaction*transaction,uint64_t lba,
	const void*expected,const void*data){
	if(!expected)return EINVAL;
	return transaction_set(transaction,lba,expected,data);
}

int partmgr_transaction_watch(struct partmgr_transaction*transaction,uint64_t lba,const void*expected){
	int error;
	if(!transaction||!expected)return EINVAL;
	if(transaction->finished)return EALREADY;
	for(size_t index=0;index<transaction->count;index++){
		struct transaction_entry*entry=&transaction->entries[index];
		if(entry->lba==lba)
			return memcmp(entry->original,expected,transaction->sector_size)?ESTALE:0;
	}
	error=transaction_set(transaction,lba,expected,expected);
	if(!error)transaction->entries[transaction->count-1].watch_only=1;
	return error;
}

static int transaction_restore(struct partmgr_transaction*transaction,size_t dirty,unsigned char*buffer){
	int error,first_error=0;
	for(size_t index=dirty;index>0;index--){
		struct transaction_entry*entry=&transaction->entries[index-1];
		if(entry->watch_only)continue;
		error=transaction->write_sector(transaction->context,entry->lba,entry->original,transaction->sector_size);
		if(error&&!first_error)first_error=error;
	}
	error=transaction->sync_disk(transaction->context);
	if(error&&!first_error)first_error=error;
	for(size_t index=0;index<dirty;index++){
		struct transaction_entry*entry=&transaction->entries[index];
		if(entry->watch_only)continue;
		error=transaction->read_sector(transaction->context,entry->lba,buffer,transaction->sector_size);
		if(!error&&memcmp(buffer,entry->original,transaction->sector_size))error=EIO;
		if(error&&!first_error)first_error=error;
	}
	return first_error;
}

int partmgr_transaction_commit(struct partmgr_transaction*transaction,int*rollback_error){
	unsigned char*buffer;
	size_t dirty=0;
	int error=0,restore_error;
	if(rollback_error)*rollback_error=0;
	if(!transaction)return EINVAL;
	if(transaction->finished)return EALREADY;
	buffer=malloc(transaction->sector_size);
	if(!buffer)return ENOMEM;
	for(size_t index=0;index<transaction->count;index++){
		struct transaction_entry*entry=&transaction->entries[index];
		error=transaction->read_sector(transaction->context,entry->lba,buffer,transaction->sector_size);
		if(!error&&memcmp(buffer,entry->original,transaction->sector_size))error=ESTALE;
		if(error)goto out;
	}
	for(size_t index=0;index<transaction->count;index++){
		struct transaction_entry*entry=&transaction->entries[index];
		if(entry->watch_only)continue;
		dirty=index+1;
		error=transaction->write_sector(transaction->context,entry->lba,entry->updated,transaction->sector_size);
		if(error)goto restore;
	}
	if(dirty&&(error=transaction->sync_disk(transaction->context)))goto restore;
	for(size_t index=0;index<transaction->count;index++){
		struct transaction_entry*entry=&transaction->entries[index];
		if(entry->watch_only)continue;
		error=transaction->read_sector(transaction->context,entry->lba,buffer,transaction->sector_size);
		if(!error&&memcmp(buffer,entry->updated,transaction->sector_size))error=EIO;
		if(error)goto restore;
	}
	goto out;
restore:
	restore_error=transaction_restore(transaction,dirty,buffer);
	if(rollback_error)*rollback_error=restore_error;
out:
	transaction->finished=1;
	free(buffer);
	return error;
}

void partmgr_transaction_destroy(struct partmgr_transaction*transaction){
	if(!transaction)return;
	for(size_t index=0;index<transaction->count;index++){
		free(transaction->entries[index].original);
		free(transaction->entries[index].updated);
	}
	free(transaction->entries);
	free(transaction);
}
