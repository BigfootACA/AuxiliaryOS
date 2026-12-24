/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-ce"
#include"ce.h"
#include"keymint.h"
#include"sqlite-ro.h"
#include"sp-crypto.h"
#include"gpese.h"
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>
#include<kernel/fs/f2fs.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/fscrypt.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static uint32_t get_be32(const uint8_t*p){
	return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}

static int file_read_at_cb(void*ctx,uint64_t off,void*buf,size_t len){
	file*f=ctx;
	if(!f||off>(uint64_t)INT64_MAX)return EINVAL;
	return file_pread(f,(off_t)off,buf,len);
}

static int read_exact_bounded(file*root,const char*path,void*out,size_t cap,size_t*size_out){
	file*f=NULL;
	size_t sz=0,done=0;
	int r=file_open(root,&f,path,FILE_READ|FILE_NOFOLLOW);
	if(r)return r;
	if(f->type!=FILE_NORMAL){r=EINVAL;goto out;}
	r=file_get_size(f,&sz);
	if(r||!sz||sz>cap){if(!r)r=EFBIG;goto out;}
	r=file_read(f,out,sz,&done);
	if(!r&&done!=sz)r=EIO;
	if(!r&&size_out)*size_out=sz;
out:
	file_close(f);
	return r;
}

static int parse_signed_i64(const char*text,uint64_t*out){
	char*end=NULL;
	long long v;
	if(!text||!text[0])return EINVAL;
	errno=0;
	v=strtoll(text,&end,10);
	if(errno||!end||*end)return EINVAL;
	*out=(uint64_t)v;
	return 0;
}

static int query_locksettings_handle(file*data_root,uint64_t*primary_handle){
	file*f=NULL;
	size_t fsz=0;
	sqlite_ro_db db={0};
	char val[64]={0};
	int r=file_open(data_root,&f,"system/locksettings.db",FILE_READ|FILE_NOFOLLOW);
	if(r)return r;
	if(f->type!=FILE_NORMAL){r=EINVAL;goto out;}
	r=file_get_size(f,&fsz);
	if(!r)r=sqlite_ro_init(&db,file_read_at_cb,f,fsz);
	if(!r)r=sqlite_ro_find_locksetting(&db,0,"sp-handle",val,sizeof(val));
	if(!r)r=parse_signed_i64(val,primary_handle);
out:
	crypto_memzero(val,sizeof(val));
	file_close(f);
	return r;
}

static int query_keystore_blob(
	file*data_root,int64_t domain,int64_t ns,const char*alias,uint8_t*blob,size_t cap,size_t*blob_len
){
	file*f=NULL;
	size_t fsz=0;
	sqlite_ro_db db={0};
	int r=file_open(data_root,&f,"misc/keystore/persistent.sqlite",FILE_READ|FILE_NOFOLLOW);
	if(r)return r;
	if(f->type!=FILE_NORMAL){r=EINVAL;goto out;}
	r=file_get_size(f,&fsz);
	if(!r)r=sqlite_ro_init(&db,file_read_at_cb,f,fsz);
	if(!r)r=sqlite_ro_find_keystore_blob(&db,domain,ns,alias,blob,cap,blob_len);
out:
	file_close(f);
	return r;
}

/* AOSP Keystore2 Domain.aidl: APP=0, GRANT=1, SELINUX=2. SP protector keys live in
 * Domain.SELINUX, namespace NAMESPACE_LOCKSETTINGS (103) (SyntheticPasswordCrypto). */
#define KEYSTORE_DOMAIN_SELINUX 2
#define KEYSTORE_NAMESPACE_LOCKSETTINGS 103

static int query_keystore_sp_blob(
	file*data_root,const char*alias,uint8_t*blob,size_t cap,size_t*blob_len
){
	return query_keystore_blob(data_root,KEYSTORE_DOMAIN_SELINUX,KEYSTORE_NAMESPACE_LOCKSETTINGS,
		alias,blob,cap,blob_len);
}

void qcom_ce_protector_keystore(int64_t*domain,int64_t*ns){
	*domain=KEYSTORE_DOMAIN_SELINUX;
	*ns=KEYSTORE_NAMESPACE_LOCKSETTINGS;
}

