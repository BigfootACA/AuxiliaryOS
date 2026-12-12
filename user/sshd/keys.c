/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"sshd.h"
#include<monocypher-ed25519.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

void ssh_mpint(sshbuf*b,const mbedtls_mpi*n){
	size_t size=mbedtls_mpi_size(n);
	uint8_t bytes[513]={0};
	if(size>512||mbedtls_mpi_write_binary(n,bytes+1,size)){b->bad=true;return;}
	if(size&&(bytes[1]&128))ssh_string(b,bytes,size+1);
	else ssh_string(b,bytes+1,size);
}

int ssh_getmpi(sshbuf*b,mbedtls_mpi*n){
	sshbuf v=ssh_getstring(b);
	if(v.bad||v.len>513||(v.len&&(v.d[0]&128))||
		(v.len>1&&v.d[0]==0&&!(v.d[1]&128)))return -1;
	return mbedtls_mpi_read_binary(n,v.d,v.len);
}

static int read_key(int dir,const char*path,sshbuf*b){
	struct stat st;
	int fd=openat(dir,path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW),r=-1,saved;
	uint8_t*data=NULL;
	if(fd<0)return -1;
	if(fstat(fd,&st)<0)goto done;
	if(!S_ISREG(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&077)||
		st.st_nlink!=1||st.st_size<=0||st.st_size>8192){errno=EACCES;goto done;}
	if(!(data=malloc(st.st_size)))goto done;
	if(ssh_io(fd,data,st.st_size,false))goto done;
	ssh_put(b,data,st.st_size);r=b->bad?-1:0;
done:
	saved=errno;
	if(data){explicit_bzero(data,st.st_size);free(data);}
	close(fd);errno=saved;return r;
}

static int write_key(int dir,const char*path,const sshbuf*b){
	int fd=openat(dir,path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600),r=-1,saved;
	if(fd<0)return -1;
	if(!b->bad&&!ssh_io(fd,b->d,b->len,true)&&!fsync(fd))r=0;
	saved=errno;
	if(close(fd)<0&&r==0){saved=errno;r=-1;}
	if(r<0)unlinkat(dir,path,0);
	errno=saved;return r;
}

