#include<errno.h>
#include<stdio.h>
#include<string.h>
#include"../mbr.h"

static int check(int condition,const char*message){
	if(!condition)fprintf(stderr,"FAIL: %s\n",message);
	return !condition;
}

int main(void){
	struct partmgr_mbr table={0};
	int failed=0;
	table.sectors=65536;
	table.alignment=2048;
	table.extended_start=8192;
	table.extended_count=40000;
	table.extended_number=2;
	failed+=check(!partmgr_mbr_set(&table,1,2048,4096,0x83),"add a primary partition");
	failed+=check(!partmgr_mbr_set(&table,5,10240,4096,0x83),"add a logical partition");
	failed+=check(!partmgr_mbr_set(&table,6,16384,4096,0x82),"append a logical partition");
	failed+=check(partmgr_mbr_set(&table,3,4096,4096,0x83)==EINVAL,"reject overlapping partitions");
	failed+=check(partmgr_mbr_set(&table,3,6000,100,0x83)==EINVAL,"reject unaligned starts");
	failed+=check(partmgr_mbr_set(&table,3,63488,4096,0x83)==ERANGE,"reject out of bounds partitions");
	failed+=check(partmgr_mbr_set(&table,2,49152,2048,0x83)==EBUSY,"reserve the extended slot");
	failed+=check(partmgr_mbr_set(&table,5,14336,4096,0x83)==EINVAL,"reject overlapping resize");
	failed+=check(!partmgr_mbr_set(&table,5,10240,2048,0x83),"resize a logical partition");
	failed+=check(!partmgr_mbr_set(&table,1,49152,4096,0x83),"move a primary partition");
	failed+=check(!partmgr_mbr_delete(&table,5)&&table.count==2&&
			 table.partitions[1].number==5,"delete and renumber logical partitions");
	table.protective=table.hybrid=1;
	failed+=check(partmgr_mbr_delete(&table,1)==EROFS&&
			 partmgr_mbr_set(&table,3,2048,2048,0x83)==EROFS,"keep hybrid tables read-only");
	if(!failed)puts("MBR edit fixture tests passed");
	return failed!=0;
}
