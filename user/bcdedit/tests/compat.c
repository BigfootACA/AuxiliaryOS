/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<bcdedit.h>
#include<hivex.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#ifndef TEST_DIRECTORY
#define TEST_DIRECTORY "/tmp"
#endif

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	fprintf(stderr,"FAIL: %s\n",message),failures++;
}

static uint8_t*read_file(const char*path,size_t*length){
	FILE*file=fopen(path,"rb");
	long size;
	uint8_t*data;
	if(!file)return NULL;
	if(fseek(file,0,SEEK_END)<0||(size=ftell(file))<0||fseek(file,0,SEEK_SET)<0){
		fclose(file);return NULL;
	}
	data=malloc(size?size:1);
	if(!data||fread(data,1,(size_t)size,file)!=(size_t)size){free(data);fclose(file);return NULL;}
	fclose(file),*length=(size_t)size;
	return data;
}

static bool timeout_bytes(const char*path,uint32_t expected){
	hive_h*hive=hivex_open(path,0);
	if(!hive)return false;
	hive_node_h objects=hivex_node_get_child(hive,hivex_root(hive),"Objects");
	hive_node_h manager=objects?hivex_node_get_child(hive,objects,"{9dea862c-5cdd-4e70-acc1-f32b344d4795}"):0;
	hive_node_h elements=manager?hivex_node_get_child(hive,manager,"Elements"):0;
	hive_node_h timeout=elements?hivex_node_get_child(hive,elements,"25000004"):0;
	hive_value_h value=timeout?hivex_node_get_value(hive,timeout,"Element"):0;
	hive_type type;
	size_t length;
	char*data=value?hivex_value_value(hive,value,&type,&length):NULL;
	uint64_t actual=0;
	for(size_t index=0;data&&index<length&&index<8;index++)
		actual|=(uint64_t)(uint8_t)data[index]<<(index*8);
	bool match=data&&type==hive_t_REG_BINARY&&length==8&&actual==expected;
	free(data),hivex_close(hive);
	return match;
}

int main(int argc,char**argv){
	size_t length,after_length;
	uint8_t*before,*after;
	const char*copy=TEST_DIRECTORY "/windows-copy.bcd";
	const char*sample=argc==2&&strcmp(argv[1],"--test")?argv[1]:TEST_DIRECTORY "/windows.bcd";
	if(argc>2)return 2;
	if(!(before=read_file(sample,&length))){
		fprintf(stderr,"real BCD compatibility: %s: %s\n",sample,strerror(errno));
		return 2;
	}
	FILE*file=fopen(copy,"wb");
	if(!file)return 2;
	if(fwrite(before,1,length,file)!=length||fclose(file)<0)return 2;
	bcd_store*store=bcd_store_open(copy,true);
	check(store&&bcd_store_commit(store)==0,"real BCD opens and commits without edits");
	bcd_store_close(store);
	after=read_file(copy,&after_length);
	check(after&&after_length==length&&!memcmp(before,after,length),"untouched real BCD is byte-identical");
	free(after);
	store=bcd_store_open(sample,false);
	bcd_object**objects=store?bcd_store_objects(store):NULL;
	check(objects&&bcd_store_object(store,"{bootmgr}"),"read the real Windows object/boot manager model");
	bcd_store*edited=bcd_store_open(copy,true);
	unsigned devices=0,ramdisks=0;
	for(size_t index=0;objects&&objects[index];index++){
		bcd_element**elements=bcd_object_elements(objects[index]);
		check(elements!=NULL,"enumerate real BCD elements");
		for(size_t entry=0;elements&&elements[entry];entry++){
			bcd_element*element=elements[entry];
			if(bcd_element_format(element)!=BCD_FORMAT_DEVICE)continue;
			size_t raw_length;
			uint8_t*raw=bcd_element_data(element,&raw_length);
			bcd_device*device=bcd_element_device(element);
			check(raw&&device&&raw_length==device->length&&raw[0x10]==device->type,
				"real Windows device records decode at the independent documented offset");
			char*editable=device?bcd_device_text(device):NULL;
			bcd_object*object=bcd_store_object(edited,bcd_object_key(objects[index]));
			bcd_element*copied=bcd_object_element_by_type(object,bcd_element_type(element));
			check(editable&&copied&&bcd_element_set_device_text(copied,editable)==0,
				"save the real device text without editing its fields");
			size_t copied_length;
			void*copied_data=copied?bcd_element_data(copied,&copied_length):NULL;
			check(copied_data&&raw&&copied_length==raw_length&&!memcmp(copied_data,raw,raw_length),
				"real device save preserves every opaque and known byte");
			free(editable),free(copied_data);
			if(device&&device->type==BCD_DEVICE_DISK){
				char*path=bcd_device_path(device),*text=bcd_device_text(device);
				check(path&&path[0]=='\\'&&text&&!strncmp(text,"ramdisk=[",9),
					"real Windows ramdisk decodes its nested device, options and path");
				free(path),free(text),ramdisks++;
			}
			free(raw),bcd_device_free(device),devices++;
		}
		free(elements);
	}
	check(devices&&ramdisks,"real BCD sample exercises device and ramdisk data");
	bcd_object*manager=bcd_store_object(edited,"{bootmgr}");
	check(manager&&bcd_object_set_description(manager,"Compatibility test")==0&&
		bcd_store_set_timeout(edited,37)==0&&bcd_store_commit(edited)==0,
		"edit description and timeout only on a writable copy of the real store");
	bcd_store_close(edited);
	check(timeout_bytes(copy,37),"hivex reads binary type and eight canonical timeout bytes on the real copy");
	edited=bcd_store_open(copy,false);
	for(size_t index=0;objects&&objects[index];index++){
		bcd_object*object=bcd_store_object(edited,bcd_object_key(objects[index]));
		bcd_element**elements=bcd_object_elements(objects[index]);
		for(size_t entry=0;elements&&elements[entry];entry++){
			uint32_t type=bcd_element_type(elements[entry]);
			if(bcd_object_alias(objects[index])&&!strcmp(bcd_object_alias(objects[index]),"bootmgr")&&
				(type==0x12000004||type==0x25000004))continue;
			size_t original_length,copy_length;
			void*original=bcd_element_data(elements[entry],&original_length);
			void*updated=bcd_element_data(bcd_object_element_by_type(object,type),&copy_length);
			check(original&&updated&&original_length==copy_length&&
				!memcmp(original,updated,original_length),"real BCD unedited element bytes survive commit");
			free(original),free(updated);
		}
		free(elements);
	}
	free(objects),bcd_store_close(store),bcd_store_close(edited);
	after=read_file(sample,&after_length);
	check(after&&after_length==length&&!memcmp(before,after,length),"read-only real input remains untouched");
	free(before),free(after),unlink(copy);
	printf("real BCD compatibility: %u failure(s), %u device(s), %u ramdisk(s)\n",
		failures,devices,ramdisks);
	return failures?1:0;
}
