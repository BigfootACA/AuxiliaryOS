#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"../mbr.h"
#include"../transaction.h"

#define SECTORS 65536
#define SECTOR_SIZE 512

struct disk {
	uint8_t*data;
	unsigned writes,fail_write;
};

static int read_sector(void*context,uint64_t lba,void*data,size_t size){
	struct disk*disk=context;
	if(lba>=SECTORS||size!=SECTOR_SIZE)return EIO;
	memcpy(data,disk->data+lba*size,size);
	return 0;
}

static int write_sector(void*context,uint64_t lba,const void*data,size_t size){
	struct disk*disk=context;
	if(lba>=SECTORS||size!=SECTOR_SIZE)return EIO;
	disk->writes++;
	if(disk->writes==disk->fail_write){
		memcpy(disk->data+lba*size,data,size/2);
		return EIO;
	}
	memcpy(disk->data+lba*size,data,size);
	return 0;
}

static int sync_disk(void*context){(void)context;return 0;}

static int check(int condition,const char*message){
	if(!condition)fprintf(stderr,"FAIL: %s\n",message);
	return !condition;
}

int main(int argc,char**argv){
	struct disk disk={0};
	struct disk other_disk={0};
	struct partmgr_mbr table,loaded;
	struct partmgr_transaction*transaction;
	struct partmgr_mbr_snapshot*snapshot=NULL;
	int failed=0,rollback;
	if(!(disk.data=calloc(SECTORS,SECTOR_SIZE)))return 1;
	disk.data[0]=0x42;
	failed+=check(!partmgr_mbr_new(&table,SECTORS,SECTOR_SIZE)&&
		!partmgr_mbr_set(&table,1,2048,4096,0x83)&&
		!partmgr_mbr_set_extended(&table,2,8192,45056,0x0f)&&
		!partmgr_mbr_set(&table,5,10240,2048,0x83)&&
		!partmgr_mbr_set(&table,6,14336,2048,0x07)&&
		!partmgr_mbr_set(&table,7,18432,2048,0x82),"prepare MBR entries");
	transaction=NULL;
	failed+=check(!partmgr_mbr_stage(&table,SECTOR_SIZE,read_sector,write_sector,sync_disk,&disk,&transaction),
		"stage MBR and EBR sectors");
	if(!transaction){free(disk.data);return 1;}
	failed+=check(!disk.writes&&!disk.data[510],"staging leaves disk untouched");
	failed+=check(!partmgr_transaction_commit(transaction,&rollback)&&!rollback,"commit MBR transaction");
	failed+=check(disk.data[0]==0x42&&!partmgr_mbr_read(read_sector,&disk,SECTORS,SECTOR_SIZE,&loaded)&&
		loaded.count==4&&loaded.extended_number==2&&loaded.partitions[2].start==14336&&
		loaded.partitions[3].start==18432,
		"read back primary and chained logical partitions");
	partmgr_transaction_destroy(transaction);
	transaction=NULL;
	failed+=check(!partmgr_mbr_snapshot_read(read_sector,&disk,SECTORS,SECTOR_SIZE,&loaded,&snapshot)&&
		!partmgr_mbr_delete(&loaded,6),"capture the original MBR and EBR chain before editing");
	transaction=partmgr_transaction_create(SECTOR_SIZE,read_sector,write_sector,sync_disk,&other_disk);
	failed+=check(transaction&&partmgr_mbr_snapshot_watch(snapshot,transaction)==EINVAL,
		"reject a transaction for a different disk context");
	partmgr_transaction_destroy(transaction);
	transaction=partmgr_transaction_create(4096,read_sector,write_sector,sync_disk,&disk);
	failed+=check(transaction&&partmgr_mbr_snapshot_watch(snapshot,transaction)==EINVAL,
		"reject a transaction with an incompatible sector size");
	partmgr_transaction_destroy(transaction);
	transaction=NULL;
	disk.data[14335U*SECTOR_SIZE]^=1;
	failed+=check(!partmgr_mbr_stage(&loaded,SECTOR_SIZE,read_sector,write_sector,sync_disk,&disk,&transaction)&&
		partmgr_mbr_snapshot_watch(snapshot,transaction)==ESTALE,
		"reject an old EBR changed between table load and staging");
	partmgr_transaction_destroy(transaction);
	transaction=NULL;
	disk.data[14335U*SECTOR_SIZE]^=1;
	failed+=check(!partmgr_mbr_stage(&loaded,SECTOR_SIZE,read_sector,write_sector,sync_disk,&disk,&transaction)&&
		!partmgr_mbr_snapshot_watch(snapshot,transaction),"watch original sectors including deleted EBRs");
	disk.data[14335U*SECTOR_SIZE]^=1;
	unsigned writes_before=disk.writes;
	failed+=check(partmgr_transaction_commit(transaction,&rollback)==ESTALE&&disk.writes==writes_before,
		"reject a deleted EBR changed before commit without writing");
	disk.data[14335U*SECTOR_SIZE]^=1;
	partmgr_transaction_destroy(transaction);
	partmgr_mbr_snapshot_free(snapshot);
	transaction=NULL;
	disk.data[482]=0xee;
	failed+=check(partmgr_mbr_stage(&table,SECTOR_SIZE,read_sector,write_sector,sync_disk,&disk,&transaction)==EROFS&&
		!transaction,"refuse a hybrid MBR even if the model does not mark it");
	disk.data[482]=0;
	loaded=table;
	loaded.partitions[2].start++;
	failed+=check(partmgr_mbr_stage(&loaded,SECTOR_SIZE,read_sector,write_sector,sync_disk,&disk,&transaction)==EINVAL&&
		!transaction,"reject an unaligned model before preparing writes");
	failed+=check(!partmgr_mbr_set(&table,6,22528,2048,0x07)&&
		!partmgr_mbr_stage(&table,SECTOR_SIZE,read_sector,write_sector,sync_disk,&disk,&transaction),
		"stage moved partition");
	if(!transaction){free(disk.data);return 1;}
	disk.fail_write=disk.writes+2;
	failed+=check(partmgr_transaction_commit(transaction,&rollback)==EIO&&!rollback,
		"report interrupted MBR commit and restore snapshots");
	failed+=check(!partmgr_mbr_read(read_sector,&disk,SECTORS,SECTOR_SIZE,&loaded)&&
		loaded.partitions[2].start==14336,"restore original EBR chain");
	partmgr_transaction_destroy(transaction);
	transaction=NULL;
	disk.fail_write=0;
	loaded=table;
	failed+=check(!partmgr_mbr_delete(&loaded,6)&&
		!partmgr_mbr_stage(&loaded,SECTOR_SIZE,read_sector,write_sector,sync_disk,&disk,&transaction),
		"stage deletion of a logical partition");
	if(!transaction){free(disk.data);return 1;}
	failed+=check(!partmgr_transaction_commit(transaction,&rollback)&&!rollback&&
		!partmgr_mbr_read(read_sector,&disk,SECTORS,SECTOR_SIZE,&loaded)&&
		loaded.count==3&&loaded.partitions[2].number==6&&loaded.partitions[2].start==18432,
		"remove a logical partition and renumber the remaining chain");
	partmgr_transaction_destroy(transaction);
	transaction=NULL;
	failed+=check(!partmgr_mbr_set(&table,6,14336,2048,0x07)&&
		!partmgr_mbr_stage(&table,SECTOR_SIZE,read_sector,write_sector,sync_disk,&disk,&transaction),
		"stage restoration of the original chain");
	if(!transaction){free(disk.data);return 1;}
	failed+=check(!partmgr_transaction_commit(transaction,&rollback)&&!rollback,
		"restore the original chain for external inspection");
	partmgr_transaction_destroy(transaction);
	if(argc==2){
		FILE*file=fopen(argv[1],"wb");
		if(!file||fwrite(disk.data,SECTOR_SIZE,SECTORS,file)!=SECTORS){
			if(file)fclose(file);
			free(disk.data);
			return 1;
		}
		if(fclose(file)){free(disk.data);return 1;}
	}else if(argc!=1){free(disk.data);return 1;}
	free(disk.data);
	if(!failed)puts("MBR serialization fixture tests passed");
	return failed!=0;
}
