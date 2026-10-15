/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"linux-private.h"
#include<kernel/core/kexec-arm64.h>

typedef struct user_source{
	mm_struct*mm;
	uintn_t address;
	int error;
}user_source;

static int read_source(void*context,size_t offset,void*buffer,size_t length){
	user_source*source=context;
	if(offset>UINTN_MAX-source->address||mm_copy_from_user(source->mm,buffer,source->address+offset,length)){
		source->error=EFAULT;
		return EFAULT;
	}
	return 0;
}

static int validate(uintn_t entry,const struct kexec_segment*segments,size_t count){
	size_t total=0,limit=kexec_plan_staging_limit();
	bool covered=false;
	if((entry&3)||entry>UINTN_MAX-4)return EADDRNOTAVAIL;
	for(size_t index=0;index<count;index++){
		const struct kexec_segment*segment=segments+index;
		uintn_t base=(uintn_t)segment->mem;
		if(segment->memsz>UINTN_MAX-base||(base|segment->memsz)%PAGE_SIZE)return EADDRNOTAVAIL;
		if(segment->bufsz>segment->memsz)return EINVAL;
		if(segment->memsz>limit-total)return EINVAL;
		total+=segment->memsz;
		if(segment->memsz>=4&&entry>=base&&entry-base<=segment->memsz-4)covered=true;
		for(size_t previous=0;previous<index;previous++){
			uintn_t before=(uintn_t)segments[previous].mem;
			if(base<before+segments[previous].memsz&&before<base+segment->memsz)return EINVAL;
		}
	}
	return covered?0:EADDRNOTAVAIL;
}

int kexec_linux_build_segments(mm_struct*mm,uintn_t entry,size_t count,uintn_t source,kexec_linux_image**out){
	struct kexec_segment segments[KEXEC_SEGMENT_MAX];
	*out=NULL;
	if(!mm||!count||count>KEXEC_SEGMENT_MAX)return EINVAL;
	int error=mm_copy_from_user(mm,segments,source,count*sizeof(*segments));
	if(error)return EFAULT;
	if((error=validate(entry,segments,count)))return error;
	kexec_linux_image*image=zalloc(sizeof(*image));
	if(!image)return ENOMEM;
	kexec_target target={.kind=KEXEC_ENTRY_ARM64_RAW,.level=KEXEC_LEVEL_EL1,.pc=entry};
	if((error=kexec_arm64_preferred_level(&target.level)))goto fail;
	image->plan=kexec_plan_create(&target);
	if(!image->plan){
		error=errno?:ENOMEM;
		goto fail;
	}
	for(size_t index=0;index<count;index++){
		const struct kexec_segment*segment=segments+index;
		if(!segment->memsz)continue;
		user_source input={.mm=mm,.address=(uintn_t)segment->buf};
		error=kexec_plan_stage_read(
			image->plan,(uintn_t)segment->mem,read_source,&input,segment->bufsz,segment->memsz,
			KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE|KEXEC_MEMORY_EXECUTE
		);
		if(error){
			if(error==EFAULT&&!input.error)error=EADDRNOTAVAIL;
			if(error==E2BIG)error=ENOMEM;
			goto fail;
		}
	}
	*out=image;
	return 0;
fail:
	kexec_linux_image_destroy(image);
	return error;
}