/* AOSP getProtectorKeyAlias(): "%s%x", deliberately not zero-padded. */
int qcom_ce_protector_alias(uint64_t handle,char*out,size_t cap){
	int n=snprintf(out,cap,"synthetic_password_%llx",(unsigned long long)handle);
	return n<0||(size_t)n>=cap?ENOSPC:0;
}


#define SP_CONTEXT "android-synthetic-password-personalization-context"

/*
 * .pwd: int cred_type(BE), byte N, byte R, byte P, int salt_len(BE),
 * salt[salt_len], ...  Only the scrypt parameter sets AOSP writes are
 * accepted (SyntheticPasswordManager: logN 11, logR 3, logP 1; logN 9 on
 * later releases); anything else is refused before scrypt runs.
 */
int qcom_ce_parse_pwd(const uint8_t*buf,size_t sz,uint8_t*log_n,uint8_t*log_r,uint8_t*log_p,
	uint8_t*salt,size_t salt_cap,size_t*salt_len){
	size_t pos=4U,slen;	/* skip cred_type */
	if(salt)crypto_memzero(salt,salt_cap);
	if(salt_len)*salt_len=0;
	if(!buf||!log_n||!log_r||!log_p||!salt||!salt_len||sz<11U)return EPROTO;
	*log_n=buf[pos++];
	*log_r=buf[pos++];
	*log_p=buf[pos++];
	if((*log_n!=9U&&*log_n!=11U)||*log_r!=3U||*log_p!=1U)return EPROTO;
	slen=get_be32(buf+pos);pos+=4U;
	if(slen>sz-pos||slen>salt_cap||!slen)return EPROTO;
	memcpy(salt,buf+pos,slen);
	*salt_len=slen;
	return 0;
}

static int read_pwd_scrypt(
	file*data_root,uint64_t handle,uint8_t*log_n,uint8_t*log_r,uint8_t*log_p,
	uint8_t*salt,size_t salt_cap,size_t*salt_len
){
	char path[96];
	uint8_t buf[256];
	size_t sz=0;
	int r;
	snprintf(path,sizeof(path),"system_de/0/spblob/%016llx.pwd",(unsigned long long)handle);
	r=read_exact_bounded(data_root,path,buf,sizeof(buf),&sz);
	if(!r)r=qcom_ce_parse_pwd(buf,sz,log_n,log_r,log_p,salt,salt_cap,salt_len);
	crypto_memzero(buf,sizeof(buf));
	crypto_memzero(path,sizeof(path));
	return r;
}

/* .weaver: byte version (1), int slot (BE, Java ByteBuffer.putInt): exactly
 * five bytes, and a slot the Weaver has (AOSP loadWeaverSlot()). */
int qcom_ce_parse_weaver(const uint8_t*buf,size_t sz,uint32_t*slot){
	uint32_t v;
	if(!buf||!slot||sz!=5U||buf[0]!=1U)return EPROTO;
	v=get_be32(buf+1U);
	if(v>=QCOM_WEAVER_SLOTS)return EPROTO;
	*slot=v;
	return 0;
}

static int read_weaver_slot(file*data_root,uint64_t handle,uint32_t*slot){
	char path[96];
	uint8_t buf[16];
	size_t sz=0;
	int r;
	snprintf(path,sizeof(path),"system_de/0/spblob/%016llx.weaver",(unsigned long long)handle);
	r=read_exact_bounded(data_root,path,buf,sizeof(buf),&sz);
	if(!r)r=qcom_ce_parse_weaver(buf,sz,slot);
	crypto_memzero(buf,sizeof(buf));
	crypto_memzero(path,sizeof(path));
	return r;
}

static int read_spblob_body(
	file*data_root,uint64_t handle,uint8_t*out,size_t cap,size_t*body_len
){
	char path[96];
	uint8_t buf[512];
	const uint8_t*body=NULL;
	size_t sz=0,blen=0;
	int r;
	snprintf(path,sizeof(path),"system_de/0/spblob/%016llx.spblob",(unsigned long long)handle);
	r=read_exact_bounded(data_root,path,buf,sizeof(buf),&sz);
	if(!r)r=sp_spblob_v3_body(buf,sz,&body,&blen);
	if(!r){
		if(blen>cap)r=EINVAL;
		else{memcpy(out,body,blen);*body_len=blen;}
	}
	crypto_memzero(buf,sizeof(buf));
	crypto_memzero(path,sizeof(path));
	return r;
}

