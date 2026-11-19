#include<errno.h>
#include<string.h>
#include"mbr.h"

int partmgr_mbr_new(struct partmgr_mbr*table,uint64_t sectors,size_t sector_size){
	if(!table||sectors<2||sector_size<512||sector_size>65536||
	   (sector_size&(sector_size-1)))return EINVAL;
	memset(table,0,sizeof(*table));
	table->sectors=sectors;
	table->alignment=1048576/sector_size;
	return 0;
}

int partmgr_mbr_set_extended(struct partmgr_mbr*table,unsigned int number,
			     uint64_t start,uint64_t count,uint8_t type){
	if(!table||number<1||number>4||(type!=0x05&&type!=0x0f&&type!=0x85))return EINVAL;
	if(table->protective)return EROFS;
	if(!table->alignment||start%table->alignment)return EINVAL;
	if(!start||!count||start>=table->sectors||count>table->sectors-start)return ERANGE;
	if(start>UINT32_MAX||count>UINT32_MAX)return EOVERFLOW;
	for(size_t index=0;index<table->count;index++){
		struct partmgr_mbr_partition*partition=&table->partitions[index];
		if(partition->number>=5)return EBUSY;
		if(partition->number==number)return EBUSY;
		if(start<partition->start+partition->count&&partition->start<start+count)return EINVAL;
	}
	table->extended_number=number;
	table->extended_start=start;
	table->extended_count=count;
	table->extended_type=type;
	return 0;
}