int ssh_keys(sshkeys*k,const char*dir){
	sshbuf b={0};
	uint8_t seed[32];
	mbedtls_mpi n,e,d,p,q;
	int r=-1,fd=-1;
	struct stat st;
	mbedtls_rsa_init(&k->rsa);
	mbedtls_mpi_init(&n);mbedtls_mpi_init(&e);mbedtls_mpi_init(&d);
	mbedtls_mpi_init(&p);mbedtls_mpi_init(&q);
	if(mkdir(dir,0700)<0&&errno!=EEXIST)goto done;
	if((fd=open(dir,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0||fstat(fd,&st)<0||
		st.st_uid!=geteuid()||(st.st_mode&077))goto done;
	if(read_key(fd,"ed25519.seed",&b)<0){
		if(errno!=ENOENT||ssh_random(NULL,seed,32))goto done;
		ssh_put(&b,seed,32);
		if(write_key(fd,"ed25519.seed",&b)<0)goto done;
	}
	if(b.len!=32)goto done;
	memcpy(seed,b.d,32);crypto_ed25519_key_pair(k->ed,k->pub,seed);
	ssh_free(&b);
	if(read_key(fd,"rsa.key",&b)<0){
		if(errno!=ENOENT||mbedtls_rsa_gen_key(&k->rsa,ssh_random,NULL,3072,65537)||
			mbedtls_rsa_export(&k->rsa,&n,&p,&q,&d,&e))goto done;
		ssh_text(&b,"aux-ssh-rsa-v1");
		ssh_mpint(&b,&n);ssh_mpint(&b,&e);ssh_mpint(&b,&d);ssh_mpint(&b,&p);ssh_mpint(&b,&q);
		if(write_key(fd,"rsa.key",&b)<0)goto done;
	}else{
		if(!ssh_equal(ssh_getstring(&b),"aux-ssh-rsa-v1")||ssh_getmpi(&b,&n)||
			ssh_getmpi(&b,&e)||ssh_getmpi(&b,&d)||ssh_getmpi(&b,&p)||ssh_getmpi(&b,&q)||
			!ssh_done(&b)||mbedtls_mpi_bitlen(&n)<2048||
			mbedtls_rsa_import(&k->rsa,&n,&p,&q,&d,&e)||mbedtls_rsa_complete(&k->rsa)||
			mbedtls_rsa_check_privkey(&k->rsa))goto done;
	}
	r=0;
done:
	if(fd>=0)close(fd);
	explicit_bzero(seed,sizeof(seed));ssh_free(&b);
	mbedtls_mpi_free(&n);mbedtls_mpi_free(&e);mbedtls_mpi_free(&d);
	mbedtls_mpi_free(&p);mbedtls_mpi_free(&q);
	if(r)ssh_keys_free(k);
	return r;
}

void ssh_keys_free(sshkeys*k){
	mbedtls_rsa_free(&k->rsa);explicit_bzero(k,sizeof(*k));
}

/* The public halves of the host keys in their wire form: what a peer is shown, and all it needs. */
int ssh_host_blobs(const sshkeys*k,sshhost*h){
	sshbuf b={0};
	mbedtls_mpi n,e;
	int r=-1;
	mbedtls_mpi_init(&n);mbedtls_mpi_init(&e);
	ssh_text(&b,"ssh-ed25519");ssh_string(&b,k->pub,32);
	if(b.bad||b.len>sizeof(h->blob[0]))goto done;
	memcpy(h->blob[0],b.d,b.len);h->length[0]=b.len;
	ssh_reset(&b);
	if(mbedtls_rsa_export(&k->rsa,&n,NULL,NULL,NULL,&e))goto done;
	ssh_text(&b,"ssh-rsa");ssh_mpint(&b,&e);ssh_mpint(&b,&n);
	if(b.bad||b.len>sizeof(h->blob[1]))goto done;
	memcpy(h->blob[1],b.d,b.len);h->length[1]=b.len;
	r=0;
done:
	mbedtls_mpi_free(&n);mbedtls_mpi_free(&e);ssh_free(&b);return r;
}

/* The signature of an exchange hash as the key exchange sends it: the algorithm's name, then the signature. */
int ssh_keys_sign(sshkeys*k,const char*algorithm,const uint8_t*hash,sshbuf*out){
	uint8_t digest[64],signature[512];
	int r=-1;
	ssh_text(out,algorithm);
	if(!strcmp(algorithm,"ssh-ed25519")){
		crypto_ed25519_sign(signature,k->ed,hash,32);ssh_string(out,signature,64);r=0;
	}else if(!strcmp(algorithm,"rsa-sha2-512")||!strcmp(algorithm,"rsa-sha2-256")){
		mbedtls_md_type_t md=!strcmp(algorithm,"rsa-sha2-512")?MBEDTLS_MD_SHA512:MBEDTLS_MD_SHA256;
		if(ssh_hash(hash,32,digest,md==MBEDTLS_MD_SHA512)||mbedtls_rsa_pkcs1_sign(&k->rsa,ssh_random,NULL,md,
			md==MBEDTLS_MD_SHA512?64:32,digest,signature))goto done;
		ssh_string(out,signature,mbedtls_rsa_get_len(&k->rsa));r=0;
	}
done:
	explicit_bzero(digest,sizeof(digest));explicit_bzero(signature,sizeof(signature));
	return r||out->bad?-1:0;
}

int ssh_verify(sshbuf key,const char*algorithm,sshbuf signature,const void*data,size_t size){
	sshbuf type=ssh_getstring(&key),name=ssh_getstring(&signature),sig=ssh_getstring(&signature);
	if(!ssh_done(&signature)||!ssh_equal(name,algorithm))return -1;
	if(ssh_equal(type,"ssh-ed25519")&&!strcmp(algorithm,"ssh-ed25519")){
		sshbuf pub=ssh_getstring(&key);
		if(!ssh_done(&key)||pub.len!=32||sig.len!=64)return -1;
		return crypto_ed25519_check(sig.d,pub.d,data,size);
	}
	if(!ssh_equal(type,"ssh-rsa")||
		(strcmp(algorithm,"rsa-sha2-256")&&strcmp(algorithm,"rsa-sha2-512")))return -1;
	mbedtls_mpi n,e;
	mbedtls_rsa_context rsa;
	uint8_t hash[64],padded[512]={0};
	mbedtls_mpi_init(&n);mbedtls_mpi_init(&e);mbedtls_rsa_init(&rsa);
	int r=-1;
	mbedtls_md_type_t md=!strcmp(algorithm,"rsa-sha2-512")?MBEDTLS_MD_SHA512:MBEDTLS_MD_SHA256;
	if(ssh_getmpi(&key,&e)||ssh_getmpi(&key,&n)||!ssh_done(&key)||
		mbedtls_mpi_bitlen(&n)<2048||mbedtls_rsa_import(&rsa,&n,NULL,NULL,NULL,&e)||
		mbedtls_rsa_complete(&rsa)||mbedtls_rsa_check_pubkey(&rsa))goto done;
	size_t len=mbedtls_rsa_get_len(&rsa);
	if(len>sizeof(padded)||sig.len>len||!sig.len)goto done;
	memcpy(padded+len-sig.len,sig.d,sig.len);
	r=ssh_hash(data,size,hash,md==MBEDTLS_MD_SHA512);
	if(!r)r=mbedtls_rsa_pkcs1_verify(&rsa,md,md==MBEDTLS_MD_SHA512?64:32,hash,padded);
done:
	mbedtls_mpi_free(&n);mbedtls_mpi_free(&e);mbedtls_rsa_free(&rsa);
	explicit_bzero(hash,sizeof(hash));return r;
}
