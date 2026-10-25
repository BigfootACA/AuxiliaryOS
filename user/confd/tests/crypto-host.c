/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../secret-crypto.h"
#include<crypt.h>
#include<dlfcn.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

static unsigned failed;

static void check(bool ok,const char*name){
	printf("secret crypto: %s: %s\n",ok?"ok":"FAIL",name);
	if(!ok)failed++;
}

int main(void){
	unsigned char key[32]={0},header[32]={0},cipher[48],plain[32],wrong[32]={1};
	const char input[32]="confd-crypto-canary";
	struct crypt_data hash;
	void*library=dlopen("libcrypt.so",RTLD_NOW|RTLD_LOCAL);
	char*(*reference)(const char*,const char*)=library?dlsym(library,"crypt"):NULL;
	char password[257];
	bool hashes=reference!=NULL;
	for(unsigned n=0;hashes&&n<5;n++){
		unsigned length=(unsigned[]){0,1,65,128,256}[n];
		memset(password,'x',length);password[length]=0;
		const char*expected=reference(password,"$6$rounds=1000$codexsalt$");
		hashes=expected&&crypt_r(password,"$6$rounds=1000$codexsalt$",&hash)&&!strcmp(hash.output,expected);
		if(!hashes)printf("secret crypto: hash vector %u failed, errno %d\n",n,errno);
		explicit_bzero(&hash,sizeof(hash));
	}
	check(hashes,"SHA512-crypt agrees with system libcrypt at password block boundaries");
	check(!crypt_r("x","$1$bad$",&hash)&&errno==EINVAL,"unsupported hash schemes rejected");
	check(!crypt_r("x","$6$rounds=999999999$salt$",&hash)&&errno==EINVAL,"unbounded password work rejected");
	check(confd_secret_crypt(true,key,header,input,sizeof(input),cipher)==0&&
		confd_secret_crypt(false,key,header,cipher,sizeof(cipher),plain)==0&&
		!memcmp(input,plain,sizeof(input)),"AES-256-GCM encrypts and authenticates a round trip");
	memset(plain,0xa5,sizeof(plain));cipher[7]^=1;
	check(confd_secret_crypt(false,key,header,cipher,sizeof(cipher),plain)<0&&plain[0]==0xa5,
		"tampered ciphertext releases no plaintext");
	cipher[7]^=1;header[0]^=1;
	check(confd_secret_crypt(false,key,header,cipher,sizeof(cipher),plain)<0,"header authenticated as AAD");
	header[0]^=1;
	check(confd_secret_crypt(false,wrong,header,cipher,sizeof(cipher),plain)<0,"wrong key rejected");
	check(confd_secret_crypt(false,key,header,cipher,sizeof(cipher)-1,plain)<0,"truncation rejected");
	char dir[]="/tmp/confd-secret-host-XXXXXX",file[256],keyfile[256];
	void*data=NULL;
	size_t size=0;
	struct stat st;
	bool files=mkdtemp(dir)!=NULL;
	snprintf(file,sizeof(file),"%s/store",dir);snprintf(keyfile,sizeof(keyfile),"%s/key",dir);
	check(files&&confd_secret_key(keyfile,key,true)==0&&stat(keyfile,&st)==0&&(st.st_mode&0777)==0600&&
		confd_secret_key(keyfile,wrong,false)==0&&!memcmp(key,wrong,32),"root-only external device key round trip");
	check(confd_secret_write(file,cipher,sizeof(cipher),true)==0&&
		confd_secret_read(file,&data,&size)==0&&size==sizeof(cipher)&&!memcmp(data,cipher,size)&&
		stat(file,&st)==0&&(st.st_mode&0777)==0600,"atomic private store round trip");
	free(data);
	check(confd_secret_write(file,cipher,sizeof(cipher),true)<0&&errno==EEXIST,"initialization cannot overwrite a store");
	check(chmod(keyfile,0640)==0&&confd_secret_key(keyfile,key,false)<0&&errno==EACCES,"unsafe key permissions rejected");
	unlink(keyfile);
	check(confd_secret_key(keyfile,key,false)<0&&errno==ENOENT,"missing key explicitly rejected");
	unlink(file);symlink("/etc/passwd",file);
	check(confd_secret_read(file,&data,&size)<0,"symlink store rejected");
	unlink(file);rmdir(dir);
	explicit_bzero(key,sizeof(key));explicit_bzero(wrong,sizeof(wrong));explicit_bzero(password,sizeof(password));
	if(library)dlclose(library);
	return failed?1:0;
}
