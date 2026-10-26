/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"hivex.h"
#include"../../gui/tests/hive-fixture.h"
#include"../../../libs/hivex/lib/hivex-internal.h"
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#ifndef TEST_DIRECTORY
#define TEST_DIRECTORY "/tmp"
#endif

static unsigned failures;

static void check(bool ok,const char*message){
	if(!ok)fprintf(stderr,"FAIL: %s\n",message),failures++;
}

static uint8_t*read_file(const char*path,size_t*length){
	FILE*file=fopen(path,"rb");
	long size;
	uint8_t*data;
	if(!file||fseek(file,0,SEEK_END)<0||(size=ftell(file))<0||
		fseek(file,0,SEEK_SET)<0){if(file)fclose(file);return NULL;}
	if(!(data=malloc((size_t)size))){fclose(file);return NULL;}
	if(fread(data,1,(size_t)size,file)!=(size_t)size){free(data);fclose(file);return NULL;}
	fclose(file),*length=(size_t)size;
	return data;
}

static int write_file(const char*path,const void*data,size_t length){
	FILE*file=fopen(path,"wb");
	if(!file)return -1;
	int result=fwrite(data,1,length,file)==length?0:-1;
	if(fclose(file)<0)result=-1;
	return result;
}

static void put32(void*data,size_t offset,uint32_t value){
	memcpy((uint8_t*)data+offset,&value,4);
}

static int fix_checksum(const char*path){
	uint8_t*data;
	size_t length;
	uint32_t checksum=0;
	if(!(data=read_file(path,&length))||length<0x200)return -1;
	for(size_t offset=0;offset<0x1fc;offset+=4){
		uint32_t value;
		memcpy(&value,data+offset,4),checksum^=value;
	}
	put32(data,0x1fc,checksum);
	int result=write_file(path,data,length);
	free(data);
	return result;
}

static hive_value_h big_value(hive_h*hive){
	return hivex_node_get_value(hive,hivex_root(hive),"Big");
}

static void test_big_data(void){
	const char*path=TEST_DIRECTORY "/hive-parsing-big.hive";
	check(gui_test_make_bigdata_hive(path)==0,"create a consistent db hive");
	hive_h*hive=hivex_open(path,HIVEX_OPEN_WRITE);
	hive_value_h value=hive?big_value(hive):0;
	hive_type type;
	size_t length;
	char*data=hive&&value?hivex_value_value(hive,value,&type,&length):NULL;
	check(data&&type==hive_t_REG_BINARY&&length==0x8000&&
		(uint8_t)data[0]==0x5a&&(uint8_t)data[length-1]==0x5a,
		"db value returns its declared bytes");
	free(data),data=hive&&value?hivex_value_value(hive,value,NULL,NULL):NULL;
	check(data&&(uint8_t)data[0]==0x5a,"db value accepts NULL type and length outputs");
	free(data);
	hive_set_value replacement={.key="Small",.t=hive_t_REG_SZ,.len=0,.value=""};
	errno=0;
	check(hivex_node_set_value(hive,hivex_root(hive),&replacement,0)<0&&errno==EFBIG,
		"a key containing a db value refuses flat-cell rewrites");
	hivex_close(hive),unlink(path);

	check(gui_test_make_hive(path)==0,"create a flat hive for a large write");
	hive=hivex_open(path,HIVEX_OPEN_WRITE);
	char*large=calloc(16345,1);
	hive_set_value entry={.key="Large",.t=hive_t_REG_BINARY,.len=16345,.value=large};
	errno=0;
	check(large&&hivex_node_set_value(hive,hivex_root(hive),&entry,0)<0&&errno==EFBIG,
		"new values that require db layout are rejected");
	free(large),hivex_close(hive),unlink(path);
}

static void test_malformed_db(void){
	const char*path=TEST_DIRECTORY "/hive-parsing-db.hive";
	size_t length;
	uint8_t*data;
	check(gui_test_make_bigdata_hive(path)==0&&(data=read_file(path,&length))!=NULL,
		"read a valid db fixture");
	put32(data,0x10be,2);
	check(write_file(path,data,length)==0,"declare more fragments than the block list holds");
	hive_h*hive=hivex_open(path,HIVEX_OPEN_WRITE);
	hive_value_h value=hive?big_value(hive):0;
	errno=0;
	check(!hivex_value_value(hive,value,NULL,NULL)&&errno==EINVAL,
		"a short db block list is rejected before reading it");
	hivex_close(hive),free(data),unlink(path);

	check(gui_test_make_bigdata_hive(path)==0&&(data=read_file(path,&length))!=NULL,
		"read another valid db fixture");
	put32(data,0x10b8,(uint32_t)-(int32_t)8);
	put32(data,0x10c0,(uint32_t)-(int32_t)8),put32(data,0x10c4,0xc8);
	put32(data,0x10c8,(uint32_t)-(int32_t)0x8008);
	memset(data+0x10cc,0x5a,0x8000),put32(data,0x90d0,0xf30);
	check(write_file(path,data,length)==0,"build a short db record with a valid cell chain");
	hive=hivex_open(path,HIVEX_OPEN_WRITE),value=hive?big_value(hive):0;
	errno=0;
	check(!hivex_value_value(hive,value,NULL,NULL)&&errno==EINVAL,
		"a db record shorter than its header is rejected");
	hivex_close(hive),free(data),unlink(path);
}

