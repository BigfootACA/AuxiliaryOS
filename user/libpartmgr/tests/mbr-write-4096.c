#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"../mbr.h"

#define SECTORS 4096
#define SECTOR_SIZE 4096

static int read_sector(void*context,uint64_t lba,void*buffer,size_t size){
	if(lba>=SECTORS||size!=SECTOR_SIZE)return EIO;
	memcpy(buffer,(uint8_t*)context+lba*size,size);
	return 0;
}

static int write_sector(void*context,uint64_t lba,const void*buffer,size_t size){
	if(lba>=SECTORS||size!=SECTOR_SIZE)return EIO;
	memcpy((uint8_t*)context+lba*size,buffer,size);
	return 0;
}

static int sync_disk(void*context){(void)context;return 0;}

int main(void){
	struct partmgr_mbr table,loaded;
	struct partmgr_transaction*transaction=NULL;
	struct partmgr_mbr_snapshot*snapshot=NULL;
	uint8_t*disk=calloc(SECTORS,SECTOR_SIZE);
	int error,rollback=0;
	if(!disk)return 1;
	disk[1024]=0x72;
	error=partmgr_mbr_new(&table,SECTORS,SECTOR_SIZE);
	if(!error)error=partmgr_mbr_set(&table,1,256,256,0x83);
	if(!error)error=partmgr_mbr_set_extended(&table,2,768,2048,0x0f);
	if(!error)error=partmgr_mbr_set(&table,5,1024,256,0x83);
	if(!error)error=partmgr_mbr_stage(&table,SECTOR_SIZE,read_sector,write_sector,sync_disk,disk,&transaction);
	if(!error)error=partmgr_transaction_commit(transaction,&rollback);
	if(!error)error=partmgr_mbr_read(read_sector,disk,SECTORS,SECTOR_SIZE,&loaded);
	if(!error&&(rollback||disk[1024]!=0x72||loaded.count!=2||
	   loaded.partitions[1].number!=5||loaded.partitions[1].start!=1024))error=EINVAL;
	partmgr_transaction_destroy(transaction);
	transaction=NULL;
	if(!error)error=partmgr_mbr_snapshot_read(read_sector,disk,SECTORS,SECTOR_SIZE,&loaded,&snapshot);
	if(!error)error=partmgr_mbr_stage(&loaded,SECTOR_SIZE,read_sector,write_sector,sync_disk,disk,&transaction);
	if(!error)error=partmgr_mbr_snapshot_watch(snapshot,transaction);
	if(!error){
		disk[768U*SECTOR_SIZE+3000]^=1;
		if(partmgr_transaction_commit(transaction,&rollback)!=ESTALE)error=EINVAL;
	}
	partmgr_transaction_destroy(transaction);
	partmgr_mbr_snapshot_free(snapshot);
	free(disk);
	if(error){fprintf(stderr,"FAIL: 4096-byte MBR serialization: %d\n",error);return 1;}
	puts("4096-byte MBR serialization fixture passed");
	return 0;
}
