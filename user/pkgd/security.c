/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"pkgd.h"
#include<arpa/inet.h>
#include<pkgd/builtin.h>
#include<conf.h>
#include<mbedtls/pk.h>
#include<mbedtls/sha256.h>
#include<zip.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#ifdef PKGD_TEST
static bool test_policy_invalid;
static int test_policy_bus=-1;
void pkgd_test_policy_invalid(int bus,bool invalid){
	test_policy_bus=bus;test_policy_invalid=invalid;
}
#endif

static bool policy_valid(int bus){
	ipcbus_value*info=NULL;int64_t owner=-1,mode=0777;bool valid=false;
	/* A policy that could not be read keeps its own error, and allows nothing either. */
	if(conf_namespace_info(bus,PKGD_SECURITY_NS,&info)<0)return false;
	valid=ipcbus_value_as_int(ipcbus_value_get(info,"owner"),&owner)&&!owner&&
		ipcbus_value_as_int(ipcbus_value_get(info,"mode"),&mode)&&!(mode&077)&&
		ipcbus_value_count(ipcbus_value_get(info,"parents"))==0;
	ipcbus_value_free(info);
	if(!valid)errno=EACCES;
	return valid;
}

bool pkgd_policy_valid(int bus){
#ifdef PKGD_TEST
	if(test_policy_invalid&&bus==test_policy_bus){errno=EACCES;return false;}
#endif
	return policy_valid(bus);
}

/*
 * The addresses the system allows beside the public ones. The list lives in
 * the namespace of the daemon, which only root may write, and a package
 * never sees it: the daemon hands it to the application host.
 */
int pkgd_network_allowlist(int bus,char*text,size_t size){
	ipcbus_value*list=NULL;
	size_t used=0,count;
	if(!text||!size){errno=EINVAL;return -1;}
	text[0]=0;
	/* Only the policy of root says which addresses are allowed. */
	if(!pkgd_policy_valid(bus)){errno=EACCES;return -1;}
	if(conf_list(bus,PKGD_SECURITY_NS,"/net-allow",&list)<0){
		ipcbus_value_free(list);
		return -1;
	}
	count=ipcbus_value_count(list);
	for(size_t index=0;index<count;index++){
		const char*key=ipcbus_value_key_at(list,index);
		unsigned char buffer[16];
		size_t length;
		if(!key)continue;
		length=strlen(key);
		if(!length||length>=PKGD_ADDRESS_MAX)continue;
		if(inet_pton(AF_INET,key,buffer)!=1&&inet_pton(AF_INET6,key,buffer)!=1)
			continue;
		if(used+length+2>size)break;
		if(used)text[used++]=',';
		memcpy(text+used,key,length);
		used+=length;
		text[used]=0;
	}
	ipcbus_value_free(list);
	return 0;
}

/*
 * The permissions the system grants to a package. A grant lives in the
 * namespace of the daemon, which only root may write, so a package cannot
 * grant one to itself: it has to ask for the permission in its manifest and
 * the system has to grant it.
 */
bool pkgd_permission_granted(int bus,const char*id,const char*permission){
	char path[PKGD_PATH_MAX];
	ipcbus_value*value=NULL;
	bool allowed=false;
	if(!id||!permission||!*id||!*permission){errno=EINVAL;return false;}
	/* Only the policy of root says which permissions are granted. */
	if(!pkgd_policy_valid(bus)){errno=EACCES;return false;}
	if(snprintf(path,sizeof(path),"/grants/%s/%s",id,permission)>=
		(int)sizeof(path)){errno=ENAMETOOLONG;return false;}
	if(conf_get(bus,PKGD_SECURITY_NS,path,&value)==0){
		/* The grant is a truth, whether it was written as a truth or a number. */
		if(!ipcbus_value_as_bool(value,&allowed)){
			int64_t number=0;
			allowed=ipcbus_value_as_int(value,&number)&&number>0;
		}
	}
	ipcbus_value_free(value);
	return allowed;
}

/*
 * The grant a package really has: the permission in its manifest and the
 * permission the system granted to it. A manifest alone is a request.
 */
