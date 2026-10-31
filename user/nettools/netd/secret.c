/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/random.h>
#include<sys/stat.h>
#include<unistd.h>
#include<monocypher.h>
#include"../nettools.h"
#include"netd.h"

#define SECRET_KEY_SIZE 32U
#define SECRET_NONCE_SIZE 24U
#define SECRET_TAG_SIZE 16U

/*
 * Saved credentials are opaque authenticated ciphertext under a root-owned
 * 0700 directory. The key is a separate 0600 file in the parent, which is
 * outside the credential namespace and never part of a profile or backup,
 * so neither file alone recovers a credential.
 */

static bool secret_id(const char*id){
	size_t length;
	if(!id||!(length=strlen(id))||length>=NETD_ID_MAX)return false;
	for(size_t i=0;i<length;i++)
		if(!((id[i]>='a'&&id[i]<='z')||(id[i]>='A'&&id[i]<='Z')||
		   (id[i]>='0'&&id[i]<='9')||id[i]=='_'||id[i]=='-'||
		   id[i]=='.'))return false;
	return true;
}

static int directory(const char*path){
	struct stat info;
	int fd,r=0;
	if(mkdir(path,0700)<0&&errno!=EEXIST)return errno;
	fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return errno;
	if(fstat(fd,&info)<0)r=errno;
	else if(!S_ISDIR(info.st_mode)||info.st_uid!=geteuid())r=EACCES;
	else if((info.st_mode&0777)!=0700&&fchmod(fd,0700)<0)r=errno;
	{int saved=errno;close(fd);errno=saved;}
	return r;
}

static int secret_directory(netd*n,char*path,size_t size){
	const char*base=n->secret_root[0]?n->secret_root:NETD_SECRET_PATH;
	int length,r;
	length=snprintf(path,size,"%s/wifi",base);
	if(length<0||(size_t)length>=size)return ENAMETOOLONG;
	if((r=directory(base)))return r;
	return directory(path);
}

static int key_parent(const char*path){
	char parent[NETD_PATH_MAX];
	const char*slash=strrchr(path,'/');
	struct stat info;
	size_t length;
	int fd,r=0;
	if(!slash||slash==path||!slash[1])return EINVAL;
	length=(size_t)(slash-path);
	if(length>=sizeof(parent))return ENAMETOOLONG;
	memcpy(parent,path,length);parent[length]=0;
	if(mkdir(parent,0711)<0&&errno!=EEXIST)return errno;
	fd=open(parent,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return errno;
	if(fstat(fd,&info)<0)r=errno;
	else if(!S_ISDIR(info.st_mode)||info.st_uid!=geteuid()||
	   (info.st_mode&0022))r=EACCES;
	{int saved=errno;close(fd);errno=saved;}
	return r;
}

static int secret_key(netd*n,uint8_t key[SECRET_KEY_SIZE],bool create){
	const char*path=n->secret_key[0]?n->secret_key:NETD_SECRET_KEY_PATH;
	uint8_t bytes[SECRET_KEY_SIZE];
	struct stat info;
	size_t used=0;
	int fd,r=0;
	fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0&&errno==ENOENT&&create){
		if((r=key_parent(path)))return r;
		if(getrandom(bytes,sizeof(bytes),0)!=(ssize_t)sizeof(bytes))
			return errno?errno:EIO;
		if(net_write_atomic(path,bytes,sizeof(bytes),0600)<0){
			memset(bytes,0,sizeof(bytes));
			return errno;
		}
		memcpy(key,bytes,sizeof(bytes));
		memset(bytes,0,sizeof(bytes));
		return 0;
	}
	if(fd<0)return errno;
	if(fstat(fd,&info)<0)r=errno;
	else if(!S_ISREG(info.st_mode)||info.st_uid!=geteuid()||
	   (info.st_mode&0777)!=0600||info.st_size!=SECRET_KEY_SIZE)r=EACCES;
	while(!r&&used<sizeof(bytes)){
		ssize_t got=read(fd,bytes+used,sizeof(bytes)-used);
		if(got>0)used+=(size_t)got;
		else if(!got)r=EINVAL;
		else if(errno!=EINTR)r=errno;
	}
	{int saved=errno;close(fd);errno=saved;}
	if(!r)memcpy(key,bytes,sizeof(bytes));
	memset(bytes,0,sizeof(bytes));
	return r;
}

static int secret_path(netd*n,const char*profile,char*path,size_t size){
	char parent[NETD_PATH_MAX];
	int length,r;
	if(!secret_id(profile))return EINVAL;
	if((r=secret_directory(n,parent,sizeof(parent))))return r;
	length=snprintf(path,size,"%s/%s",parent,profile);
	return length<0||(size_t)length>=size?ENAMETOOLONG:0;
}

static netd_ephemeral_secret*ephemeral(netd*n,const char*profile){
	for(size_t i=0;i<ARRAY_SIZE(n->secrets);i++)
		if(n->secrets[i].used&&!strcmp(n->secrets[i].profile,profile))
			return &n->secrets[i];
	return NULL;
}

