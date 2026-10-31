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
static vm_platform platform;
static vm_layout layout;
static uint8_t raw[8192];
static const uint8_t image_header[64]={
	0x4d,0x5a,0x40,0xfa,0xff,0x0b,0x00,0x14,
	0x00,0x00,0x08,0x00,0x00,0x00,0x00,0x00,
	0x50,0xf4,0x02,0x00,0x00,0x00,0x00,0x00,
	0x02,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x41,0x52,0x4d,0x64,0x40,0x00,0x00,0x00,
};

static void little64(uint8_t*p,uint64_t v){
	for(unsigned i=0;i<8;i++)p[i]=(uint8_t)(v>>(8*i));
}

static bool write_image(char*path,uint64_t flags,uint64_t page_size){
	uint8_t header[64];
	int fd=mkstemp(path);
	if(fd<0)return false;
	memcpy(header,image_header,sizeof(header));
	little64(header+24,flags);
	little64(header+16,page_size);
	if(write(fd,header,sizeof(header))!=sizeof(header)||
	   write(fd,raw,sizeof(raw))!=sizeof(raw)||close(fd)){
		unlink(path);
		return false;
	}
	return true;
}

static void platform_fixture(vm_platform*p){
	memset(p,0,sizeof(*p));
	p->generation=1;
	strcpy(p->provider,"test");
	strcpy(p->architecture,"arm64");
	p->max_vcpus=64;
	p->min_ipa_bits=32;
	p->max_ipa_bits=40;
	p->max_memory_size=(uint64_t)128*1024*1024;
	strcpy(p->run_model,"bounded");
	p->max_budget_us=10000;
	strcpy(p->memory_models[0],"host");
	strcpy(p->memory_models[1],"shared");
	strcpy(p->memory_models[2],"lent");
	p->n_memory_models=3;
	strcpy(p->default_memory_model,"host");
	p->page_size=VM_HOST_PAGE_SIZE;
	p->allocation_alignment=(uint64_t)2*1024*1024;
	p->ram_base_min=UINT64_C(0x40000000);
	p->ram_base_max=UINT64_C(0x80000000);
	p->ram_base_default=UINT64_C(0x40000000);
	p->ram_alignment=(uint64_t)2*1024*1024;
	p->shared_alignment=(uint64_t)2*1024*1024;
	p->shared_min_size=(uint64_t)2*1024*1024;
	p->shared_max_size=(uint64_t)64*1024*1024;
	p->strict_shared_dma=true;
	p->dma_coherent=true;
	strcpy(p->device_types[0],"pl011");
	strcpy(p->device_types[1],"ns16550");
	p->n_device_types=2;
	p->max_devices=64;
	p->mmio_base=UINT64_C(0x09000000);
	p->mmio_size=UINT64_C(0x01000000);
	p->mmio_alignment=VM_HOST_PAGE_SIZE;
	p->gic_version=3;
	p->dist_base=UINT64_C(0x08000000);
	p->dist_size=UINT64_C(0x10000);
	p->redist_base=UINT64_C(0x080a0000);
	p->redist_size=UINT64_C(0x20000)*64;
	p->redist_stride=UINT64_C(0x20000);
	p->spi_first=32;
	p->spi_count=224;
	p->irq_flags[0]=4;
	p->n_irq_flags=1;
	strcpy(p->psci_conduit,"hvc");
	p->timer_ppis[0]=29;
	p->timer_ppis[1]=30;
	p->timer_ppis[2]=27;
	p->timer_ppis[3]=26;
	p->timer_flags[0]=p->timer_flags[1]=p->timer_flags[2]=p->timer_flags[3]=4;
	p->counter_hz=24000000;
	strcpy(p->cpu_id_scheme,"affinity-linear16");
	strcpy(p->boot_formats[0],"image");
	strcpy(p->boot_formats[1],"raw");
	p->n_boot_formats=2;
	p->image_alignment=(uint64_t)2*1024*1024;
	p->dtb_capacity=VM_HOST_DTB_CAPACITY;
	strcpy(p->features[0],"shared-run-v1");
	p->n_features=1;
}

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

