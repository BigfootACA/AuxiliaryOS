/* SPDX-License-Identifier: GPL-2.0-only */
#include"bluetoothd.h"
#include<conf.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static unsigned passed,failed,accesses;
static bool available;
static ipcbus_value*entries;
static void check(bool ok,const char*text){if(ok)passed++;else{failed++;printf("FAIL: %s (%s)\n",text,strerror(errno));}}

int conf_secret_set(int bus,const char*path,int kind,const void*data,size_t size){
	(void)bus;
	if(!available){errno=ENOENT;return -1;}
	if(kind!=CONF_SECRET_OPAQUE||strncmp(path,"/bluetooth/",11)||strchr(path,':')){errno=EINVAL;return -1;}
	return ipcbus_value_set(entries,path,ipcbus_value_blob(data,size));
}

int conf_secret_get(int bus,const char*path,conf_secret_buffer*out){
	(void)bus;*out=(conf_secret_buffer){0};
	size_t size=0;const void*data=ipcbus_value_as_blob(ipcbus_value_get(entries,path),&size);
	if(!available||!data){errno=ENOENT;return -1;}
	if(!(out->data=malloc(size?:1)))return -1;
	memcpy(out->data,data,size);out->size=size;return 0;
}

void conf_secret_free(conf_secret_buffer*out){
	if(out->data){explicit_bzero(out->data,out->size);free(out->data);}
	*out=(conf_secret_buffer){0};
}

int conf_secret_list(int bus,const char*path,ipcbus_value**out){
	(void)bus;
	if(!available){errno=ENOENT;return -1;}
	if(strcmp(path,"/bluetooth")){errno=EINVAL;return -1;}
	if(!(*out=ipcbus_value_map()))return -1;
	for(size_t i=0;i<ipcbus_value_count(entries);i++){
		const char*name=ipcbus_value_key_at(entries,i);
		if(ipcbus_value_type(ipcbus_value_get(entries,name))==IPCBUS_TYPE_BLOB)
			ipcbus_value_set(*out,name,ipcbus_value_int(CONF_SECRET_OPAQUE));
	}
	return 0;
}

int conf_secret_access(int bus,const char*path,uid_t uid,gid_t gid,mode_t mode,const uid_t*readers,size_t count){
	(void)bus;(void)path;
	if(uid!=geteuid()||gid!=getegid()||mode!=0600||count!=1||readers[0]!=uid){errno=EACCES;return -1;}
	accesses++;return 0;
}

int conf_secret_delete(int bus,const char*path){
	(void)bus;return ipcbus_value_set(entries,path,ipcbus_value_null());
}

static ipcbus_view make_key(ipcbus_writer*w,uint8_t byte,unsigned type){
	uint8_t secret[16],random[8]={0};memset(secret,byte,sizeof(secret));
	ipcbus_writer_init(w,NULL,0);ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Address");ipcbus_write_string(w,"01:02:03:04:05:06");
	ipcbus_write_key(w,"AdapterAddress");ipcbus_write_string(w,"02:00:00:12:34:56");
	ipcbus_write_key(w,"LE");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"AddressType");ipcbus_write_int(w,type);
	ipcbus_write_key(w,"Key");ipcbus_write_blob(w,secret,16);
	ipcbus_write_key(w,"Rand");ipcbus_write_blob(w,random,8);
	ipcbus_write_key(w,"Size");ipcbus_write_int(w,16);
	ipcbus_write_key(w,"EDIV");ipcbus_write_int(w,0);
	ipcbus_write_key(w,"Authenticated");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"SC");ipcbus_write_bool(w,true);ipcbus_write_map_end(w);
	const void*data;size_t size;
	if(ipcbus_writer_finish(w,&data,&size))return (ipcbus_view){0};
	return ipcbus_view_root(data,size,NULL);
}

static int seed(const char*path,uint8_t byte,unsigned type){
	ipcbus_writer w;make_key(&w,byte,type);const void*data;size_t size;
	int r=ipcbus_writer_finish(&w,&data,&size);
	if(!r)r=conf_secret_set(0,path,CONF_SECRET_OPAQUE,data,size);
	ipcbus_writer_fini(&w);return r;
}

static bool contains(struct bt_store*s,unsigned type,uint8_t byte){
	for(unsigned i=0;i<s->count;i++){
		int64_t value=-1;size_t size=0;
		ipcbus_value_as_int(ipcbus_value_get(s->keys[i],"AddressType"),&value);
		const uint8_t*data=ipcbus_value_as_blob(ipcbus_value_get(s->keys[i],"Key"),&size);
		if(value==type&&data&&size==16&&data[0]==byte&&data[15]==byte)return true;
	}
	return false;
}

