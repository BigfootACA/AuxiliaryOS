/* SPDX-License-Identifier: GPL-2.0-only */
#include"bluetoothd.h"
#include<conf.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>

/* Runtime storage remains visible when confd is restarted in this boot. */
#define TEST_DIR "/run/bluetooth-test"

static int add(struct bt_store*s,unsigned type){
	ipcbus_value*k=ipcbus_value_map();uint8_t key[16],rand[8]={0};
	memset(key,0x55+type,sizeof(key));
	ipcbus_value_set(k,"AdapterAddress",ipcbus_value_string("02:00:00:12:34:56"));
	ipcbus_value_set(k,"Address",ipcbus_value_string("01:02:03:04:05:06"));
	ipcbus_value_set(k,"AddressType",ipcbus_value_int(type));
	ipcbus_value_set(k,"LE",ipcbus_value_bool(true));
	ipcbus_value_set(k,"Authenticated",ipcbus_value_bool(type));
	ipcbus_value_set(k,"SC",ipcbus_value_bool(true));
	ipcbus_value_set(k,"Size",ipcbus_value_int(16));
	ipcbus_value_set(k,"EDIV",ipcbus_value_int(0));
	ipcbus_value_set(k,"Key",ipcbus_value_blob(key,sizeof(key)));
	ipcbus_value_set(k,"Rand",ipcbus_value_blob(rand,sizeof(rand)));
	ipcbus_writer w;const void*data=NULL;size_t size=0;
	ipcbus_writer_init(&w,NULL,0);
	int r=ipcbus_value_write(k,&w)||ipcbus_writer_finish(&w,&data,&size);
	if(!r)r=bt_store_add(s,ipcbus_view_root(data,size,NULL));
	if(data)explicit_bzero((void*)data,size);
	ipcbus_writer_fini(&w);ipcbus_value_free(k);explicit_bzero(key,sizeof(key));return r;
}

int main(int argc,char**argv){
	struct bt_store s={0};int bus=-1,result=1;
	bool restore=argc==2&&!strcmp(argv[1],"restore");
	if(mkdir(TEST_DIR,0700)<0&&errno!=EEXIST)goto done;
	if((bus=ipcbus_create())<0)goto done;
	if(conf_secret_open(bus,TEST_DIR "/store",TEST_DIR "/key",!restore)<0||bt_store_open_secret(&s,bus)<0)goto done;
	if(!restore){
		if(add(&s,0)||add(&s,1)||bt_store_save(&s))goto done;
	}else{
		unsigned seen=0;
		for(unsigned i=0;i<s.count;i++){
			int64_t type=-1;size_t size=0;bool auth=false;
			ipcbus_value_as_int(ipcbus_value_get(s.keys[i],"AddressType"),&type);
			ipcbus_value_as_bool(ipcbus_value_get(s.keys[i],"Authenticated"),&auth);
			const uint8_t*key=ipcbus_value_as_blob(ipcbus_value_get(s.keys[i],"Key"),&size);
			if(type<0||type>=2||!key||size!=16||key[0]!=0x55+type||
				key[15]!=0x55+type||auth!=(bool)type)continue;
			seen|=1U<<type;
		}
		if(seen!=3){errno=EBADMSG;goto done;}
	}
	printf("PASS: Bluetooth real secret %s preserves both LE address types\n",restore?"restore":"save");result=0;
done:
	if(result)fprintf(stderr,"Bluetooth real secret test: %s\n",strerror(errno));
	bt_store_close(&s);if(bus>=0)ipcbus_destroy(bus);return result;
}
