/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"vm-host.h"
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

static uint64_t align_up(uint64_t v,uint64_t a){
	return (v+a-1)/a*a;
}

static uint64_t align_down(uint64_t v,uint64_t a){
	return v/a*a;
}

static bool overlap(uint64_t a,uint64_t as,uint64_t b,uint64_t bs){
	if(!as||!bs)return false;
	return a<b+bs&&b<a+as;
}

static bool format_supported(const vm_platform*p,const char*fmt){
	for(unsigned i=0;i<p->n_boot_formats;i++)
		if(!strcmp(p->boot_formats[i],fmt))return true;
	return false;
}

static bool device_supported(const vm_platform*p,vm_device_kind k){
	static const char*const names[]={"pl011","ns16550","virtio-console",
		"virtio-blk","virtio-rng","virtio-net"};
	for(unsigned i=0;i<p->n_device_types;i++)
		if(!strcmp(p->device_types[i],names[k]))return true;
	return false;
}

static int file_size(const char*path,uint64_t*size,char*err,size_t errsize){
	struct stat st;
	if(stat(path,&st)){
		vm_error(err,errsize,"%s: %s",path,strerror(errno));
		return -1;
	}
	if(!S_ISREG(st.st_mode)||st.st_size<=0){
		vm_error(err,errsize,"%s: not a nonempty regular file",path);
		return -1;
	}
	*size=(uint64_t)st.st_size;
	return 0;
}

static uint64_t little64(const uint8_t*p){
	uint64_t v=0;
	for(unsigned i=0;i<8;i++)v|=(uint64_t)p[i]<<(8*i);
	return v;
}

#define ARM64_IMAGE_FLAG_BE_SHIFT        0U
#define ARM64_IMAGE_FLAG_PAGE_SHIFT      1U
#define ARM64_IMAGE_FLAG_PAGE_MASK       0x3U
#define ARM64_IMAGE_FLAG_PAGE_4K        1U
#define ARM64_IMAGE_FLAG_PAGE_16K       2U
#define ARM64_IMAGE_FLAG_PAGE_64K       3U

static uint64_t image_page_size(uint64_t flags){
	switch((flags>>ARM64_IMAGE_FLAG_PAGE_SHIFT)&ARM64_IMAGE_FLAG_PAGE_MASK){
	case ARM64_IMAGE_FLAG_PAGE_4K:return UINT64_C(0x1000);
	case ARM64_IMAGE_FLAG_PAGE_16K:return UINT64_C(0x4000);
	case ARM64_IMAGE_FLAG_PAGE_64K:return UINT64_C(0x10000);
	default:return 0;
	}
}

static int image_metadata(const char*path,uint64_t*size,uint64_t*text_offset,
	uint64_t*image_size,uint64_t*entry_offset,uint64_t page_size,
	char*err,size_t errsize){
	uint8_t header[64];
	int fd;
	ssize_t got;
	uint64_t flags,image_page;
	*text_offset=0;
	*image_size=0;
	*entry_offset=0;
	if(file_size(path,size,err,errsize))return -1;
	fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0){
		vm_error(err,errsize,"%s: %s",path,strerror(errno));
		return -1;
	}
	got=read(fd,header,sizeof(header));
	close(fd);
	if(got!=(ssize_t)sizeof(header)||memcmp(header+56,"ARM\x64",4)){
		vm_error(err,errsize,"%s: not an arm64 Image",path);
		return -1;
	}
	*text_offset=little64(header+8);
	*image_size=little64(header+16);
	flags=little64(header+24);
	image_page=image_page_size(flags);
	if(!*image_size||(flags&BIT(ARM64_IMAGE_FLAG_BE_SHIFT))||
	   !image_page||image_page!=page_size){
		vm_error(err,errsize,"%s: unsupported Image header",path);
		return -1;
	}
	return 0;
}