static void layout_tests(void){
	char err[VM_HOST_ERROR_MAX]={0};
	char kernel[]="/run/vm-host-layout-XXXXXX";
	char json[512];
	int fd=mkstemp(kernel);
	if(fd<0)return;
	memset(raw,0,sizeof(raw));
	write(fd,raw,sizeof(raw));
	close(fd);
	platform_fixture(&platform);
	snprintf(json,sizeof(json),
		"{\"boot\":{\"kernel\":\"%s\",\"format\":\"raw\"},\"memory\":{\"size\":\"64M\"}}",
		kernel);
	if(check(load_config(json,&cfg,err,sizeof(err)),"prepare a layout configuration")){
		if(!check(!vm_layout_compute(&cfg,&platform,&layout,err,sizeof(err)),
			"compute a layout"))
			fprintf(stderr,"vm-host self test: %s\n",err);
		check(layout.ram_base==platform.ram_base_default&&
			layout.ram_size==(uint64_t)64*1024*1024,"RAM uses the platform default");
		check(layout.image_address==layout.ram_base&&
			layout.image_size==sizeof(raw),"raw images load at the RAM base");
		check((layout.dtb_address&(platform.image_alignment-1))==0&&
			layout.dtb_size==platform.dtb_capacity,"the DTB takes an aligned gap");
		check(layout.device_mmio[0]==platform.mmio_base&&
			layout.device_irq[0]==platform.spi_first,
			"automatic device resources start at the first free slot");
	}
	snprintf(json,sizeof(json),
		"{\"boot\":{\"kernel\":\"%s\",\"format\":\"raw\"},\"memory\":{\"size\":\"64M\","
		"\"base\":\"0x40100000\"}}",kernel);
	check(load_config(json,&cfg,err,sizeof(err)),"parse an explicit unaligned base");
	check(vm_layout_compute(&cfg,&platform,&layout,err,sizeof(err))!=0,
		"an unaligned memory base fails");
	unlink(kernel);
	printf("VM_HOST_LAYOUT_PASS\n");
}

static void image_tests(void){
	char err[VM_HOST_ERROR_MAX]={0};
	char kernel[]="/run/vm-host-image-XXXXXX";
	char json[512];
	platform_fixture(&platform);
	if(!check(write_image(kernel,UINT64_C(0x2),0x1000U),
		"stage a little-endian 4K Image"))return;
	snprintf(json,sizeof(json),
		"{\"boot\":{\"kernel\":\"%s\",\"format\":\"image\"},\"memory\":{\"size\":\"64M\"}}",
		kernel);
	if(check(load_config(json,&cfg,err,sizeof(err)),"parse an image configuration")){
		if(!check(!vm_layout_compute(&cfg,&platform,&layout,err,sizeof(err)),
			"compute a 4K Image layout"))
			fprintf(stderr,"vm-host self test: %s\n",err);
		check(layout.image_address==platform.ram_base_default+
			UINT64_C(0x80000)&&layout.image_size==sizeof(raw)+64U,
			"the Image header supplies the text offset and image size");
	}
	unlink(kernel);
	strcpy(kernel,"/run/vm-host-image-XXXXXX");
	if(!check(write_image(kernel,UINT64_C(0x4),0x1000U),
		"stage a 16K Image"))return;
	snprintf(json,sizeof(json),
		"{\"boot\":{\"kernel\":\"%s\",\"format\":\"image\"},\"memory\":{\"size\":\"64M\"}}",
		kernel);
	check(load_config(json,&cfg,err,sizeof(err))&&
		vm_layout_compute(&cfg,&platform,&layout,err,sizeof(err))!=0,
		"a 16K Image is refused by a 4K platform");
	unlink(kernel);
	printf("VM_HOST_IMAGE_PASS\n");
}

