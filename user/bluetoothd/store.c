/* SPDX-License-Identifier: GPL-2.0-only */
#include"bluetoothd.h"
#include<conf.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static bool number(ipcbus_view key,const char*name,unsigned min,unsigned max){
	int64_t n;
	return ipcbus_view_int(ipcbus_view_get(key,name),&n)&&n>=min&&(uint64_t)n<=max;
}

static bool address_valid(const char*address,size_t len){
	if(!address||len!=17)return false;
	for(unsigned i=0;i<17;i++){
		char c=address[i];
		if(i%3==2){if(c!=':')return false;}
		else if(!((c>='0'&&c<='9')||(c>='A'&&c<='F')||(c>='a'&&c<='f')))return false;
	}
	return true;
}

bool bt_key_valid(ipcbus_view key){
	size_t len=0;
	const char*address=ipcbus_view_string(ipcbus_view_get(key,"Address"),&len);
	if(!address_valid(address,len))return false;
	address=ipcbus_view_string(ipcbus_view_get(key,"AdapterAddress"),&len);
	if(!address_valid(address,len))return false;
	bool le,flag;
	if(!ipcbus_view_bool(ipcbus_view_get(key,"LE"),&le)||
		!ipcbus_view_bool(ipcbus_view_get(key,"Authenticated"),&flag)||
		!ipcbus_view_bool(ipcbus_view_get(key,"SC"),&flag)||!number(key,"Size",16,16))return false;
	const void*secret=ipcbus_view_blob(ipcbus_view_get(key,"Key"),&len);
	if(!secret||len!=16)return false;
	if(!le)return number(key,"Type",0,8);
	if(!number(key,"AddressType",0,1)||!number(key,"EDIV",0,65535))return false;
	secret=ipcbus_view_blob(ipcbus_view_get(key,"Rand"),&len);
	if(!secret||len!=8)return false;
	if(ipcbus_view_get(key,"IRK").at){secret=ipcbus_view_blob(ipcbus_view_get(key,"IRK"),&len);if(!secret||(len&&len!=16))return false;}
	return true;
}

static void erase_key(ipcbus_value*key){
	const char*names[]={"Key","Rand","IRK"};
	for(unsigned i=0;i<sizeof(names)/sizeof(*names);i++){
		size_t len=0;void*p=(void*)ipcbus_value_as_blob(ipcbus_value_get(key,names[i]),&len);
		if(p)explicit_bzero(p,len);
	}
}

static int find_key(struct bt_store*s,ipcbus_view key){
	const char*address=ipcbus_view_string(ipcbus_view_get(key,"Address"),NULL);
	const char*local=ipcbus_view_string(ipcbus_view_get(key,"AdapterAddress"),NULL);
	bool le;ipcbus_view_bool(ipcbus_view_get(key,"LE"),&le);
	int64_t type=0;if(le)ipcbus_view_int(ipcbus_view_get(key,"AddressType"),&type);
	for(unsigned i=0;i<s->count;i++){
		ipcbus_value*old=s->keys[i];bool old_le=false;
		const char*old_addr=ipcbus_value_as_string(ipcbus_value_get(old,"Address"),NULL);
		const char*old_local=ipcbus_value_as_string(ipcbus_value_get(old,"AdapterAddress"),NULL);
		ipcbus_value_as_bool(ipcbus_value_get(old,"LE"),&old_le);
		int64_t old_type=0;if(old_le)ipcbus_value_as_int(ipcbus_value_get(old,"AddressType"),&old_type);
		if(!strcasecmp(old_addr,address)&&!strcasecmp(old_local,local)&&le==old_le&&type==old_type)return i;
	}
	return -1;
}

int bt_store_add(struct bt_store*s,ipcbus_view key){
	if(!bt_key_valid(key)){errno=EINVAL;return -1;}
	int found=find_key(s,key);
	unsigned index=found<0?s->count:(unsigned)found;
	if(index==BLUETOOTH_KEYS){errno=ENOSPC;return -1;}
	ipcbus_value*copy=ipcbus_value_from_view(key);
	if(!copy)return -1;
	erase_key(s->keys[index]);ipcbus_value_free(s->keys[index]);s->keys[index]=copy;
	if(index==s->count)s->count++;
	return 0;
}

