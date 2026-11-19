#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"mbr.h"

struct mbr_snapshot_entry{
	uint64_t lba;
	uint8_t*data;
};

struct partmgr_mbr_snapshot{
	partmgr_mbr_read_sector read_sector;
	void*context;
	size_t sector_size,count;
	struct mbr_snapshot_entry entries[PARTMGR_MBR_MAX_PARTITIONS+1];
};

static int snapshot_read_sector(void*context,uint64_t lba,void*data,size_t size){
	struct partmgr_mbr_snapshot*snapshot=context;
	struct mbr_snapshot_entry*entry;
	int error;
	if(size!=snapshot->sector_size)return EINVAL;
	if((error=snapshot->read_sector(snapshot->context,lba,data,size)))return error;
	for(size_t index=0;index<snapshot->count;index++){
		entry=&snapshot->entries[index];
		if(entry->lba==lba)return memcmp(entry->data,data,size)?ESTALE:0;
	}
	if(snapshot->count==PARTMGR_MBR_MAX_PARTITIONS+1)return E2BIG;
	entry=&snapshot->entries[snapshot->count];
	if(!(entry->data=malloc(size)))return ENOMEM;
	entry->lba=lba;
	memcpy(entry->data,data,size);
	snapshot->count++;
	return 0;
}

int partmgr_mbr_snapshot_read(partmgr_mbr_read_sector read_sector,void*context,
	uint64_t sectors,size_t sector_size,struct partmgr_mbr*table,struct partmgr_mbr_snapshot**out){
	struct partmgr_mbr_snapshot*snapshot;
	int error;
	if(!out||!read_sector||!table)return EINVAL;
	*out=NULL;
	if(!(snapshot=calloc(1,sizeof(*snapshot))))return ENOMEM;
	snapshot->read_sector=read_sector;
	snapshot->context=context;
	snapshot->sector_size=sector_size;
	error=partmgr_mbr_read(snapshot_read_sector,snapshot,sectors,sector_size,table);
	if(error){partmgr_mbr_snapshot_free(snapshot);return error;}
	*out=snapshot;
	return 0;
}

int partmgr_mbr_snapshot_watch(const struct partmgr_mbr_snapshot*snapshot,
	struct partmgr_transaction*transaction){
	int error;
	if(!snapshot||!partmgr_transaction_uses(transaction,snapshot->sector_size,
		snapshot->read_sector,snapshot->context))return EINVAL;
	for(size_t index=0;index<snapshot->count;index++)
		if((error=partmgr_transaction_watch(transaction,snapshot->entries[index].lba,
			snapshot->entries[index].data)))return error;
	return 0;
}

void partmgr_mbr_snapshot_free(struct partmgr_mbr_snapshot*snapshot){
	if(!snapshot)return;
	for(size_t index=0;index<snapshot->count;index++)free(snapshot->entries[index].data);
	free(snapshot);
}
