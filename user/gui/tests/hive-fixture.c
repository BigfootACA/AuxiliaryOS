/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"hive-fixture.h"
#include<hivex.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static void put16(uint8_t*data,size_t offset,uint16_t value){
	data[offset]=(uint8_t)value,data[offset+1]=(uint8_t)(value>>8);
}

static void put32(uint8_t*data,size_t offset,uint32_t value){
	for(size_t i=0;i<4;i++)data[offset+i]=(uint8_t)(value>>(i*8));
}

int gui_test_make_hive(const char*path){
	static uint8_t hive[0x2000];
	FILE*file;
	uint32_t checksum=0;
	memset(hive,0,sizeof(hive));
	memcpy(hive,"regf",4);
	put32(hive,4,1),put32(hive,8,1);
	put32(hive,0x14,1),put32(hive,0x18,5),put32(hive,0x20,1);
	put32(hive,0x24,0x20),put32(hive,0x28,0x1000),put32(hive,0x2c,1);
	for(size_t offset=0;offset<0x1fc;offset+=4){
		uint32_t value=0;
		memcpy(&value,hive+offset,4);
		checksum^=value;
	}
	put32(hive,0x1fc,checksum);
	memcpy(hive+0x1000,"hbin",4);
	put32(hive,0x1008,0x1000);
	put32(hive,0x1020,(uint32_t)-(int32_t)0x54);
	memcpy(hive+0x1024,"nk",2);
	put16(hive,0x1026,0x2c);
	put32(hive,0x1034,0xffffffff);
	put32(hive,0x1040,0xffffffff),put32(hive,0x1044,0xffffffff);
	put32(hive,0x104c,0xffffffff),put32(hive,0x1050,0x74);
	put32(hive,0x1054,0xffffffff);
	put16(hive,0x106c,4),put16(hive,0x106e,0);
	memcpy(hive+0x1070,"ROOT",4);
	put32(hive,0x1074,(uint32_t)-(int32_t)0x20);
	memcpy(hive+0x1078,"sk",2);
	put16(hive,0x107a,0);
	put32(hive,0x107c,0x74),put32(hive,0x1080,0x74);
	put32(hive,0x1084,1),put32(hive,0x1088,0);
	put32(hive,0x1094,(uint32_t)-(int32_t)0xf6c);
	if(!(file=fopen(path,"wb")))return -1;
	if(fwrite(hive,1,sizeof(hive),file)!=sizeof(hive)){fclose(file);return -1;}
	return fclose(file);
}

int gui_test_prepare_bcd(const char*path){
	hive_h*hive;
	hive_node_h root;
	char temp[512];
	if(gui_test_make_hive(path)<0)return -1;
	if(!(hive=hivex_open(path,HIVEX_OPEN_WRITE)))return -1;
	snprintf(temp,sizeof(temp),"%s.tmp",path);
	if(!(root=hivex_root(hive))||
		!hivex_node_add_child(hive,root,"Objects")||
		hivex_commit(hive,temp,0)<0||rename(temp,path)<0){
		unlink(temp);
		hivex_close(hive);
		return -1;
	}
	hivex_close(hive);
	return 0;
}

int gui_test_make_bigdata_hive(const char*path){
	static uint8_t hive[0xa000];
	FILE*file;
	uint32_t checksum=0;
	memset(hive,0,sizeof(hive));
	memcpy(hive,"regf",4);
	put32(hive,4,1),put32(hive,8,1);
	put32(hive,0x14,1),put32(hive,0x18,5),put32(hive,0x1c,0),put32(hive,0x20,1);
	put32(hive,0x24,0x20),put32(hive,0x28,0x9000),put32(hive,0x2c,1);
	memcpy(hive+0x1000,"hbin",4),put32(hive,0x1008,0x9000);
	put32(hive,0x1020,(uint32_t)-(int32_t)0x54);
	memcpy(hive+0x1024,"nk",2),put16(hive,0x1026,0x2c);
	put32(hive,0x1034,0xffffffff),put32(hive,0x1040,0xffffffff);
	put32(hive,0x1044,0xffffffff),put32(hive,0x1048,2);
	put32(hive,0x104c,0x80d8),put32(hive,0x1050,0x74),put32(hive,0x1054,0xffffffff);
	put16(hive,0x106c,4),memcpy(hive+0x1070,"ROOT",4);
	put32(hive,0x1074,(uint32_t)-(int32_t)0x20);
	memcpy(hive+0x1078,"sk",2),put32(hive,0x107c,0x74),put32(hive,0x1080,0x74);
	put32(hive,0x1084,1),put32(hive,0x1088,0);
	put32(hive,0x1094,8);
	put32(hive,0x109c,(uint32_t)-(int32_t)0x1c),memcpy(hive+0x10a0,"vk",2);
	put16(hive,0x10a2,3),put32(hive,0x10a4,0x8000),put32(hive,0x10a8,0xb8);
	put32(hive,0x10ac,3),put16(hive,0x10b0,1),memcpy(hive+0x10b4,"Big",3);
	put32(hive,0x10b8,(uint32_t)-(int32_t)0x10),memcpy(hive+0x10bc,"db",2);
	put16(hive,0x10be,1),put32(hive,0x10c0,0xc8);
	put32(hive,0x10c8,(uint32_t)-(int32_t)8),put32(hive,0x10cc,0xd0);
	put32(hive,0x10d0,(uint32_t)-(int32_t)0x8008);
	memset(hive+0x10d4,0x5a,0x8000);
	put32(hive,0x90d8,(uint32_t)-(int32_t)0x10),put32(hive,0x90dc,0x9c);
	put32(hive,0x90e0,0x80e8);
	put32(hive,0x90e8,(uint32_t)-(int32_t)0x20),memcpy(hive+0x90ec,"vk",2);
	put16(hive,0x90ee,5),put32(hive,0x90f0,0x80000004);
	put32(hive,0x90f4,0x00000078);
	put32(hive,0x90f8,1),put16(hive,0x90fc,1),memcpy(hive+0x9100,"Small",5);
	put32(hive,0x9108,0xef8);
	for(size_t offset=0;offset<0x1fc;offset+=4){uint32_t value=0;memcpy(&value,hive+offset,4);checksum^=value;}
	put32(hive,0x1fc,checksum);
	if(!(file=fopen(path,"wb")))return -1;
	if(fwrite(hive,1,sizeof(hive),file)!=sizeof(hive)){fclose(file);return -1;}
	return fclose(file);
}