static int secret_open(netd*n,const char*profile){
	char parent[NETD_PATH_MAX];
	int dir,fd,r;
	if(!secret_id(profile))return -1;
	if((r=secret_directory(n,parent,sizeof(parent)))){errno=r;return -1;}
	dir=open(parent,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(dir<0)return -1;
	fd=openat(dir,profile,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	{int saved=errno;close(dir);errno=saved;}
	return fd;
}

static bool secret_file_valid(int fd,const char*profile){
	struct stat info;
	if(fstat(fd,&info)<0)return false;
	return S_ISREG(info.st_mode)&&info.st_uid==geteuid()&&
		(info.st_mode&0777)==0600&&info.st_size>0&&
		(size_t)info.st_size<=NETD_WIFI_SECRET_MAX&&profile&&*profile;
}

bool netd_secret_exists(netd*n,const char*profile){
	int fd;
	if(ephemeral(n,profile))return true;
	if((fd=secret_open(n,profile))<0)return false;
	bool valid=secret_file_valid(fd,profile);
	close(fd);
	return valid;
}

int netd_secret_save(netd*n,const char*profile,const char*type,
	const void*data,size_t length,bool persist){
	netd_ephemeral_secret*item;
	cJSON*value=NULL;
	uint8_t key[SECRET_KEY_SIZE],nonce[SECRET_NONCE_SIZE];
	uint8_t cipher[NETD_WIFI_CREDENTIAL_MAX],tag[SECRET_TAG_SIZE];
	uint8_t ad[NETD_ID_MAX+16];
	size_t ad_length;
	char*text=NULL,path[NETD_PATH_MAX];
	size_t size=0;
	int r;
	if(!secret_id(profile)||!type||!data||!length||
	   length>NETD_WIFI_CREDENTIAL_MAX||
	   (strcmp(type,"passphrase")&&strcmp(type,"pmk")))
		return EINVAL;
	if(!strcmp(type,"pmk")&&length!=32)return EINVAL;
	if(!persist){
		if(!(item=ephemeral(n,profile))){
			for(size_t i=0;i<ARRAY_SIZE(n->secrets);i++)
				if(!n->secrets[i].used){item=&n->secrets[i];break;}
		}
		if(!item)return ENOSPC;
		memset(item,0,sizeof(*item));
		item->used=true;
		strlcpy(item->profile,profile,sizeof(item->profile));
		strlcpy(item->type,type,sizeof(item->type));
		memcpy(item->value,data,length);
		item->length=length;
		return 0;
	}
	if((r=secret_path(n,profile,path,sizeof(path))))return r;
	if((r=secret_key(n,key,true)))return r;
	if(!(value=cJSON_CreateObject()))return ENOMEM;
	{
		char*nonce_hex=NULL,*cipher_hex=NULL,*tag_hex=NULL;
		if(getrandom(nonce,sizeof(nonce),0)!=(ssize_t)sizeof(nonce)){
			r=errno?errno:EIO;goto encrypted;
		}
		ad_length=(size_t)snprintf((char*)ad,sizeof(ad),"%s\n%s",profile,
			type);
		if(ad_length>=sizeof(ad)){r=EINVAL;goto encrypted;}
		crypto_aead_lock(cipher,tag,key,nonce,ad,ad_length,data,length);
		nonce_hex=net_hex_encode(nonce,sizeof(nonce));
		cipher_hex=net_hex_encode(cipher,length);
		tag_hex=net_hex_encode(tag,sizeof(tag));
		if(!nonce_hex||!cipher_hex||!tag_hex)r=ENOMEM;
		else{
			cJSON_AddNumberToObject(value,"version",2);
			cJSON_AddStringToObject(value,"profile",profile);
			cJSON_AddStringToObject(value,"type",type);
			cJSON_AddStringToObject(value,"nonce_hex",nonce_hex);
			cJSON_AddStringToObject(value,"ciphertext_hex",cipher_hex);
			cJSON_AddStringToObject(value,"tag_hex",tag_hex);
		}
		free(nonce_hex);free(cipher_hex);free(tag_hex);
	encrypted:
		memset(key,0,sizeof(key));memset(cipher,0,sizeof(cipher));
		memset(tag,0,sizeof(tag));memset(ad,0,sizeof(ad));
		if(r){cJSON_Delete(value);return r;}
	}
	text=net_json_print(value,&size);
	cJSON_Delete(value);
	if(!text)return ENOMEM;
	if(size>NETD_WIFI_SECRET_MAX)r=E2BIG;
	else if(net_write_atomic(path,text,size,0600)<0)r=errno;
	memset(text,0,size);
	free(text);
	if(!r){
		item=ephemeral(n,profile);
		if(item)memset(item,0,sizeof(*item));
	}
	return r;
}

int netd_secret_load(netd*n,const char*profile,char*type,size_t size,
	void*data,size_t capacity,size_t*length){
	netd_ephemeral_secret*item;
	char buffer[NETD_WIFI_SECRET_MAX+1],stored_type[16];
	uint8_t key[SECRET_KEY_SIZE],nonce[SECRET_NONCE_SIZE];
	uint8_t cipher[NETD_WIFI_CREDENTIAL_MAX],tag[SECRET_TAG_SIZE];
	uint8_t ad[NETD_ID_MAX+16];
	size_t used=0,decoded=0,cipher_length=0,nonce_length=0,tag_length=0;
	size_t ad_length;
	cJSON*value=NULL,*field;
	int fd,r;
	if(length)*length=0;
	if((item=ephemeral(n,profile))){
		if(item->length>capacity)return E2BIG;
		if(type)strlcpy(type,item->type,size);
		memcpy(data,item->value,item->length);
		if(length)*length=item->length;
		return 0;
	}
	if((fd=secret_open(n,profile))<0)return errno;
	if(!secret_file_valid(fd,profile)){close(fd);return EINVAL;}
	while(used<sizeof(buffer)-1){
		ssize_t got=read(fd,buffer+used,sizeof(buffer)-1-used);
		if(got<0){
			if(errno==EINTR)continue;
			r=errno;close(fd);return r;
		}
		if(!got)break;
		used+=(size_t)got;
	}
	close(fd);
	buffer[used]=0;
	if(!(value=net_json_load(buffer,used)))return EINVAL;
	if(!cJSON_IsObject(value)||
	   !cJSON_IsNumber(field=cJSON_GetObjectItemCaseSensitive(value,"version"))||
	   (int)field->valuedouble!=2||
	   !cJSON_IsString(field=cJSON_GetObjectItemCaseSensitive(value,"profile"))||
	   strcmp(field->valuestring,profile)||
	   !cJSON_IsString(field=cJSON_GetObjectItemCaseSensitive(value,"type"))||
	   (!strcmp(field->valuestring,"passphrase")?0:
	    strcmp(field->valuestring,"pmk"))||
	   !cJSON_IsString(field=cJSON_GetObjectItemCaseSensitive(value,
		"nonce_hex"))||
	   !cJSON_IsString(field=cJSON_GetObjectItemCaseSensitive(value,
		"ciphertext_hex"))||
	   !cJSON_IsString(field=cJSON_GetObjectItemCaseSensitive(value,
		"tag_hex"))){
		cJSON_Delete(value);
		return EINVAL;
	}
	strlcpy(stored_type,net_json_string(value,"type",""),
		sizeof(stored_type));
	r=net_hex_decode(net_json_string(value,"nonce_hex",NULL),nonce,
		sizeof(nonce),&nonce_length);
	if(!r)r=net_hex_decode(net_json_string(value,"ciphertext_hex",NULL),
		cipher,sizeof(cipher),&cipher_length);
	if(!r)r=net_hex_decode(net_json_string(value,"tag_hex",NULL),tag,
		sizeof(tag),&tag_length);
	cJSON_Delete(value);
	if(r)goto done;
	if(nonce_length!=sizeof(nonce)||tag_length!=sizeof(tag)||
	   !cipher_length||cipher_length>sizeof(cipher)||cipher_length>capacity){
		r=EINVAL;goto done;
	}
	if((r=secret_key(n,key,false)))goto done;
	ad_length=(size_t)snprintf((char*)ad,sizeof(ad),"%s\n%s",profile,
		stored_type);
	if(ad_length>=sizeof(ad)){r=EINVAL;goto done;}
	if(crypto_aead_unlock((uint8_t*)data,tag,key,nonce,ad,ad_length,cipher,
	   cipher_length)){
		memset(data,0,cipher_length);
		r=EBADMSG;goto done;
	}
	decoded=cipher_length;
	if(!strcmp(stored_type,"pmk")&&decoded!=32){r=EINVAL;goto done;}
	if(type)strlcpy(type,stored_type,size);
	if(length)*length=decoded;
	r=0;
done:
	memset(key,0,sizeof(key));memset(nonce,0,sizeof(nonce));
	memset(cipher,0,sizeof(cipher));memset(tag,0,sizeof(tag));
	memset(ad,0,sizeof(ad));memset(buffer,0,sizeof(buffer));
	return r;
}

int netd_secret_remove(netd*n,const char*profile){
	netd_ephemeral_secret*item=ephemeral(n,profile);
	char parent[NETD_PATH_MAX];
	bool had_ephemeral=item!=NULL;
	int dir,r;
	if(item)memset(item,0,sizeof(*item));
	if(!secret_id(profile))return EINVAL;
	if((r=secret_directory(n,parent,sizeof(parent))))
		return had_ephemeral?0:r;
	dir=open(parent,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(dir<0)return errno;
	r=unlinkat(dir,profile,0)<0&&errno!=ENOENT?errno:0;
	{int saved=errno;close(dir);errno=saved;}
	return r;
}

void netd_secret_set_path(netd*n,const char*path){
	strlcpy(n->secret_root,path?: "",sizeof(n->secret_root));
}

void netd_secret_set_key_path(netd*n,const char*path){
	strlcpy(n->secret_key,path?: "",sizeof(n->secret_key));
}