static void dtb_tests(void){
	char err[VM_HOST_ERROR_MAX]={0};
	void*dtb=malloc(VM_HOST_DTB_CAPACITY);
	char kernel[]="/run/vm-host-dtb-XXXXXX";
	char json[512];
	int fd=mkstemp(kernel);
	if(fd<0||!dtb)return;
	memset(raw,0,sizeof(raw));
	write(fd,raw,sizeof(raw));
	close(fd);
	platform_fixture(&platform);
	snprintf(json,sizeof(json),
		"{\"boot\":{\"kernel\":\"%s\",\"format\":\"raw\"},\"memory\":{\"size\":\"64M\"}}",
		kernel);
	if(check(load_config(json,&cfg,err,sizeof(err))&&
		!vm_layout_compute(&cfg,&platform,&layout,err,sizeof(err)),
		"prepare a DTB layout")){
		size_t size=0;
		check(!vm_dtb_generate(&cfg,&platform,&layout,dtb,VM_HOST_DTB_CAPACITY,
			&size,err,sizeof(err)),"generate a guest DTB");
		check(!fdt_check_header(dtb)&&fdt_totalsize(dtb)==size,
			"the generated DTB has a valid header");
		check(fdt_path_offset(dtb,"/intc")>=0&&fdt_path_offset(dtb,"/timer")>=0&&
			fdt_path_offset(dtb,"/psci")>=0,"the DTB has platform nodes");
		check(fdt_path_offset(dtb,"/soc/serial@9000000")>=0,
			"the default console is placed from the layout");
		check(fdt_path_offset(dtb,"/chosen")>=0,
			"the DTB has a chosen node");
		check(!vm_dtb_validate(&cfg,&platform,&layout,dtb,size,err,sizeof(err)),
			"the generated DTB validates against its platform");
		check(fdt_path_offset(dtb,"/gunyah-vm-config")<0,
			"the DTB has no provider node unless the platform requests one");
		{
			int node=fdt_path_offset(dtb,"/memory@40000000");
			uint32_t bad[4]={0,0x40000000,0,0x2000000};
			check(node>=0&&!fdt_setprop(dtb,node,"reg",bad,sizeof(bad))&&
				vm_dtb_validate(&cfg,&platform,&layout,dtb,size,err,sizeof(err)),
				"a memory contradiction is refused");
		}
	}else if(err[0])fprintf(stderr,"vm-host self test: %s\n",err);
	platform_fixture(&platform);
	platform.gunyah_config=true;
	platform.gunyah_ipa_base=UINT64_C(0x40000000);
	platform.gunyah_memory_size=(uint64_t)64*1024*1024;
	platform.gunyah_dt_reserve=(uint64_t)2*1024*1024;
	platform.gunyah_doorbell_label=1;
	if(check(load_config(json,&cfg,err,sizeof(err))&&
		!vm_layout_compute(&cfg,&platform,&layout,err,sizeof(err))&&
		layout.dtb_address==layout.ram_base+platform.gunyah_dt_reserve,
		"the provider reserves its DTB placement")){
		size_t size=0;
		check(!vm_dtb_generate(&cfg,&platform,&layout,dtb,VM_HOST_DTB_CAPACITY,
			&size,err,sizeof(err))&&
			!fdt_check_header(dtb)&&
			fdt_path_offset(dtb,"/gunyah-vm-config/vcpus")>=0&&
			fdt_path_offset(dtb,"/gunyah-vm-config/memory")>=0&&
			fdt_path_offset(dtb,"/gunyah-vm-config/vdevices/bell-1")>=0&&
			!vm_dtb_validate(&cfg,&platform,&layout,dtb,size,err,sizeof(err)),
			"a provider guest configuration is emitted from Platform data");
	}
	free(dtb);
	unlink(kernel);
	printf("VM_HOST_DTB_PASS\n");
}

int vm_host_selftest(void){
	config_tests();
	layout_tests();
	image_tests();
	dtb_tests();
	printf("vm-host self test: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
