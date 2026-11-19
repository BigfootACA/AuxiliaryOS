#include<errno.h>
#include<string.h>
#include"mbr.h"

static int overlaps(uint64_t start,uint64_t count,uint64_t other,uint64_t other_count){
	return start<other+other_count&&other<start+count;
}

int partmgr_mbr_set(struct partmgr_mbr*table,unsigned int number,uint64_t start,uint64_t count,uint8_t type){
	struct partmgr_mbr_partition*partition=NULL;
	uint64_t extended_end,ebr=0;
	unsigned int next_logical=5;
	if(!table||!number||!type||type==0xee||type==0x05||type==0x0f||type==0x85)return EINVAL;
	if(table->protective)return EROFS;
	if(!table->alignment||start%table->alignment)return EINVAL;
	if(!start||!count||start>=table->sectors||count>table->sectors-start)return ERANGE;
	if(count>UINT32_MAX)return EOVERFLOW;
	if(table->extended_number==number)return EBUSY;
	if(number<=4){
		if(start>UINT32_MAX)return EOVERFLOW;
		if(table->extended_count&&overlaps(start,count,table->extended_start,table->extended_count))return EINVAL;
	}else{
		if(!table->extended_number||!table->extended_count||
		   table->extended_start>=table->sectors||
		   table->extended_count>table->sectors-table->extended_start)return EINVAL;
		extended_end=table->extended_start+table->extended_count;
		if(start<=table->extended_start||start>=extended_end||count>extended_end-start)return ERANGE;
		if(start-table->extended_start>UINT32_MAX)return EOVERFLOW;
		ebr=number==5?table->extended_start:start-1;
	}
	for(size_t index=0;index<table->count;index++){
		struct partmgr_mbr_partition*other=&table->partitions[index];
		uint64_t other_ebr;
		if(other->number>=5&&other->number>=next_logical)next_logical=other->number+1;
		if(other->number==number){partition=other;continue;}
		if(overlaps(start,count,other->start,other->count))return EINVAL;
		if(number>=5&&overlaps(ebr,1,other->start,other->count))return EINVAL;
		if(other->number>=5){
			other_ebr=other->number==5?table->extended_start:other->start-1;
			if(overlaps(start,count,other_ebr,1)||(number>=5&&ebr==other_ebr))return EINVAL;
		}
	}
	if(!partition){
		if(number>=5&&number!=next_logical)return EINVAL;
		if(table->count==PARTMGR_MBR_MAX_PARTITIONS)return ENOSPC;
		partition=&table->partitions[table->count++];
		memset(partition,0,sizeof(*partition));
		partition->number=number;
	}
	partition->start=start;
	partition->count=count;
	partition->type=type;
	return 0;
}

int partmgr_mbr_delete(struct partmgr_mbr*table,unsigned int number){
	size_t index;
	if(!table||!number)return EINVAL;
	if(table->protective)return EROFS;
	if(number==table->extended_number){
		for(index=0;index<table->count;index++)if(table->partitions[index].number>=5)return EBUSY;
		table->extended_start=0;
		table->extended_count=0;
		table->extended_number=0;
		table->extended_type=0;
		return 0;
	}
	for(index=0;index<table->count;index++)if(table->partitions[index].number==number)break;
	if(index==table->count)return ENOENT;
	table->count--;
	memmove(&table->partitions[index],&table->partitions[index+1],
		(table->count-index)*sizeof(table->partitions[0]));
	if(number>=5)for(index=0;index<table->count;index++)
		if(table->partitions[index].number>number)table->partitions[index].number--;
	return 0;
}