int main(void){
	struct bt_store a={0},b={0};ipcbus_writer w;conf_secret_buffer blob={0};
	entries=ipcbus_value_map();if(!entries)return 1;
	check(bt_store_open_secret(&a,0)<0&&!a.secret&&!a.count,"missing endpoint leaves an empty memory store");
	ipcbus_view key=make_key(&w,0x55,0);
	check(bt_key_valid(key)&&!bt_store_add(&a,key)&&a.count==1&&!bt_store_save(&a),"bonds remain usable without persistence");
	ipcbus_writer_fini(&w);
	check(bt_store_reopen_secret(&a,0)<0&&!a.secret&&a.count==1&&contains(&a,0,0x55),
		"failed backend retry preserves bonds created in memory");
	available=true;
	check(!seed("/bluetooth/020000123456/010203040506/ltk-public",0x44,0)&&
		!seed("/bluetooth/020000123456/010203040506/ltk-random",0x66,1),
		"prepare older persisted bonds before the backend becomes available");
	check(!bt_store_reopen_secret(&a,0)&&a.secret&&a.count==2&&
		contains(&a,0,0x55)&&contains(&a,1,0x66),
		"late backend attachment merges stored bonds with newer memory bonds");
	check(!bt_store_open_secret(&b,0)&&b.count==2&&contains(&b,0,0x55)&&contains(&b,1,0x66),
		"bonds retained during startup become persistent after attachment");
	bt_store_close(&b);bt_store_close(&a);
	check(!a.count&&!a.secret,"closing the store erases memory bonds");
	ipcbus_value_free(entries);entries=ipcbus_value_map();
	available=true;
	check(!bt_store_open_secret(&a,0)&&a.secret&&!a.count,"enumerate an empty owner subtree");
	key=make_key(&w,0x55,0);check(!bt_store_add(&a,key)&&!bt_store_save(&a),"save the public LE identity");ipcbus_writer_fini(&w);
	key=make_key(&w,0x66,1);check(!bt_store_add(&a,key)&&a.count==2&&!bt_store_save(&a),"same address bytes with random type preserve both bonds");ipcbus_writer_fini(&w);
	check(accesses>=3,"all opaque records receive owner-only access");
	check(!bt_store_open_secret(&b,0)&&b.count==2&&contains(&b,0,0x55)&&contains(&b,1,0x66),"List/Get restore both address types and exact key bytes");bt_store_close(&b);
	key=make_key(&w,0x77,0);check(!bt_store_add(&a,key)&&a.count==2&&!bt_store_save(&a),"re-pairing replaces only the matching identity type");ipcbus_writer_fini(&w);
	check(!bt_store_open_secret(&b,0)&&contains(&b,0,0x77)&&contains(&b,1,0x66),"replacement does not overwrite the other type");bt_store_close(&b);
	key=make_key(&w,0x88,2);check(!bt_key_valid(key)&&bt_store_add(&a,key)<0,"reject unsupported identity types");ipcbus_writer_fini(&w);bt_store_close(&a);
	ipcbus_value_free(entries);entries=ipcbus_value_map();
	const char*old="/bluetooth/020000123456/010203040506/ltk";
	check(!seed(old,0x33,1)&&!bt_store_open_secret(&a,0)&&a.count==1&&contains(&a,1,0x33),"legacy untyped paths use the blob's address type");
	check(!bt_store_save(&a)&&conf_secret_get(0,old,&blob)<0&&errno==ENOENT,"legacy paths are removed only after typed records are saved");
	check(!bt_store_open_secret(&b,0)&&contains(&b,1,0x33),"migrated random identity restores from its typed path");bt_store_close(&a);bt_store_close(&b);
	check(!seed(old,0x11,0)&&!seed("/bluetooth/020000123456/010203040506/ltk-public",0x77,0)&&
		!bt_store_open_secret(&a,0)&&a.count==2&&contains(&a,0,0x77)&&contains(&a,1,0x33),"typed records take precedence over stale legacy aliases");
	bt_store_close(&a);
	uint8_t bad[]={1,2,3};conf_secret_set(0,old,CONF_SECRET_OPAQUE,bad,sizeof(bad));
	check(bt_store_open_secret(&b,0)<0&&!b.count&&!b.secret,"malformed records cannot leave a partial restore");
	conf_secret_delete(0,old);
	check(!seed("/bluetooth/020000123456/010203040507/ltk-public",0x44,0)&&bt_store_open_secret(&b,0)<0&&!b.count,
		"reject a secret path that names a different peer");
	conf_secret_delete(0,"/bluetooth/020000123456/010203040507/ltk-public");
	seed("/bluetooth/020000123456/010203040506/ltk-random",0x44,0);
	check(bt_store_open_secret(&b,0)<0&&!b.count,"typed paths must agree with the blob's address type");
	bt_store_close(&a);bt_store_close(&b);conf_secret_free(&blob);ipcbus_value_free(entries);
	char address[18];
	const uint8_t factory[]={0x02,0x11,0x22,0x33,0x44,0x55};
	check(bt_address_from_bytes(factory,6,address)&&!strcmp(address,"02:11:22:33:44:55"),
		"a factory address file reads most significant byte first");
	const uint8_t group[]={0x55,0x44,0x33,0x22,0x11,0x02};
	check(!bt_address_from_bytes(group,6,address),"reject an address with the group bit set");
	const uint8_t blank[6]={0};
	check(!bt_address_from_bytes(blank,6,address),"reject an unwritten address file");
	check(!bt_address_from_bytes(factory,5,address),"reject a short address file");
	printf("bluetoothd key store self test done: %u passed, %u failed\n",passed,failed);return failed?1:0;
}