bool pkgd_effective_network(int bus,const char*id,const pkgd_manifest*manifest){
	bool asked=false;
	if(!manifest)return false;
	for(size_t index=0;index<manifest->permission_use_count;index++)
		if(!strcmp(manifest->permission_uses[index],PKGD_PERMISSION_NETWORK)){
			asked=true;
			break;
		}
	if(!asked)return false;
	return pkgd_permission_granted(bus,id,PKGD_PERMISSION_NETWORK);
}

int pkgd_security_init(int bus){
	if(conf_namespace_create(bus,PKGD_SECURITY_NS,0,0,0700,
		CONF_NAMESPACE_DEFAULT_QUOTA,NULL,0,false)<0&&errno!=EEXIST)return -1;
	return policy_valid(bus)?0:-1;
}

static int policy_lookup(int bus,const char*path,bool*allowed){
	ipcbus_value*value=NULL;
	*allowed=false;
	if(!policy_valid(bus)||conf_get(bus,PKGD_SECURITY_NS,path,&value)<0)return -1;
	(void)ipcbus_value_as_bool(value,allowed);
	ipcbus_value_free(value);return 0;
}

static bool policy_bool(int bus,const char*path){
	bool allowed;
	return policy_lookup(bus,path,&allowed)==0&&allowed;
}

/* No trust on record is a rejection; a policy that could not be read is its own failure. */
static int policy_failure(int error){
	return !error||error==ENOENT||error==EACCES?EKEYREJECTED:error;
}

bool pkgd_installer(int bus,uid_t uid){
	char path[64];
	if(!uid)return true;
	if(uid>=PKGD_APP_UID_BASE&&uid<PKGD_APP_UID_END)return false;
	if(uid>=PKGD_BUILTIN_UID_BASE&&uid<PKGD_BUILTIN_UID_END)return false;
	snprintf(path,sizeof(path),"/installers/%u",(unsigned)uid);
	return policy_bool(bus,path);
}

bool pkgd_driving_approved(int bus,const char*hash,const char*activity){
	char path[CONF_PATH_MAX];
	if(snprintf(path,sizeof(path),"/car/allow/%s/%s",hash,activity)>=(int)sizeof(path))return false;
	return policy_bool(bus,path);
}

static int unhex(const char*text,size_t length,unsigned char*out,size_t capacity){
	if(!length||(length&1)||length/2>capacity)return -1;
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)text[i];int n;
		if(c>='0'&&c<='9')n=c-'0';else if(c>='a'&&c<='f')n=c-'a'+10;else return -1;
		if(i&1)out[i/2]|=n;else out[i/2]=(unsigned char)(n<<4);
	}
	return (int)(length/2);
}

static int content_digest(zip_t*archive,unsigned char digest[32]){
	mbedtls_sha256_context hash;unsigned char buffer[4096],header[16],entry_hash[32];
	zip_int64_t count=zip_get_num_entries(archive,0);uint64_t total=0;int result=-1;
	mbedtls_sha256_init(&hash);
	if(count<=0||count>PKGD_ENTRY_COUNT_MAX||mbedtls_sha256_starts(&hash,0)<0)goto done;
	if(mbedtls_sha256_update(&hash,(const unsigned char*)"AUXPKG1\n",8)<0)goto done;
	for(zip_uint64_t i=0;i<(zip_uint64_t)count;i++){
		zip_stat_t st;zip_uint8_t os;zip_uint32_t attrs;mbedtls_sha256_context entry;
		const char*name=zip_get_name(archive,i,ZIP_FL_ENC_RAW);zip_file_t*file;
		if(!name||zip_stat_index(archive,i,0,&st)<0||!(st.valid&ZIP_STAT_SIZE)||
		   st.size>PKGD_ENTRY_MAX||st.size>PKGD_EXPANDED_MAX-total||
		   !(st.valid&ZIP_STAT_COMP_METHOD)||(st.comp_method!=ZIP_CM_STORE&&st.comp_method!=ZIP_CM_DEFLATE)||
		   !(st.valid&ZIP_STAT_ENCRYPTION_METHOD)||st.encryption_method!=ZIP_EM_NONE||
		   zip_file_get_external_attributes(archive,i,0,&os,&attrs)<0||os!=ZIP_OPSYS_UNIX)goto done;
		for(const unsigned char*p=(const void*)name;*p;p++)if(*p>=128)goto done;
		total+=st.size;
		uint32_t names=(uint32_t)strlen(name);
		for(unsigned n=0;n<4;n++)header[n]=(unsigned char)(names>>(n*8));
		for(unsigned n=0;n<4;n++)header[n+4]=(unsigned char)(attrs>>(n*8));
		for(unsigned n=0;n<8;n++)header[n+8]=(unsigned char)(st.size>>(n*8));
		if(mbedtls_sha256_update(&hash,header,sizeof(header))<0||
		   mbedtls_sha256_update(&hash,(const unsigned char*)name,names)<0)goto done;
		if(!(file=zip_fopen_index(archive,i,0)))goto done;
		mbedtls_sha256_init(&entry);
		int status=mbedtls_sha256_starts(&entry,0);uint64_t used=0;zip_int64_t got=0;
		while(!status&&(got=zip_fread(file,buffer,sizeof(buffer)))>0){
			used+=(uint64_t)got;
			if(used>st.size){status=-1;break;}
			status=mbedtls_sha256_update(&entry,buffer,(size_t)got);
		}
		if(got<0||used!=st.size||mbedtls_sha256_finish(&entry,entry_hash)<0)status=-1;
		mbedtls_sha256_free(&entry);
		if(zip_fclose(file)<0||status||mbedtls_sha256_update(&hash,entry_hash,32)<0)goto done;
	}
	result=mbedtls_sha256_finish(&hash,digest);
done:
	mbedtls_sha256_free(&hash);return result;
}

