/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <mbedtls/sha256.h>
#include <monocypher-ed25519.h>

static void save(const char *directory,const char *name,const void *data,size_t size)
{
	char path[1024];
	if(snprintf(path,sizeof(path),"%s/%s",directory,name)>=(int)sizeof(path))exit(1);
	FILE *file=fopen(path,"wb");
	if(!file||fwrite(data,1,size,file)!=size||fclose(file))exit(1);
}

static void serial(unsigned char *data,size_t size,uint64_t value)
{
	for(unsigned i=0;i<8;i++)data[16+i]=value>>(8*i);
	unsigned char digest[32];
	memset(data+32,0,32);
	if(mbedtls_sha256(data,size,digest,0))exit(1);
	memcpy(data+32,digest,32);
}

int main(int argc,char **argv)
{
	if(argc!=3)return 1;
	FILE *input=fopen(argv[1],"rb");
	if(!input)return 1;
	if(fseek(input,0,SEEK_END))return 1;
	long length=ftell(input);
	if(length<80||length>16*1024*1024)return 1;
	rewind(input);
	unsigned char *data=malloc(length);
	if(!data||fread(data,1,length,input)!=(size_t)length||fclose(input))return 1;
	/* RFC 8032's public test seed; only this host fixture tool contains it. */
	uint8_t seed[32]={
		0x9d,0x61,0xb1,0x9d,0xef,0xfd,0x5a,0x60,0xba,0x84,0x4a,0xf4,0x92,0xec,0x2c,0xc4,
		0x44,0x49,0xc5,0x69,0x7b,0x32,0x69,0x19,0x70,0x3b,0xac,0x03,0x1c,0xae,0x7f,0x60,
	};
	uint8_t secret[64],public[32],signature[64];
	crypto_ed25519_key_pair(secret,public,seed);
	save(argv[2],"test-policy.pub",public,32);
	serial(data,length,10);
	crypto_ed25519_sign(signature,secret,data,length);
	save(argv[2],"test-policy.bin",data,length);
	save(argv[2],"test-policy.sig",signature,64);
	serial(data,length,20);
	save(argv[2],"test-tampered.bin",data,length);
	data[8]=2;
	serial(data,length,11);
	crypto_ed25519_sign(signature,secret,data,length);
	save(argv[2],"test-malformed.bin",data,length);
	save(argv[2],"test-malformed.sig",signature,64);
	crypto_wipe(secret,sizeof(secret));
	free(data);
	return 0;
}