static int spblob_absent(file*data_root,uint64_t handle,const char*kind){
	char path[96];
	file*f=NULL;
	int r;
	snprintf(path,sizeof(path),"system_de/0/spblob/%016llx.%s",(unsigned long long)handle,kind);
	r=file_open(data_root,&f,path,FILE_READ|FILE_NOFOLLOW);
	if(!r)file_close(f);
	crypto_memzero(path,sizeof(path));
	return r==ENOENT?0:r?:EACCES;
}

/*
 * A user without a screen lock (SyntheticPasswordManager with a NONE
 * credential): the token is "default-password" padded with zeros and .secdis
 * stands in for the Weaver's secret. EACCES when the protector has a
 * credential or a Weaver slot; neither is tried.
 */
int qcom_ce_unlocked_secret(file*data_root,uint64_t handle,
	uint8_t token[SP_PASSWORD_TOKEN_SIZE],uint8_t secret[SP_SHA512_SIZE]){
	static const char password[]="default-password";
	char path[96];
	const uint8_t*parts[1];
	uint8_t*buf;
	size_t sz=0;
	int r;
	crypto_memzero(token,SP_PASSWORD_TOKEN_SIZE);
	crypto_memzero(secret,SP_SHA512_SIZE);
	if((r=spblob_absent(data_root,handle,"pwd"))||
		(r=spblob_absent(data_root,handle,"weaver")))return r;
	if(!(buf=zalloc(QCOM_CE_SECDISCARDABLE_SIZE)))return ENOMEM;
	snprintf(path,sizeof(path),"system_de/0/spblob/%016llx.secdis",(unsigned long long)handle);
	r=read_exact_bounded(data_root,path,buf,QCOM_CE_SECDISCARDABLE_SIZE,&sz);
	if(!r&&sz!=QCOM_CE_SECDISCARDABLE_SIZE)r=EPROTO;
	parts[0]=buf;
	if(!r)r=sp_personalized_hash("secdiscardable-transform",parts,&sz,1,secret);
	if(!r)memcpy(token,password,sizeof(password)-1U);
	crypto_memzero(buf,QCOM_CE_SECDISCARDABLE_SIZE);
	free(buf);
	crypto_memzero(path,sizeof(path));
	return r;
}

/*
 * Full Weaver -> synthetic-password -> CE disk-key derivation (read-only).
 * An empty PIN is for a user without a screen lock, and only for one.
 * The caller installs the key in the filesystem.
 */
