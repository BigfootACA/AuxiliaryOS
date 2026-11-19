#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"mbr.h"

static const struct partmgr_mbr_partition*find_partition(const struct partmgr_mbr*table,unsigned number){
	for(size_t index=0;index<table->count;index++)
		if(table->partitions[index].number==number)return &table->partitions[index];
	return NULL;
}

static int validate_model(const struct partmgr_mbr*table,size_t sector_size){
	struct partmgr_mbr checked;
	int error;
	if(table->count>PARTMGR_MBR_MAX_PARTITIONS||!table->alignment)return EINVAL;
	if((error=partmgr_mbr_new(&checked,table->sectors,sector_size)))return error;
	checked.alignment=table->alignment;
	if(table->extended_number){
		error=partmgr_mbr_set_extended(&checked,table->extended_number,table->extended_start,
			table->extended_count,table->extended_type);
		if(error)return error;
	}else if(table->extended_start||table->extended_count||table->extended_type)return EINVAL;
	for(unsigned number=1;number<=PARTMGR_MBR_MAX_PARTITIONS+4;number++){
		const struct partmgr_mbr_partition*partition=find_partition(table,number);
		if(!partition)continue;
		if(partition->bootable>1)return EINVAL;
		if((error=partmgr_mbr_set(&checked,number,partition->start,partition->count,partition->type)))return error;
	}
	return checked.count==table->count?0:EINVAL;
}

static void store32(uint8_t*data,uint32_t value){
	for(unsigned index=0;index<4;index++)data[index]=(uint8_t)(value>>(index*8));
}

static void write_entry(uint8_t*entry,uint8_t type,uint64_t start,uint64_t count,int bootable){
	memset(entry,0,16);
	entry[0]=bootable?0x80:0;
	entry[1]=entry[2]=entry[3]=0xff;
	entry[4]=type;
	entry[5]=entry[6]=entry[7]=0xff;
	store32(entry+8,(uint32_t)start);
	store32(entry+12,(uint32_t)count);
}

static int stage_ebr(const struct partmgr_mbr*table,size_t sector_size,
	partmgr_mbr_read_sector read_sector,void*context,struct partmgr_transaction*transaction,
	const struct partmgr_mbr_partition*partition,const struct partmgr_mbr_partition*next,
	uint8_t*original,uint8_t*updated){
	uint64_t lba=partition&&partition->number!=5?partition->start-1:table->extended_start;
	int error=read_sector(context,lba,original,sector_size);
	if(error)return error;
	memcpy(updated,original,sector_size);
	memset(updated+446,0,64);
	if(partition)write_entry(updated+446,partition->type,partition->start-lba,
		partition->count,partition->bootable);
	if(next){
		uint64_t next_lba=next->start-1;
		write_entry(updated+462,table->extended_type,next_lba-table->extended_start,
			table->extended_start+table->extended_count-next_lba,0);
	}
	updated[510]=0x55,updated[511]=0xaa;
	return partmgr_transaction_set_checked(transaction,lba,original,updated);
}

int partmgr_mbr_stage(const struct partmgr_mbr*table,size_t sector_size,
	partmgr_mbr_read_sector read_sector,partmgr_transaction_write write_sector,
	partmgr_transaction_sync sync_disk,void*context,struct partmgr_transaction**out){
	struct partmgr_transaction*transaction=NULL;
	uint8_t *original=NULL,*updated=NULL;
	unsigned logical=0;
	int error;
	if(!out)return EINVAL;
	*out=NULL;
	if(!table||!read_sector||!write_sector||!sync_disk)return EINVAL;
	if(table->protective||table->hybrid)return EROFS;
	if((error=validate_model(table,sector_size)))return error;
	if(!(original=malloc(sector_size))||!(updated=malloc(sector_size))){error=ENOMEM;goto out;}
	if((error=read_sector(context,0,original,sector_size)))goto out;
	if(original[510]==0x55&&original[511]==0xaa)
		for(unsigned index=0;index<4;index++)if(original[450+index*16]==0xee){error=EROFS;goto out;}
	memcpy(updated,original,sector_size);
	memset(updated+446,0,64);
	for(size_t index=0;index<table->count;index++){
		const struct partmgr_mbr_partition*partition=&table->partitions[index];
		if(partition->number>=5){logical++;continue;}
		write_entry(updated+446+(partition->number-1)*16,partition->type,partition->start,
			partition->count,partition->bootable);
	}
	if(table->extended_number)write_entry(updated+446+(table->extended_number-1)*16,
		table->extended_type,table->extended_start,table->extended_count,0);
	updated[510]=0x55,updated[511]=0xaa;
	if(!(transaction=partmgr_transaction_create(sector_size,read_sector,write_sector,sync_disk,context))){error=errno;goto out;}
	if(table->extended_number){
		uint8_t *ebr_original=malloc(sector_size),*ebr_updated=malloc(sector_size);
		if(!ebr_original||!ebr_updated){free(ebr_original);free(ebr_updated);error=ENOMEM;goto out;}
		if(!logical)error=stage_ebr(table,sector_size,read_sector,context,transaction,NULL,NULL,ebr_original,ebr_updated);
		for(unsigned number=logical+4;!error&&number>=5;number--){
			const struct partmgr_mbr_partition*partition=find_partition(table,number);
			const struct partmgr_mbr_partition*next=find_partition(table,number+1);
			error=stage_ebr(table,sector_size,read_sector,context,transaction,partition,next,ebr_original,ebr_updated);
		}
		free(ebr_original),free(ebr_updated);
		if(error)goto out;
	}
	if((error=partmgr_transaction_set_checked(transaction,0,original,updated)))goto out;
	*out=transaction;
	transaction=NULL;
out:
	partmgr_transaction_destroy(transaction);
	free(original),free(updated);
	return error;
}