static int secret_path(char*out,size_t size,const ipcbus_value*key,bool legacy){
	const char*local=ipcbus_value_as_string(ipcbus_value_get(key,"AdapterAddress"),NULL);
	const char*peer=ipcbus_value_as_string(ipcbus_value_get(key,"Address"),NULL);
	bool le=false;ipcbus_value_as_bool(ipcbus_value_get(key,"LE"),&le);
	int64_t type=0;if(le)ipcbus_value_as_int(ipcbus_value_get(key,"AddressType"),&type);
	if(!local||!peer){errno=EINVAL;return -1;}
	char controller[13]={0},remote[13]={0};
	for(unsigned i=0;i<6;i++)for(unsigned n=0;n<2;n++){
		char a=local[i*3+n],b=peer[i*3+n];
		controller[i*2+n]=a>='A'&&a<='F'?a-'A'+'a':a;
		remote[i*2+n]=b>='A'&&b<='F'?b-'A'+'a':b;
	}
	const char*kind=le?(legacy?"ltk":type?"ltk-random":"ltk-public"):"linkkey";
	if(snprintf(out,size,"/bluetooth/%s/%s/%s",controller,remote,kind)>=(int)size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static int bt_store_load_secret(struct bt_store*s){
	ipcbus_value*list=NULL;int r=-1;
	if(conf_secret_list(s->bus,"/bluetooth",&list)<0)return -1;
	if(ipcbus_value_type(list)!=IPCBUS_TYPE_MAP){errno=EPROTO;goto done;}
	for(unsigned legacy=0;legacy<2;legacy++)for(size_t i=0;i<ipcbus_value_count(list);i++){
		const char*path=ipcbus_value_key_at(list,i);
		if(!path||strncmp(path,"/bluetooth/",11))continue;
		const char*kind=strrchr(path,'/');
		bool old=kind&&!strcmp(kind,"/ltk");
		if(!kind||old!=legacy||(!old&&strcmp(kind,"/ltk-public")&&strcmp(kind,"/ltk-random")&&strcmp(kind,"/linkkey")))continue;
		conf_secret_buffer buffer={0};
		if(conf_secret_get(s->bus,path,&buffer)<0)goto done;
		ipcbus_view view=ipcbus_view_root(buffer.data,buffer.size,NULL);
		ipcbus_value*key=bt_key_valid(view)?ipcbus_value_from_view(view):NULL;
		char expected[CONF_PATH_MAX];
		bool valid=key&&!secret_path(expected,sizeof(expected),key,old)&&!strcasecmp(path,expected);
		if(key){erase_key(key);ipcbus_value_free(key);}
		int error=valid?(old&&find_key(s,view)>=0?0:bt_store_add(s,view)):-1;
		conf_secret_free(&buffer);
		if(error){if(!valid)errno=EBADMSG;goto done;}
	}
	r=0;
done:
	ipcbus_value_free(list);return r;
}

int bt_store_open_secret(struct bt_store*s,int bus){
	memset(s,0,sizeof(*s));s->bus=bus;
	if(bt_store_load_secret(s)<0){int saved=errno;bt_store_close(s);errno=saved;return -1;}
	s->secret=true;return 0;
}

int bt_store_reopen_secret(struct bt_store*s,int bus){
	struct bt_store next={0};
	int saved;
	if(s->secret)return 0;
	if(bt_store_open_secret(&next,bus)<0)return -1;
	/* Bonds made in memory take precedence over older persisted copies. */
	for(unsigned i=0;i<s->count;i++){
		ipcbus_writer w;const void*data=NULL;size_t size=0;
		ipcbus_writer_init(&w,NULL,0);
		int r=ipcbus_value_write(s->keys[i],&w)||ipcbus_writer_finish(&w,&data,&size);
		if(!r)r=bt_store_add(&next,ipcbus_view_root(data,size,NULL));
		saved=errno;
		if(data)explicit_bzero((void*)data,size);
		ipcbus_writer_fini(&w);errno=saved;
		if(r)goto fail;
	}
	if(bt_store_save(&next)<0)goto fail;
	bt_store_close(s);*s=next;return 0;
fail:
	saved=errno;bt_store_close(&next);errno=saved;return -1;
}

int bt_store_save(struct bt_store*s){
	if(!s->secret)return 0;
	for(unsigned i=0;i<s->count;i++){
		char path[CONF_PATH_MAX];ipcbus_writer w;const void*data=NULL;size_t size=0;
		if(secret_path(path,sizeof(path),s->keys[i],false))return -1;
		ipcbus_writer_init(&w,NULL,0);
		int r=ipcbus_value_write(s->keys[i],&w)||ipcbus_writer_finish(&w,&data,&size);
		if(!r)r=conf_secret_set(s->bus,path,CONF_SECRET_OPAQUE,data,size);
		if(data)explicit_bzero((void*)data,size);
		ipcbus_writer_fini(&w);
		if(r)return -1;
		uid_t reader=geteuid();
		if(conf_secret_access(s->bus,path,reader,getegid(),0600,&reader,1)<0)return -1;
	}
	for(unsigned i=0;i<s->count;i++){
		bool le=false;ipcbus_value_as_bool(ipcbus_value_get(s->keys[i],"LE"),&le);
		if(!le)continue;
		char path[CONF_PATH_MAX];conf_secret_buffer old={0};
		if(secret_path(path,sizeof(path),s->keys[i],true))return -1;
		if(conf_secret_get(s->bus,path,&old)<0){if(errno==ENOENT)continue;return -1;}
		ipcbus_view key=ipcbus_view_root(old.data,old.size,NULL);
		bool migrated=bt_key_valid(key)&&find_key(s,key)>=0;
		conf_secret_free(&old);
		if(migrated&&conf_secret_delete(s->bus,path)<0)return -1;
	}
	return 0;
}

void bt_store_close(struct bt_store*s){
	for(unsigned i=0;i<s->count;i++){erase_key(s->keys[i]);ipcbus_value_free(s->keys[i]);}
	memset(s,0,sizeof(*s));
}
