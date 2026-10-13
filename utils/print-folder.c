#include<err.h>
#include<stdio.h>
#include<stdlib.h>
#include<limits.h>
#include<string.h>
#include<unistd.h>
int main(int argc,char**argv){
	size_t len,i,p;
	char buff1[PATH_MAX],buff2[PATH_MAX],absolute[PATH_MAX];
	if(argc>3||argc<2||!argv[1])
		errx(1,"Usage: print-folder <OBJ> [PREFIX]");
	char*path=argv[1],*c;
	if(path[0]!='/'){
		if(!getcwd(absolute,sizeof(absolute)))err(1,"getcwd");
		len=strlen(absolute);
		if(len+1+strlen(path)>=sizeof(absolute))errx(1,"object path too long");
		absolute[len++]='/';
		strcpy(absolute+len,path);
		path=absolute;
	}
	const char*o=getenv("O");
	if(o&&*o){
		memset(buff1,0,sizeof(buff1));
		if(!realpath(o,buff1))errx(1,"unknown output folder");
		if((len=strlen(buff1))>0&&buff1[len-1]!='/')buff1[len++]='/';
		if(strncmp(buff1,path,len)!=0)errx(1,"output folder mismatch");
		path+=len;
		while(*path=='/')path++;
	}
	if(!*path||*path=='/')errx(1,"invalid obj path");
	memset(buff1,0,sizeof(buff1));
	strncpy(buff1,path,sizeof(buff1)-1);
	do{
		memset(buff2,0,sizeof(buff2));
		len=strlen(buff1);
		for(i=0,p=0;i<len;i++)if(buff1[i]=='/'){
			if(i>0&&buff1[i-1]=='/')continue;
			buff2[p++]='-';
		}else buff2[p++]=buff1[i];
		while(p>0&&buff2[p-1]=='-')buff2[p--]=0;
		printf("%s%s\n",argv[2]?:"",buff2);
		if((c=strrchr(buff1,'/')))*c=0;
	}while(c);
	return 0;
}