static void test_short_records(void){
	const char*path=TEST_DIRECTORY "/hive-parsing-short.hive";
	size_t length;
	uint8_t*data;
	check(gui_test_make_hive(path)==0&&(data=read_file(path,&length))!=NULL,
		"read a base hive for short-record fixtures");
	put32(data,0x1020,(uint32_t)-(int32_t)8),put32(data,0x1028,0xfd8);
	check(write_file(path,data,length)==0,"write a short root record");
	hive_h*hive=hivex_open(path,HIVEX_OPEN_WRITE);
	check(hive&&!hivex_node_name(hive,hivex_root(hive)),
		"a short nk record is rejected by node name reads");
	hivex_close(hive),free(data),unlink(path);

	check(gui_test_make_bigdata_hive(path)==0&&(data=read_file(path,&length))!=NULL,
		"read a db hive for a short value record");
	put32(data,0x109c,(uint32_t)-(int32_t)8),put32(data,0x10a4,0x8f5c);
	check(write_file(path,data,length)==0,"write a short vk record");
	hive=hivex_open(path,HIVEX_OPEN_WRITE),errno=0;
	check(hive&&!hivex_node_values(hive,hivex_root(hive))&&errno,
		"a short vk record is rejected by value enumeration");
	hivex_close(hive),free(data),unlink(path);

	check(gui_test_make_hive(path)==0&&(data=read_file(path,&length))!=NULL,
		"read a base hive for a short sk record");
	put32(data,0x1074,(uint32_t)-(int32_t)8),put32(data,0x107c,0xf84);
	check(write_file(path,data,length)==0,"write a short sk record");
	hive=hivex_open(path,HIVEX_OPEN_WRITE),errno=0;
	check(hive&&!hivex_node_add_child(hive,hivex_root(hive),"Child"),
		"a short parent sk record is rejected before refcount mutation");
	hivex_close(hive),free(data),unlink(path);
}

static void test_header_recovery(void){
	const char*path=TEST_DIRECTORY "/hive-parsing-header.hive";
	hive_set_value entry={.key="Name",.t=hive_t_REG_SZ,.len=0,.value=""};
	check(gui_test_make_bigdata_hive(path)==0,"create a recovery fixture");
	size_t length;
	uint8_t*data=read_file(path,&length);
	put32(data,8,2);
	check(data&&write_file(path,data,length)==0&&fix_checksum(path)==0,
		"mark the fixture with mismatched sequence numbers");
	hive_h*hive=hivex_open(path,HIVEX_OPEN_WRITE);
	errno=0;
	check(hive&&hivex_node_set_value(hive,hivex_root(hive),&entry,0)<0&&errno==EROFS,
		"a dirty hive refuses value writes");
	hivex_close(hive),free(data),unlink(path);

	check(gui_test_make_bigdata_hive(path)==0&&(data=read_file(path,&length))!=NULL,
		"read a fixture for a truncated hbin");
	put32(data,0x28,0x11000);
	check(write_file(path,data,length)==0&&fix_checksum(path)==0,
		"declare an hbin extent beyond the file");
	hive=hivex_open(path,HIVEX_OPEN_WRITE),errno=0;
	check(hive&&hivex_node_set_value(hive,hivex_root(hive),&entry,0)<0&&errno==EROFS,
		"a truncated hive cannot be modified or freed as a mapping");
	hivex_close(hive),free(data),unlink(path);
}