int qcom_keymint_ce_weaver_unlock(qcom_qtee_session*session,uint32_t hal,file*data_root,
	const char*pin,uint8_t disk_key_out[SP_SP800_SIZE]){
	char alias[64]={0};
	uint64_t handle=0;
	uint8_t log_n=0,log_r=0,log_p=0;
	uint8_t salt[64]={0},token[SP_PASSWORD_TOKEN_SIZE]={0};
	uint8_t wk_hash[SP_SHA512_SIZE]={0};
	uint8_t payload[QCOM_WEAVER_VALUE_SIZE]={0};
	uint8_t ws_hash[SP_SHA512_SIZE]={0};
	uint8_t app_id[SP_APPLICATION_ID_SIZE]={0};
	uint8_t spbody[512]={0},intermediate[256]={0};
	uint8_t pah[SP_SHA512_SIZE]={0},secret_key[256]={0},disk_key[SP_SP800_SIZE]={0};
	uint8_t*sp_blob=NULL;
	size_t salt_len=0,payload_len=0,spbody_len=0,inter_len=0,secret_len=0,sp_blob_len=0;
	uint32_t slot=0;
	const uint8_t*parts[1];
	size_t plens[1];
	qcom_keymint_input*in=NULL;
	int r;
	if(disk_key_out)crypto_memzero(disk_key_out,SP_SP800_SIZE);
	if(!session||!hal||!data_root||!pin||!disk_key_out)return EINVAL;
	r=query_locksettings_handle(data_root,&handle);
	if(r){log_error("CE weaver sp-handle r=%d",r);goto out;}

	if(!*pin){
		r=qcom_ce_unlocked_secret(data_root,handle,token,ws_hash);
		if(r){log_error("CE without a screen lock r=%d",r);goto out;}
		goto protector;
	}

	r=read_pwd_scrypt(data_root,handle,&log_n,&log_r,&log_p,salt,sizeof(salt),&salt_len);
	if(r){log_error("CE weaver pwd r=%d",r);goto out;}
	r=sp_scrypt((const uint8_t*)pin,strlen(pin),salt,salt_len,log_n,log_r,log_p,token,sizeof(token));
	if(r){log_error("CE weaver scrypt r=%d N=%u r=%u p=%u",r,log_n,log_r,log_p);goto out;}

	parts[0]=token;plens[0]=sizeof(token);
	r=sp_personalized_hash("weaver-key",parts,plens,1,wk_hash);
	if(r)goto out;

	r=read_weaver_slot(data_root,handle,&slot);
	if(r){log_error("CE weaver slot r=%d",r);goto out;}

	r=qcom_gpese_weaver_read(session,slot,wk_hash,payload,sizeof(payload),&payload_len);
	if(r){log_error("CE WeaverVerify r=%d",r);goto out;}

	parts[0]=payload;plens[0]=payload_len;
	r=sp_personalized_hash("weaver-pwd",parts,plens,1,ws_hash);
	if(r)goto out;
protector:
	memcpy(app_id,token,sizeof(token));
	memcpy(app_id+sizeof(token),ws_hash,sizeof(ws_hash));

	r=read_spblob_body(data_root,handle,spbody,sizeof(spbody),&spbody_len);
	if(r){log_error("CE weaver spblob r=%d",r);goto out;}

	/* keystore outer layer: synthetic_password_<handle> (no_auth, no app id). */
	sp_blob=zalloc(QCOM_KEYMINT_LIMIT);
	in=zalloc(sizeof(*in));
	if(!sp_blob||!in){r=ENOMEM;goto out;}
	r=qcom_ce_protector_alias(handle,alias,sizeof(alias));
	if(!r)r=query_keystore_sp_blob(data_root,alias,sp_blob,QCOM_KEYMINT_LIMIT,&sp_blob_len);
	if(r){log_error("CE weaver keystore lookup r=%d",r);goto out;}
	if(sp_blob_len>sizeof(in->blob)||spbody_len>sizeof(in->encrypted)){r=EPROTO;goto out;}
	memcpy(in->blob,sp_blob,sp_blob_len);
	in->blob_size=sp_blob_len;
	memcpy(in->encrypted,spbody,spbody_len);
	in->encrypted_size=spbody_len;
	in->decrypt=true;
	in->no_appid=true;
	r=qcom_keymint_gcm_decrypt(session,hal,in,intermediate,sizeof(intermediate),&inter_len);
	if(r){log_error("CE weaver keystore decrypt r=%d",r);goto out;}

	/* software inner layer: key = SHA512(pad("application-id",128)||app_id)[:32]. */
	parts[0]=app_id;plens[0]=sizeof(app_id);
	r=sp_personalized_hash("application-id",parts,plens,1,pah);
	if(r)goto out;
	r=sp_gcm_decrypt(pah,32U,intermediate,inter_len,secret_key,sizeof(secret_key),&secret_len);
	if(r){log_error("CE weaver software decrypt r=%d",r);goto out;}

	/* v3: disk_key = SP800(secret_key, "fbe-key", context). */
	r=sp_sp800_derive(secret_key,secret_len,"fbe-key",SP_CONTEXT,disk_key);
	if(r)goto out;
	memcpy(disk_key_out,disk_key,sizeof(disk_key));
out:
	if(sp_blob){crypto_memzero(sp_blob,QCOM_KEYMINT_LIMIT);free(sp_blob);}
	if(in){crypto_memzero(in,sizeof(*in));free(in);}
	crypto_memzero(salt,sizeof(salt));
	crypto_memzero(token,sizeof(token));
	crypto_memzero(wk_hash,sizeof(wk_hash));
	crypto_memzero(payload,sizeof(payload));
	crypto_memzero(ws_hash,sizeof(ws_hash));
	crypto_memzero(app_id,sizeof(app_id));
	crypto_memzero(spbody,sizeof(spbody));
	crypto_memzero(intermediate,sizeof(intermediate));
	crypto_memzero(pah,sizeof(pah));
	crypto_memzero(secret_key,sizeof(secret_key));
	crypto_memzero(disk_key,sizeof(disk_key));
	crypto_memzero(alias,sizeof(alias));
	return r;
}