int gui_test_make_wide_hive(const char*path,size_t count){
	const size_t name_length=8;
	const size_t nk_size=(0x50+name_length+7)&~(size_t)7;
	const size_t lf_offset=0x1100;
	const size_t lf_size=(8+count*8+7)&~(size_t)7;
	const size_t children=lf_offset+lf_size;
	const size_t children_end=children+count*nk_size;
	const size_t total=(children_end+8+0xfff)&~(size_t)0xfff;
	const size_t hbin_size=total-0x1000;
	uint8_t*hive;
	FILE*file;
	uint32_t checksum=0;
	if(!count||count>65535||!(hive=calloc(1,total)))return -1;
	memcpy(hive,"regf",4);
	put32(hive,4,1),put32(hive,8,1);
	put32(hive,0x14,1),put32(hive,0x18,5),put32(hive,0x20,1);
	put32(hive,0x24,0x20),put32(hive,0x28,hbin_size),put32(hive,0x2c,1);
	memcpy(hive+0x1000,"hbin",4),put32(hive,0x1008,hbin_size);
	put32(hive,0x1020,(uint32_t)-(int32_t)0x54);
	memcpy(hive+0x1024,"nk",2),put16(hive,0x1026,0x2c);
	put32(hive,0x1034,0xffffffff),put32(hive,0x1038,count);
	put32(hive,0x1040,lf_offset-0x1000),put32(hive,0x1044,0xffffffff);
	put32(hive,0x104c,0xffffffff),put32(hive,0x1050,0x74);
	put32(hive,0x1054,0xffffffff),put16(hive,0x106c,4);
	memcpy(hive+0x1070,"ROOT",4);
	put32(hive,0x1074,(uint32_t)-(int32_t)0x20);
	memcpy(hive+0x1078,"sk",2),put32(hive,0x107c,0x74),put32(hive,0x1080,0x74);
	put32(hive,0x1084,1),put32(hive,0x1088,0);
	put32(hive,0x1094,lf_offset-0x1094);
	put32(hive,lf_offset,(uint32_t)-(int32_t)lf_size);
	memcpy(hive+lf_offset+4,"lf",2),put16(hive,lf_offset+6,count);
	for(size_t index=0;index<count;index++){
		size_t cell=children+index*nk_size;
		char name[9];
		snprintf(name,sizeof(name),"Key%05zu",index);
		put32(hive,lf_offset+8+index*8,cell-0x1000);
		put32(hive,cell,(uint32_t)-(int32_t)nk_size);
		memcpy(hive+cell+4,"nk",2),put16(hive,cell+6,0x20);
		put32(hive,cell+0x14,0x20);
		put32(hive,cell+0x20,0xffffffff),put32(hive,cell+0x24,0xffffffff);
		put32(hive,cell+0x2c,0xffffffff),put32(hive,cell+0x30,0xffffffff);
		put32(hive,cell+0x34,0xffffffff),put16(hive,cell+0x4c,name_length);
		memcpy(hive+cell+0x50,name,name_length);
	}
	put32(hive,children_end,total-children_end);
	for(size_t offset=0;offset<0x1fc;offset+=4){
		uint32_t value=0;
		memcpy(&value,hive+offset,4),checksum^=value;
	}
	put32(hive,0x1fc,checksum);
	if(!(file=fopen(path,"wb"))){free(hive);return -1;}
	if(fwrite(hive,1,total,file)!=total){fclose(file);free(hive);return -1;}
	free(hive);
	return fclose(file);
}
