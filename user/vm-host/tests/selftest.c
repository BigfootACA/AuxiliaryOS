/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../vm-host.h"
#include<libfdt.h>
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/stat.h>

static unsigned passed,failed;
static vm_config cfg;
static uint8_t raw[4096];

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,fprintf(stderr,"vm-host self test: FAIL: %s\n",what);
	return ok;
}

static int write_text(const char*path,const char*text){
	FILE*f=fopen(path,"wb");
	if(!f)return -1;
	if(fwrite(text,1,strlen(text),f)!=strlen(text)){fclose(f);return -1;}
	return fclose(f);
}


static bool load_config(const char*json,vm_config*cfg,char*err,size_t errsize){
	char path[]="/run/vm-host-config-XXXXXX";
	int fd;
	bool ok;
	mkdir("/run",0755);
	fd=mkstemp(path);
	if(fd<0){
		fprintf(stderr,"vm-host self test: mkstemp %s: %s\n",path,strerror(errno));
		return false;
	}
	close(fd);
	if(write_text(path,json)){
		fprintf(stderr,"vm-host self test: write %s: %s\n",path,strerror(errno));
		unlink(path);
		return false;
	}
	void*tree=NULL;
	ok=!vm_json_load(path,&tree,err,errsize)&&
		!vm_config_from_tree(tree,cfg,err,errsize);
	if(!ok)fprintf(stderr,"vm-host self test: %s\n",err[0]?err:"(no detail)");
	vm_json_free(tree);
	unlink(path);
	return ok;
}

static void config_tests(void){
	char err[VM_HOST_ERROR_MAX]={0};
	char kernel[]="/run/vm-host-kernel-XXXXXX";
	int fd=mkstemp(kernel);
	char json[512];
	if(fd<0)return;
	memset(raw,0x5a,sizeof(raw));
	write(fd,raw,sizeof(raw));
	close(fd);
	snprintf(json,sizeof(json),
		"{\"boot\":{\"kernel\":\"%s\",\"format\":\"raw\"}}",kernel);
	if(check(load_config(json,&cfg,err,sizeof(err)),"parse a minimal configuration"))
		check(cfg.version==1&&cfg.cpus==1&&cfg.n_devices==1&&
			cfg.devices[0].type==VM_DEVICE_PL011,
			"defaults fill one PL011 console");
	snprintf(json,sizeof(json),
		"{\"boot\":{\"kernel\":\"%s\"},\"unknown\":true}",kernel);
	check(!load_config(json,&cfg,err,sizeof(err)),"unknown keys fail");
	snprintf(json,sizeof(json),
		"{\"boot\":{\"kernel\":\"%s\"},\"boot\":{\"format\":\"raw\"}}",kernel);
	check(!load_config(json,&cfg,err,sizeof(err)),"duplicate keys fail");
	snprintf(json,sizeof(json),
		"{\"boot\":{\"kernel\":\"%s\"},\"devices\":[]}",kernel);
	check(!load_config(json,&cfg,err,sizeof(err)),
		"an empty device list needs an explicit console command line");
	snprintf(json,sizeof(json),
		"{\"boot\":{\"kernel\":\"%s\",\"cmdline\":\"\"},\"devices\":[]}",kernel);
	check(load_config(json,&cfg,err,sizeof(err)),"an explicit empty command line is allowed");
	snprintf(json,sizeof(json),
		"{\"boot\":{\"kernel\":\"%s\"},\"memory\":{\"size\":\"64M\"}}",kernel);
	check(load_config(json,&cfg,err,sizeof(err))&&
		cfg.memory_size==(uint64_t)64*1024*1024,"size strings use binary units");
	snprintf(json,sizeof(json),
		"{\"boot\":{\"kernel\":\"%s\"},\"cpus\":{\"count\":2,\"affinity\":[1,1]}}",kernel);
	check(!load_config(json,&cfg,err,sizeof(err)),"duplicate CPU affinity fails");
	unlink(kernel);
	printf("VM_HOST_CONFIG_PASS\n");
}

int vm_host_selftest(void){
	config_tests();
	printf("vm-host self test: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
