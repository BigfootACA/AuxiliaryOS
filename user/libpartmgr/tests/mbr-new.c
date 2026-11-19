#include<errno.h>
#include<stdio.h>
#include"../mbr.h"

static int check(int condition,const char*message){
	if(!condition)fprintf(stderr,"FAIL: %s\n",message);
	return !condition;
}

int main(void){
	struct partmgr_mbr table;
	int failed=0;
	failed+=check(!partmgr_mbr_new(&table,65536,512)&&table.alignment==2048&&
		     table.sectors==65536&&!table.count,"create an empty aligned table");
	failed+=check(!partmgr_mbr_set(&table,1,2048,4096,0x83),"add a primary partition");
	failed+=check(partmgr_mbr_set_extended(&table,2,4096,20000,0x0f)==EINVAL,
		     "reject an extended container overlapping a primary");
	failed+=check(!partmgr_mbr_set_extended(&table,2,8192,40000,0x0f)&&
		     table.extended_number==2&&table.extended_type==0x0f,"create an extended container");
	failed+=check(!partmgr_mbr_set(&table,5,10240,2048,0x83),"add a logical partition");
	failed+=check(partmgr_mbr_delete(&table,2)==EBUSY,"reject deleting a nonempty container");
	failed+=check(!partmgr_mbr_delete(&table,5)&&!partmgr_mbr_delete(&table,2)&&
		     !table.extended_count&&!table.extended_number,"delete an empty container");
	failed+=check(!partmgr_mbr_new(&table,1000,4096)&&table.alignment==256,
		     "use a one MiB alignment with 4096 byte sectors");
	if(!failed)puts("MBR creation fixture tests passed");
	return failed!=0;
}