static void test_delete_preflight(void){
	const char*path=TEST_DIRECTORY "/hive-parsing-delete.hive";
	check(gui_test_make_hive(path)==0,"create a delete fixture");
	hive_h*hive=hivex_open(path,HIVEX_OPEN_WRITE);
	hive_node_h root=hive?hivex_root(hive):0;
	hive_node_h child=hive?hivex_node_add_child(hive,root,"Child"):0;
	check(child,"add a child for delete validation");
	struct ntreg_nk_record *child_nk =
		(struct ntreg_nk_record*)((char*)hive->addr+child);
	child_nk->classname=htole32(0x1000);
	errno=0;
	check(hivex_node_delete_child(hive,child)<0&&errno==EFAULT&&
		hivex_node_get_child(hive,root,"Child")==child,
		"invalid classname is rejected before any subtree block is freed");
	child_nk->classname=htole32(0xffffffff);
	struct ntreg_nk_record *root_nk =
		(struct ntreg_nk_record*)((char*)hive->addr+root);
	size_t list=le32toh(root_nk->subkey_lf)+0x1000;
	((struct ntreg_hbin_block*)((char*)hive->addr+list))->id[1]='i';
	check(hivex_node_delete_child(hive,child)==0&&
		!hivex_node_get_child(hive,root,"Child"),
		"delete removes a child from an li parent link");
	hivex_close(hive),unlink(path);

	check(gui_test_make_hive(path)==0,"create a shared-data delete fixture");
	hive=hivex_open(path,HIVEX_OPEN_WRITE),root=hive?hivex_root(hive):0;
	child=hive?hivex_node_add_child(hive,root,"Child"):0;
	char value[8]={1,2,3,4,5,6,7,8};
	hive_set_value one={.key="One",.t=hive_t_REG_BINARY,.len=8,.value=value};
	hive_set_value two={.key="Two",.t=hive_t_REG_BINARY,.len=8,.value=value};
	hive_value_h*values=NULL;
	check(child&&hivex_node_set_value(hive,child,&one,0)==0&&
		hivex_node_set_value(hive,child,&two,0)==0&&
		(values=hivex_node_values(hive,child))&&values[0]&&values[1],
		"prepare two non-inline values");
	struct ntreg_vk_record *first=(struct ntreg_vk_record*)((char*)hive->addr+values[0]);
	struct ntreg_vk_record *second=(struct ntreg_vk_record*)((char*)hive->addr+values[1]);
	second->data_offset=first->data_offset;
	check(hivex_node_delete_child(hive,child)<0&&
		hivex_node_get_child(hive,root,"Child")==child,
		"shared value data is rejected before deletion");
	free(values),second->data_offset=htole32(0xffffff),hivex_close(hive),unlink(path);

	check(gui_test_make_hive(path)==0,"create a duplicate-vk delete fixture");
	hive=hivex_open(path,HIVEX_OPEN_WRITE),root=hive?hivex_root(hive):0;
	child=hive?hivex_node_add_child(hive,root,"Child"):0;
	check(child&&hivex_node_set_value(hive,child,&one,0)==0&&
		hivex_node_set_value(hive,child,&two,0)==0,
		"prepare two value-list entries");
	struct ntreg_nk_record *nk=(struct ntreg_nk_record*)((char*)hive->addr+child);
	struct ntreg_value_list *vlist=(struct ntreg_value_list*)
		((char*)hive->addr+le32toh(nk->vallist)+0x1000);
	vlist->offset[1]=vlist->offset[0];
	check(hivex_node_delete_child(hive,child)<0,
		"a duplicate vk in the value list is rejected before deletion");
	hivex_close(hive),unlink(path);

	check(gui_test_make_hive(path)==0,"create an sk refcount fixture");
	hive=hivex_open(path,HIVEX_OPEN_WRITE),root=hive?hivex_root(hive):0;
	child=hive?hivex_node_add_child(hive,root,"Child"):0;
	hive_node_h grandchild=child?hivex_node_add_child(hive,child,"Grand"):0;
	nk=(struct ntreg_nk_record*)((char*)hive->addr+child);
	size_t sk=le32toh(nk->sk)+0x1000;
	struct ntreg_sk_record *sk_record=(struct ntreg_sk_record*)
		((char*)hive->addr+sk);
	check(grandchild&&le32toh(sk_record->refcount)==3,
		"prepare nodes sharing an sk record");
	sk_record->refcount=htole32(1);
	errno=0;
	check(hivex_node_delete_child(hive,child)<0&&errno==EFAULT&&
		hivex_node_get_child(hive,root,"Child")==child,
		"an sk refcount below its subtree references is rejected");
	sk_record->refcount=htole32(3);
	((struct ntreg_nk_record*)((char*)hive->addr+grandchild))->classname=htole32(0xffffffff);
	nk->classname=htole32(sk-0x1000);
	errno=0;
	check(hivex_node_delete_child(hive,child)<0&&errno==EFAULT&&
		hivex_node_get_child(hive,root,"Child")==child,
		"a classname aliasing an sk is rejected before deletion");
	nk->classname=htole32(0xffffffff);
	check(hivex_node_delete_child(hive,child)==0,
		"the subtree deletes after its sk references are valid");
	hivex_close(hive),unlink(path);
}

int main(void){
	test_big_data();
	test_malformed_db();
	test_short_records();
	test_header_recovery();
	test_delete_preflight();
	printf("hivex parsing tests: %u failure(s)\n",failures);
	return failures?1:0;
}