int pkgd_archive_authenticate(int bus,const void*data,size_t length,char signer[65]){
	zip_source_t*source=NULL;zip_t*archive=NULL;zip_error_t error;
	ipcbus_value*value=NULL;mbedtls_pk_context key;unsigned char signature[80],digest[32];
	char id[65],path[80];int result=-1,signature_length,size=0,failure=EKEYREJECTED;
	if(signer)signer[0]=0;
	mbedtls_pk_init(&key);zip_error_init(&error);
	if(!data||length<22||length>PKGD_ARCHIVE_MAX)goto done;
	if(!(source=zip_source_buffer_create(data,length,0,&error)))goto done;
	if(!(archive=zip_open_from_source(source,ZIP_RDONLY,&error)))goto done;
	const char*comment=zip_get_archive_comment(archive,&size,ZIP_FL_ENC_RAW);
	if(!size){
		bool allowed=false;
		if(policy_lookup(bus,"/developer",&allowed)<0)failure=policy_failure(errno);
		else if(allowed)result=0;
		goto done;
	}
	if(!comment||size>256||size<12||memcmp(comment,"AUXPKG1\n",8))goto done;
	const char*end=memchr(comment+8,'\n',size-8);
	if(!end||end==comment+8||(size_t)(end-comment-8)>=sizeof(id))goto done;
	size_t names=(size_t)(end-comment-8);memcpy(id,comment+8,names);id[names]=0;
	if(!pkgd_identifier_valid(id)||comment[size-1]!='\n')goto done;
	signature_length=unhex(end+1,size-(size_t)(end-comment)-2,signature,sizeof(signature));
	if(signature_length<0)goto done;
	snprintf(path,sizeof(path),"/keys/%s",id);
	if(!policy_valid(bus)||conf_get(bus,PKGD_SECURITY_NS,path,&value)<0){
		failure=policy_failure(errno);goto done;
	}
	size_t pem_length=0;const char*pem=ipcbus_value_as_string(value,&pem_length);
	if(!pem||!pem_length||pem_length>2048||memchr(pem,0,pem_length)||
	   mbedtls_pk_parse_public_key(&key,(const unsigned char*)pem,pem_length+1)<0||
	   !mbedtls_pk_can_do(&key,MBEDTLS_PK_ECDSA)||
	   mbedtls_ecp_keypair_get_group_id(mbedtls_pk_ec(key))!=MBEDTLS_ECP_DP_SECP256R1)goto done;
	if(content_digest(archive,digest)<0||
	   mbedtls_pk_verify(&key,MBEDTLS_MD_SHA256,digest,sizeof(digest),signature,(size_t)signature_length)<0)goto done;
	if(signer)strcpy(signer,id);
	result=0;
done:
	ipcbus_value_free(value);mbedtls_pk_free(&key);
	if(archive){zip_discard(archive);source=NULL;}
	if(source)zip_source_free(source);
	zip_error_fini(&error);
	if(result<0)errno=failure;
	return result;
}
