/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../secret.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

static ipcbus_method_cb callbacks[12];
static void*contexts[12];
static const char*names[12];
static unsigned count,failed;
static unsigned char result[8192] __attribute__((aligned(8)));
static size_t result_size;
static uid_t peer_uid;
static gid_t peer_gid;

int ipcbus_set_policy(int bus,const char*path,uid_t uid,int64_t gid){
	(void)bus,(void)path,(void)uid,(void)gid;return 0;
}

int ipcbus_create_method_ex(int bus,const char*path,const char*name,uint32_t flags,ipcbus_method_cb cb,void*userdata){
	(void)bus,(void)path;
	if(flags!=IPCBUS_REG_SECRET||count>=12)return -1;
	names[count]=name;callbacks[count]=cb;contexts[count]=userdata;return count++;
}

int ipcbus_reply_writer(ipcbus_call*call,int32_t status,ipcbus_writer*w){
	(void)call;
	if(status||w->error||w->len>sizeof(result))return -1;
	memcpy(result,w->buf,w->len);result_size=w->len;return 0;
}

static int request(const char*name,const char*path,const char*tag,const char*key,int kind,
	const void*value,size_t size,uid_t owner,gid_t group,mode_t mode,uid_t reader){
	ipcbus_writer w;
	ipcbus_message m={.uid=peer_uid,.gid=peer_gid};
	int r=-ENOSYS;
	explicit_bzero(result,sizeof(result));result_size=0;
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	if(path){ipcbus_write_key(&w,"path");ipcbus_write_string(&w,path);}
	if(tag){ipcbus_write_key(&w,"tag");ipcbus_write_string(&w,tag);}
	if(key){ipcbus_write_key(&w,"key");ipcbus_write_string(&w,key);}
	if(kind){ipcbus_write_key(&w,"kind");ipcbus_write_int(&w,kind);}
	if(value){ipcbus_write_key(&w,"value");ipcbus_write_blob(&w,value,size);}
	ipcbus_write_key(&w,"uid");ipcbus_write_int(&w,owner);
	ipcbus_write_key(&w,"gid");ipcbus_write_int(&w,group);
	ipcbus_write_key(&w,"mode");ipcbus_write_int(&w,mode);
	ipcbus_write_key(&w,"readers");ipcbus_write_array_begin(&w);
	if(reader)ipcbus_write_int(&w,reader);
	ipcbus_write_array_end(&w);ipcbus_write_map_end(&w);
	m.value=ipcbus_view_root(w.buf,w.len,NULL);
	for(unsigned i=0;i<count;i++)if(!strcmp(names[i],name))r=callbacks[i](0,NULL,&m,contexts[i]);
	ipcbus_writer_fini(&w);return r;
}

static int call(const char*name,const char*path,const char*key,int kind,const char*value){
	return request(name,path,NULL,key,kind,value,value?strlen(value):0,0,0,0600,0);
}

static int verify(const char*path,const char*tag,const char*value){
	return request("Verify",path,tag,NULL,0,value,strlen(value),0,0,0600,0);
}

static void check(bool ok,const char*name){
	printf("secret service: %s: %s\n",ok?"ok":"FAIL",name);
	if(!ok)failed++;
}

static bool match(void){
	bool value=false;
	return ipcbus_view_bool(ipcbus_view_root(result,result_size,NULL),&value)&&value;
}

static bool listed(const char*path){
	int64_t kind;
	return ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(result,result_size,NULL),path),&kind)&&
		kind==CONF_SECRET_OPAQUE;
}