int vm_layout_compute(const vm_config*cfg,const vm_platform*p,vm_layout*l,char*err,size_t errsize){
	uint64_t image_file_size=0,text_offset=0,kernel_image_size=0;
	uint64_t ram_end;
	uint64_t image_start,image_end;
	uint64_t dtb_start,dtb_end;
	uint64_t initrd_start=0;
	uint64_t seen_mmio[VM_HOST_MAX_DEVICES],seen_irq[VM_HOST_MAX_DEVICES];
	unsigned n_mmio=0,n_irq=0;
	memset(l,0,sizeof(*l));
	if(cfg->cpus<1||cfg->cpus>p->max_vcpus){
		vm_error(err,errsize,"cpus.count exceeds the platform maximum");
		return -1;
	}
	if(cfg->n_affinity&&cfg->n_affinity!=cfg->cpus){
		vm_error(err,errsize,"cpus.affinity does not name every CPU");
		return -1;
	}
	if(cfg->n_devices>p->max_devices){
		vm_error(err,errsize,"too many devices for the platform");
		return -1;
	}
	if(!format_supported(p,cfg->format)){
		vm_error(err,errsize,"boot.format is not advertised by the platform");
		return -1;
	}
	if(cfg->memory_size>p->max_memory_size){
		vm_error(err,errsize,"memory.size exceeds the platform ceiling");
		return -1;
	}
	if(cfg->memory_size<=(uint64_t)32*1024*1024){
		vm_error(err,errsize,"memory.size must be at least 32MiB");
		return -1;
	}
	if(cfg->memory_size&(p->allocation_alignment-1)){
		vm_error(err,errsize,"memory.size is not allocation aligned");
		return -1;
	}
	l->ram_base=cfg->memory_base_set?cfg->memory_base:p->ram_base_default;
	l->ram_size=cfg->memory_size;
	if((l->ram_base&(p->ram_alignment-1))||l->ram_base<p->ram_base_min||
		l->ram_base>p->ram_base_max){
		vm_error(err,errsize,"memory.base is not allowed by the platform");
		return -1;
	}
	ram_end=l->ram_base+l->ram_size;
	if(ram_end<l->ram_base){
		vm_error(err,errsize,"memory range overflows");
		return -1;
	}
	if(overlap(l->ram_base,l->ram_size,p->mmio_base,p->mmio_size)||
		overlap(l->ram_base,l->ram_size,p->dist_base,p->dist_size)||
		overlap(l->ram_base,l->ram_size,p->redist_base,p->redist_size)){
		vm_error(err,errsize,"memory overlaps a platform device window");
		return -1;
	}
	l->ipa_bits=p->min_ipa_bits;
	while(l->ipa_bits<p->max_ipa_bits&&(ram_end>(UINT64_C(1)<<l->ipa_bits)))l->ipa_bits++;
	if(ram_end>(UINT64_C(1)<<l->ipa_bits)){
		vm_error(err,errsize,"memory does not fit the IPA");
		return -1;
	}
	strlcpy(l->memory_model,strcmp(cfg->memory_model,"auto")?
		cfg->memory_model:p->default_memory_model,sizeof(l->memory_model));
	{
		bool listed=false;
		for(unsigned i=0;i<p->n_memory_models;i++)
			if(!strcmp(p->memory_models[i],l->memory_model))listed=true;
		if(!listed){
			vm_error(err,errsize,"memory.model is not advertised by the platform");
			return -1;
		}
	}
	if(cfg->shared_size&&strcmp(l->memory_model,"host")){
		if(cfg->shared_size&(p->shared_alignment-1)||
			cfg->shared_size<p->shared_min_size||cfg->shared_size>p->shared_max_size){
			vm_error(err,errsize,"memory.shared-size is not platform aligned");
			return -1;
		}
		if(cfg->shared_size>l->ram_size/2){
			vm_error(err,errsize,"memory.shared-size exceeds half the RAM");
			return -1;
		}
		l->shared_size=cfg->shared_size;
		l->shared_base=cfg->shared_base_set?cfg->shared_base:
			align_down(ram_end-l->shared_size,p->shared_alignment);
		if((l->shared_base&(p->shared_alignment-1))||l->shared_base<l->ram_base||
			l->shared_base+l->shared_size>ram_end){
			vm_error(err,errsize,"memory.shared-base is not inside RAM");
			return -1;
		}
	}
	if(cfg->shared_base_set&&!l->shared_size){
		vm_error(err,errsize,"memory.shared-base is not available for this model");
		return -1;
	}
	err[0]=0;
	if(!strcmp(cfg->format,"image")){
		if(image_metadata(cfg->kernel,&image_file_size,&text_offset,&kernel_image_size,
			&(uint64_t){0},p->page_size,err,errsize))return -1;
	}else{
		if(file_size(cfg->kernel,&image_file_size,err,errsize))return -1;
		if(cfg->kernel_address_set&&(cfg->kernel_address&3)){
			vm_error(err,errsize,"raw kernel address is not 4-byte aligned");
			return -1;
		}
	}
	if(!strcmp(cfg->format,"image")){
		if(cfg->kernel_address_set){
			image_start=cfg->kernel_address;
			if((image_start-text_offset)&(p->image_alignment-1)){
				vm_error(err,errsize,"kernel address is not image aligned");
				return -1;
			}
		}else{
			image_start=align_up(l->ram_base,p->image_alignment)+text_offset;
		}
		l->image_size=kernel_image_size>image_file_size?kernel_image_size:image_file_size;
		l->entry=image_start;
	}else{
		image_start=cfg->kernel_address_set?cfg->kernel_address:l->ram_base;
		l->image_size=image_file_size;
		l->entry=image_start;
	}
	if(cfg->entry_set){
		if(cfg->entry<image_start||cfg->entry>=image_start+l->image_size||(cfg->entry&3)){
			vm_error(err,errsize,"boot.entry is outside the loaded image");
			return -1;
		}
		l->entry=cfg->entry;
	}
	image_end=image_start+l->image_size;
	if(image_start<l->ram_base||image_end>ram_end||
		overlap(image_start,l->image_size,l->shared_base,l->shared_size)){
		vm_error(err,errsize,"kernel image does not fit private RAM");
		return -1;
	}
	l->image_address=image_start;
	l->dtb_size=p->dtb_capacity;
	if(strcmp(cfg->dtb,"generate")){
		uint64_t size;
		if(file_size(cfg->dtb,&size,err,errsize))return -1;
		if(size>p->dtb_capacity){
			vm_error(err,errsize,"external DTB exceeds the platform capacity");
			return -1;
		}
		l->dtb_size=size;
	}
	if(p->gunyah_config&&!cfg->dtb_address_set){
		uint64_t offset=p->gunyah_dt_reserve;
		if(offset<p->image_alignment||offset&(p->image_alignment-1)||
			offset>ram_end-l->ram_base||l->dtb_size>ram_end-l->ram_base-offset){
			vm_error(err,errsize,"the provider DTB reservation is invalid");
			return -1;
		}
		dtb_start=l->ram_base+offset;
		dtb_end=dtb_start+l->dtb_size;
	}else if(cfg->dtb_address_set){
		dtb_start=cfg->dtb_address;
		if((dtb_start&(p->image_alignment-1))||dtb_start<l->ram_base||
			dtb_start+l->dtb_size>ram_end){
			vm_error(err,errsize,"boot.dtb-address is not a private aligned gap");
			return -1;
		}
		dtb_end=dtb_start+l->dtb_size;
	}else{
		uint64_t limit=l->ram_base+512*1024*1024;
		if(limit>ram_end)limit=ram_end;
		dtb_end=align_down(limit,p->image_alignment);
		dtb_start=align_down(dtb_end-l->dtb_size,p->image_alignment);
		if(dtb_start<l->ram_base){
			vm_error(err,errsize,"no room below 512MiB for a DTB");
			return -1;
		}
	}
	if(overlap(dtb_start,l->dtb_size,image_start,l->image_size)||
		overlap(dtb_start,l->dtb_size,l->shared_base,l->shared_size)){
		vm_error(err,errsize,"DTB overlaps another private reservation");
		return -1;
	}
	l->dtb_address=dtb_start;
	if(cfg->initrd_set){
		uint64_t size;
		if(file_size(cfg->initrd,&size,err,errsize))return -1;
		l->initrd_size=align_up(size,p->page_size);
		if(cfg->initrd_address_set){
			initrd_start=cfg->initrd_address;
			if((initrd_start&(p->page_size-1))||initrd_start<l->ram_base||
				initrd_start+l->initrd_size>ram_end){
				vm_error(err,errsize,"boot.initrd-address is not page aligned RAM");
				return -1;
			}
		}else{
			initrd_start=align_down(dtb_start-l->initrd_size,p->page_size);
			if(initrd_start<l->ram_base){
				vm_error(err,errsize,"no room for the initrd");
				return -1;
			}
		}
		if(overlap(initrd_start,l->initrd_size,image_start,l->image_size)||
			overlap(initrd_start,l->initrd_size,dtb_start,l->dtb_size)||
			overlap(initrd_start,l->initrd_size,l->shared_base,l->shared_size)){
			vm_error(err,errsize,"initrd overlaps another reservation");
			return -1;
		}
		l->initrd_address=initrd_start;
	}
	for(unsigned i=0;i<cfg->n_devices;i++){
		const vm_device*d=&cfg->devices[i];
		uint64_t mmio,irq;
		if(!device_supported(p,d->type)){
			vm_error(err,errsize,"device '%s' type is not supported",d->id);
			return -1;
		}
		if(d->mmio_set){
			mmio=d->mmio;
			if(mmio&(p->mmio_alignment-1)||mmio<p->mmio_base||
				mmio+p->page_size>p->mmio_base+p->mmio_size){
				vm_error(err,errsize,"device '%s' MMIO is outside the aperture",d->id);
				return -1;
			}
		}else{
			unsigned slot=0;
			for(;;slot++){
				mmio=p->mmio_base+slot*p->page_size;
				if(mmio+p->page_size>p->mmio_base+p->mmio_size){
					vm_error(err,errsize,"device aperture is exhausted");
					return -1;
				}
				bool used=overlap(mmio,p->page_size,p->dist_base,p->dist_size)||
					overlap(mmio,p->page_size,p->redist_base,p->redist_size);
				for(unsigned j=0;j<n_mmio&&!used;j++)
					used=overlap(mmio,p->page_size,seen_mmio[j],p->page_size);
				if(!used)break;
			}
		}
		for(unsigned j=0;j<n_mmio;j++)
			if(overlap(mmio,p->page_size,seen_mmio[j],p->page_size)||
				overlap(mmio,p->page_size,p->dist_base,p->dist_size)||
				overlap(mmio,p->page_size,p->redist_base,p->redist_size)){
				vm_error(err,errsize,"device '%s' MMIO overlaps",d->id);
				return -1;
			}
		if(overlap(mmio,p->page_size,l->ram_base,l->ram_size)){
			vm_error(err,errsize,"device '%s' MMIO overlaps RAM",d->id);
			return -1;
		}
		seen_mmio[n_mmio++]=mmio;
		l->device_mmio[i]=mmio;
		if(d->irq_set){
			irq=d->irq;
			if(irq<p->spi_first||irq>=p->spi_first+p->spi_count){
				vm_error(err,errsize,"device '%s' IRQ is outside the SPI range",d->id);
				return -1;
			}
			for(unsigned j=0;j<n_irq;j++)
				if(seen_irq[j]==irq){
					vm_error(err,errsize,"device '%s' IRQ is shared",d->id);
					return -1;
				}
		}else{
			irq=p->spi_first;
			for(;;irq++){
				if(irq>=p->spi_first+p->spi_count){
					vm_error(err,errsize,"SPI range is exhausted");
					return -1;
				}
				unsigned j;
				for(j=0;j<n_irq;j++)if(seen_irq[j]==irq)break;
				if(j==n_irq)break;
			}
		}
		seen_irq[n_irq++]=irq;
		l->device_irq[i]=irq;
	}
	return 0;
}
