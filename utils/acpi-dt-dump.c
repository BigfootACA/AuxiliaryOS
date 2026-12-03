/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Host tool: run the device-tree ACPI description library on a DTB. */

#include"acpi-dt.h"
#include<stdio.h>
#include<stdlib.h>

static uint8_t checksum(const uint8_t*data,size_t size){
	uint8_t sum=0;
	for(size_t i=0;i<size;i++)sum+=data[i];
	return (uint8_t)(0-sum);
}

/* Header identity is the generator's business; a fixed one keeps diffs quiet. */
static int write_table(const char*dir,const char*signature,uint8_t revision,const void*payload,size_t size){
	char path[4096];
	size_t length=36+size;
	uint8_t*table=calloc(1,length);
	if(!table)return ENOMEM;
	memcpy(table,signature,4);
	for(int i=0;i<4;i++)table[4+i]=(uint8_t)(length>>(i*8));
	table[8]=revision;
	memcpy(table+10,"AUXOS ",6);
	memcpy(table+16,"AUXOS   ",8);
	table[24]=1;
	memcpy(table+28,"AUX ",4);
	table[32]=1;
	memcpy(table+36,payload,size);
	table[9]=checksum(table,length);
	snprintf(path,sizeof(path),"%s/%s.aml",dir,signature);
	FILE*file=fopen(path,"wb");
	int error=file&&fwrite(table,1,length,file)==length?0:EIO;
	if(file)fclose(file);
	free(table);
	if(!error)printf("%s %zu\n",signature,length);
	return error;
}

static int reserve_page(void*context,uint64_t*address){
	const char*value=getenv("ACPI_DT_RESERVE_PAGE");
	char*end;
	if(!value||!*value)return ENOSYS;
	unsigned long long page=strtoull(value,&end,0);
	if(*end||!page||page&0xfff)return EINVAL;
	*address=page;
	return 0;
}

static const acpi_dt_services services={.reserve_page=reserve_page};

int main(int argc,char**argv){
	if(argc!=3){
		fprintf(stderr,"usage: %s <dtb> <output directory>\n",argv[0]);
		return 2;
	}
	FILE*file=fopen(argv[1],"rb");
	if(!file){
		perror(argv[1]);
		return 1;
	}
	fseek(file,0,SEEK_END);
	long size=ftell(file);
	fseek(file,0,SEEK_SET);
	void*fdt=size>0?malloc((size_t)size):NULL;
	if(!fdt||fread(fdt,1,(size_t)size,file)!=(size_t)size){
		fclose(file);
		fprintf(stderr,"%s: cannot read\n",argv[1]);
		return 1;
	}
	fclose(file);
	acpi_dt_context context;
	int error=acpi_dt_context_create(&context,fdt,&services);
	if(error){
		fprintf(stderr,"context: %s\n",strerror(error));
		return 1;
	}
	acpi_dt_run_drivers(&context);
	aml_bytes body;
	aml_bytes_init(&body);
	if(!(error=acpi_dt_build_dsdt(&context,&body)))error=write_table(argv[2],"DSDT",2,body.data,body.size);
	aml_bytes_free(&body);
	int(*const builders[])(acpi_dt_context*,acpi_dt_table*)={
		acpi_dt_build_iort,acpi_dt_build_pptt,acpi_dt_build_dbg2,acpi_dt_build_csrt,
	};
	for(size_t i=0;!error&&i<sizeof(builders)/sizeof(builders[0]);i++){
		acpi_dt_table table={0};
		int result=builders[i](&context,&table);
		if(result==ENODEV)continue;
		if(!(error=result)){
			char signature[5]={0};
			memcpy(signature,table.signature,4);
			error=write_table(argv[2],signature,table.revision,table.data,table.size);
		}
		free(table.data);
	}
	acpi_dt_context_destroy(&context);
	free(fdt);
	if(error)fprintf(stderr,"%s\n",strerror(error));
	return error?1:0;
}
