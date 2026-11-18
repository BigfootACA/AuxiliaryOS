#include"pkgd.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

static int image_hash_valid(const char*hash){
	if(!hash||strlen(hash)!=64)return 0;
	for(size_t index=0;index<64;index++)
		if((hash[index]<'0'||hash[index]>'9')&&
		   (hash[index]<'a'||hash[index]>'f'))return 0;
	return 1;
}

int pkgd_system_image_contains(const char*path,const char*hash){
	char line[128];int found=0,error=0;
	FILE*file;
	if(!path||!image_hash_valid(hash)){errno=EINVAL;return -1;}
	if(!(file=fopen(path,"r")))return -1;
	while(fgets(line,sizeof(line),file)){
		size_t length=strlen(line);
		if(!length||line[length-1]!='\n'){error=EINVAL;break;}
		line[length-1]=0;
		if(line[0]=='#')continue;
		if(!image_hash_valid(line)){error=EINVAL;break;}
		if(!strcmp(line,hash))found=1;
	}
	if(ferror(file)&&!error)error=errno?errno:EIO;
	if(fclose(file)<0&&!error)error=errno?errno:EIO;
	if(error){errno=error;return -1;}
	return found;
}