int main(void){
	confd_secrets secrets={0};
	confd_store store={0};
	char dir[]="/tmp/confd-service-host-XXXXXX",file[256],key[256];
	const char*canary="confd-service-private-canary",*password="confd-service-test-password";
	check(mkdtemp(dir)!=NULL,"create private test directory");
	snprintf(file,sizeof(file),"%s/store",dir);snprintf(key,sizeof(key),"%s/key",dir);
	check(confd_secret_register(0,&secrets,&store)==0,"all service methods request monitor exclusion");
	check(call("Open",file,key,0,NULL)==-ENOENT,"missing key explicitly rejects Open");
	ipcbus_writer pending;
	ipcbus_writer_init(&pending,NULL,0);ipcbus_write_string(&pending,"9be3e0a3");
	check(confd_set(&store,"/desktop/shell/lock_pin_hash",ipcbus_view_root(pending.buf,pending.len,NULL),false)<0&&
		!store.root&&call("MigrationPending",NULL,NULL,0,NULL)==0&&match(),
		"failed migration retains no hash and reports that the desktop must stay locked");
	ipcbus_writer_fini(&pending);
	check(call("Initialize",file,key,0,NULL)==0,"initialize encrypted store");
	check(call("Set","/wifi/test/psk",NULL,CONF_SECRET_OPAQUE,canary)==0,"write opaque secret");
	peer_uid=1005;peer_gid=1005;
	check(call("Get","/wifi/test/psk",NULL,0,NULL)==-EACCES&&
		call("Set","/wifi/test/psk",NULL,CONF_SECRET_OPAQUE,"bad")==-EACCES&&
		call("Open",file,key,0,NULL)==-EACCES,"denied peer cannot read, write or claim root in arguments");
	peer_uid=0;peer_gid=0;
	check(request("SetAccess","/wifi/test/psk",NULL,NULL,0,NULL,0,1001,1002,0640,1003)==0,"set owner, group and reader");
	check(call("Set","/wifi/test/irk",NULL,CONF_SECRET_OPAQUE,canary)==0&&
		request("SetAccess","/wifi/test/irk",NULL,NULL,0,NULL,0,1001,1002,0600,0)==0,
		"provision a second binary entry for owner enumeration");
	peer_uid=1001;
	check(call("Get","/wifi/test/psk",NULL,0,NULL)==0,"owner read allowed");
	check(call("List","/wifi",NULL,0,NULL)==0&&listed("/wifi/test/psk")&&
		listed("/wifi/test/irk")&&!memmem(result,result_size,canary,strlen(canary)),
		"owner lists binary subtree paths and kinds without values");
	peer_uid=1004;peer_gid=1002;
	check(call("Get","/wifi/test/psk",NULL,0,NULL)==0&&
		call("Set","/wifi/test/psk",NULL,CONF_SECRET_OPAQUE,"bad")==-EACCES,"group read does not grant write");
	peer_uid=1003;peer_gid=1003;
	check(call("Get","/wifi/test/psk",NULL,0,NULL)==0&&
		request("SetAccess","/wifi/test/psk",NULL,NULL,0,NULL,0,1003,1003,0666,0)==-EACCES,"reader cannot take ownership");
	check(call("List","/wifi",NULL,0,NULL)==0&&
		!ipcbus_view_count(ipcbus_view_root(result,result_size,NULL)),
		"reader cannot enumerate an owner's binary subtree");
	peer_uid=0;peer_gid=0;
	check(call("Set","/users/test/password",NULL,CONF_SECRET_PASSWORD,password)==0&&
		request("SetAccess","/users/test/password",NULL,NULL,0,NULL,0,0,0,0644,0)==0,"hash plaintext password");
	peer_uid=1005;
	check(call("Get","/users/test/password",NULL,0,NULL)==-EACCES,"hash remains root-only despite mode");
	for(unsigned i=0;i<5;i++)if(verify("/users/test/password","peer","wrong")||match())failed++;
	check(verify("/users/test/password","peer",password)==-EAGAIN,
		"five failures limit one uid and one password entry");
	check(verify("/users/test/password","other",password)==0&&match(),
		"a different caller tag has a separate verification budget");
	peer_uid=1006;
	check(verify("/users/test/password","peer",password)==0&&match(),
		"another uid is not locked out by that entry's failures");
	peer_uid=0;
	check(call("Set","/users/second",NULL,CONF_SECRET_PASSWORD,password)==0&&
		request("SetAccess","/users/second",NULL,NULL,0,NULL,0,0,0,0644,0)==0,
		"provision a second password entry");
	peer_uid=1005;
	check(verify("/users/second","peer",password)==0&&match(),
		"one entry's failures do not lock another entry");
	peer_uid=0;
	confd_secret_clear(&secrets);
	check(call("Open",file,key,0,NULL)==0&&call("Get","/wifi/test/psk",NULL,0,NULL)==0,"reopen encrypted entries without a plaintext cache");
	confd_store next={0};
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_string(&w,"9be3e0a3");
	check(confd_clone(&store,&next)==0&&confd_set(&next,"/desktop/shell/lock_pin_hash",
		ipcbus_view_root(w.buf,w.len,NULL),false)==0,"legacy PIN import commits through secret migration");
	confd_node*n=confd_lookup(&next,"/desktop/shell/lock_pin_hash",4);
	check(n&&!strcmp(ipcbus_value_as_string(n->value,NULL),"stored"),"ordinary tree retains only a PIN marker");
	check(call("MigrationPending",NULL,NULL,0,NULL)==0&&!match(),"successful migration clears the pending lock state");
	ipcbus_writer_fini(&w);confd_clear(&next);
	explicit_bzero(secrets.rates,sizeof(*secrets.rates)*CONFD_SECRET_RATES);
	check(verify("/desktop/lock-pin","pin","1234")==0&&match(),"legacy PIN verifies and upgrades to SHA512-crypt");
	check(call("Get","/desktop/lock-pin",NULL,0,NULL)==0&&
		!memcmp(ipcbus_view_blob(ipcbus_view_root(result,result_size,NULL),NULL),"$6$",3),
		"successful legacy verification persists the upgraded hash");
	check(call("Set","/users/imported",NULL,CONF_SECRET_HASH,
		"$6$salt$IxDD3jeSOb5eB1CX5LBsqZFVkJdido3OUILO5Ifz5g/FTFQwC0pX9cxnAMNB0DrFq2.wanrClYfIpEnXfPknH.")==0&&
		call("Set","/users/imported",NULL,CONF_SECRET_HASH,"$1$weak$invalid")==-EINVAL,
		"accept crypt-format hashes and reject unsupported schemes");
	void*bytes=NULL;
	size_t size=0;
	check(confd_secret_read(file,&bytes,&size)==0&&!memmem(bytes,size,canary,strlen(canary))&&
		!memmem(bytes,size,password,strlen(password)),"encrypted file has no plaintext canaries");
	if(bytes){
		((unsigned char*)bytes)[size-1]^=1;
		check(confd_secret_write(file,bytes,size,false)==0&&call("Open",file,key,0,NULL)==-EBADMSG&&
			call("Get","/wifi/test/psk",NULL,0,NULL)<0,"tamper locks service instead of retaining prior secrets");
		((unsigned char*)bytes)[size-1]^=1;
		check(confd_secret_write(file,bytes,size-1,false)==0&&call("Open",file,key,0,NULL)==-EBADMSG,"truncated store rejected");
		explicit_bzero(bytes,size);free(bytes);
	}
	confd_secret_fini(&secrets);confd_clear(&store);
	unlink(file);unlink(key);rmdir(dir);explicit_bzero(result,sizeof(result));
	return failed?1:0;
}
