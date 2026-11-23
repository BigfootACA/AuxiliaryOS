/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/firmware/smbios-dt.h>
#include<kernel/core/board-name.h>

typedef struct smbios3_entry_host{
	char anchor[5];
	unsigned char checksum,length,major,minor,document,revision,reserved;
	unsigned maximum_size;
	unsigned long long address;
}__attribute__((packed))smbios3_entry_host;

extern int smbios_generate_records(const void*tree,uint8_t**data,size_t*size);

static unsigned char checksum(const void*p,size_t n){
	const unsigned char*b=p;
	unsigned char sum=0;
	for(size_t i=0;i<n;i++)sum+=b[i];
	return sum;
}

static void*read_blob(const char*name,size_t*size){
	FILE*f=fopen(name,"rb");
	void*p=NULL;
	long n;
	if(!f||fseek(f,0,SEEK_END)||((n=ftell(f))<0)||fseek(f,0,SEEK_SET)||
		!(p=malloc((size_t)n))||fread(p,1,(size_t)n,f)!=(size_t)n){
		free(p);
		if(f)fclose(f);
		return NULL;
	}
	fclose(f),*size=(size_t)n;
	return p;
}

int main(int argc,char**argv){
	void*description=NULL,*root;
	uint8_t*baseline=NULL,*merged=NULL;
	size_t description_size,root_size,baseline_size,merged_size;
	smbios_dt_result result={0};
	char error[256]={0};
	const char*board=NULL;
	if(argc==6&&!strcmp(argv[1],"--board"))board=argv[2],argv+=2,argc-=2;
	if(argc!=4){fprintf(stderr,"usage: %s [--board NAME] DESCRIPTION.DTB|--baseline ROOT.DTB OUTPUT\n",argv[0]);return 2;}
	if(board){
		size_t length=strlen(board);
		int r=board_name_check(board,length,BOARD_NAME_MAX);
		if(r==E2BIG){fprintf(stderr,"--board rejected: %s (%zu bytes)\n",board_name_reason(r),length);return 2;}
		if(r){fprintf(stderr,"--board rejected: %s\n",board_name_reason(r));return 2;}
	}
	bool described=strcmp(argv[1],"--baseline")!=0;
	if((described&&!(description=read_blob(argv[1],&description_size)))||
		!(root=read_blob(argv[2],&root_size))){fprintf(stderr,"cannot read input: %s\n",strerror(errno));return 1;}
	if((described&&fdt_check_full(description,description_size))||fdt_check_full(root,root_size)||
		smbios_generate_records(root,&baseline,&baseline_size)){
		fprintf(stderr,"invalid FDT or baseline generation failed\n");return 1;
	}
	if(described&&smbios_dt_build(description,description_size,root,board,baseline,baseline_size,&result,error,sizeof(error))){
		fprintf(stderr,"description rejected: %s\n",error);return 1;
	}
	if(!described){result=(smbios_dt_result){.data=baseline,.size=baseline_size,.version={3,6,0}};baseline=NULL;}
	merged_size=sizeof(smbios3_entry_host)+result.size;
	merged=calloc(1,merged_size);
	if(!merged)return 1;
	smbios3_entry_host*entry=(void*)merged;
	memcpy(entry->anchor,"_SM3_",5);
	entry->length=sizeof(*entry),entry->major=result.version[0],entry->minor=result.version[1];
	entry->document=result.version[2],entry->revision=1,entry->maximum_size=result.size;
	entry->address=sizeof(*entry);
	memcpy(merged+sizeof(*entry),result.data,result.size);
	entry->checksum=(unsigned char)(0-checksum(entry,sizeof(*entry)));
	FILE*out=fopen(argv[3],"wb");
	if(!out||fwrite(merged,1,merged_size,out)!=merged_size){fprintf(stderr,"cannot write output\n");return 1;}
	fclose(out),free(description),free(root),free(baseline),free(result.data),free(merged);
	return 0;
}
