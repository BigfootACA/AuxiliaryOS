/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Process and system information virtual filesystem.
 */

#include"procfs-private.h"

int text_reserve(text_buffer*b,size_t extra){
	size_t want,capacity;
	char*data;
	if(unlikely(!b||extra>SIZE_MAX-b->len-1))RET(EOVERFLOW);
	want=b->len+extra+1;
	if(want<=b->capacity)return 0;
	capacity=b->capacity?:512;
	while(capacity<want){
		if(unlikely(capacity>SIZE_MAX/2)){
			capacity=want;
			break;
		}
		capacity*=2;
	}
	data=realloc(b->data,capacity);
	if(unlikely(!data))RET(ENOMEM);
	b->data=data,b->capacity=capacity;
	return 0;
}

int text_append(text_buffer*b,const void*data,size_t len){
	if(unlikely(!b||(!data&&len)))RET(EINVAL);
	CHKRET(text_reserve(b,len));
	if(len)memcpy(b->data+b->len,data,len);
	b->len+=len,b->data[b->len]=0;
	return 0;
}

int text_puts(text_buffer*b,const char*text){
	return text_append(b,text,strlen(text));
}

int text_printf(text_buffer*b,const char*fmt,...){
	va_list va;
	char*line=NULL;
	ssize_t len;
	int r;
	va_start(va,fmt);
	len=vasprintf(&line,fmt,va);
	va_end(va);
	if(unlikely(len<0||!line))RET(ENOMEM);
	r=text_append(b,line,(size_t)len);
	free(line);
	return r;
}

static int append_escaped(text_buffer*b,const char*value){
	const char*p=value?:"";
	for(;*p;p++)switch(*p){
		case ' ':CHKRET(text_puts(b,"\\040"));break;
		case '\t':CHKRET(text_puts(b,"\\011"));break;
		case '\n':CHKRET(text_puts(b,"\\012"));break;
		case '\\':CHKRET(text_puts(b,"\\134"));break;
		default:CHKRET(text_append(b,p,1));break;
	}
	return 0;
}

static int append_mount_options(text_buffer*b,uint64_t flags,const char*extra){
	CHKRET(text_puts(b,(flags&MS_RDONLY)?"ro":"rw"));
	if(flags&MS_NOSUID)CHKRET(text_puts(b,",nosuid"));
	if(flags&MS_NODEV)CHKRET(text_puts(b,",nodev"));
	if(flags&MS_NOEXEC)CHKRET(text_puts(b,",noexec"));
	if(flags&MS_SYNCHRONOUS)CHKRET(text_puts(b,",sync"));
	if(flags&MS_DIRSYNC)CHKRET(text_puts(b,",dirsync"));
	if(flags&MS_NOATIME)CHKRET(text_puts(b,",noatime"));
	if(flags&MS_NODIRATIME)CHKRET(text_puts(b,",nodiratime"));
	if(flags&MS_RELATIME)CHKRET(text_puts(b,",relatime"));
	if(flags&MS_STRICTATIME)CHKRET(text_puts(b,",strictatime"));
	if(extra&&extra[0]){
		CHKRET(text_append(b,",",1));
		CHKRET(append_escaped(b,extra));
	}
	return 0;
}

static int mount_records_get(
	filesystem_mount_record**out,size_t*count
){
	filesystem_mount_record*records=NULL;
	size_t initial,written,total;
	int r;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		CHKRET(filesystem_mount_snapshot(NULL,0,&written,&initial));
		if(unlikely(initial>SIZE_MAX/sizeof(*records)))RET(EOVERFLOW);
		if(initial){
			records=zalloc(initial*sizeof(*records));
			if(unlikely(!records))RET(ENOMEM);
		}
		r=filesystem_mount_snapshot(records,initial,&written,&total);
		if(unlikely(r!=0)){
			free(records);
			RET(r);
		}
		if(total<=initial){
			*out=records,*count=written;
			return 0;
		}
		free(records),records=NULL;
	}
	RET(EAGAIN);
}

int build_mounts(text_buffer*b,bool mountinfo){
	filesystem_mount_record*records=NULL;
	size_t count=0;
	int r=mount_records_get(&records,&count);
	if(unlikely(r!=0))return r;
	for(size_t i=0;i<count;i++){
		filesystem_mount_record*m=&records[i];
		if(mountinfo){
			r=text_printf(
				b,"%llu %llu %u:%u / ",
				(unsigned long long)m->mount_id,(unsigned long long)m->parent_id,
				major(m->dev),minor(m->dev)
			);
			if(unlikely(r!=0))break;
			if((r=append_escaped(b,m->target))!=0)break;
			if((r=text_append(b," ",1))!=0)break;
			if((r=append_mount_options(b,m->flags,NULL))!=0)break;
			if((r=text_puts(b," - "))!=0)break;
			if((r=append_escaped(b,m->type))!=0)break;
			if((r=text_append(b," ",1))!=0)break;
			if((r=append_escaped(b,m->source))!=0)break;
			if((r=text_append(b," ",1))!=0)break;
			if((r=append_mount_options(b,m->flags,m->options))!=0)break;
			if((r=text_append(b,"\n",1))!=0)break;
		}else{
			if((r=append_escaped(b,m->source))!=0)break;
			if((r=text_append(b," ",1))!=0)break;
			if((r=append_escaped(b,m->target))!=0)break;
			if((r=text_append(b," ",1))!=0)break;
			if((r=append_escaped(b,m->type))!=0)break;
			if((r=text_append(b," ",1))!=0)break;
			if((r=append_mount_options(b,m->flags,m->options))!=0)break;
			if((r=text_puts(b," 0 0\n"))!=0)break;
		}
	}
	free(records);
	return r;
}

static int driver_records_get(fs_driver***out,size_t*count){
	fs_driver**drivers=NULL;
	size_t initial,written,total;
	int r;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		CHKRET(fs_driver_snapshot(NULL,0,&written,&initial));
		if(unlikely(initial>SIZE_MAX/sizeof(*drivers)))RET(EOVERFLOW);
		if(initial){
			drivers=malloc(initial*sizeof(*drivers));
			if(unlikely(!drivers))RET(ENOMEM);
		}
		r=fs_driver_snapshot(drivers,initial,&written,&total);
		if(unlikely(r!=0)){
			free(drivers);
			RET(r);
		}
		if(total<=initial){
			*out=drivers,*count=written;
			return 0;
		}
		free(drivers),drivers=NULL;
	}
	RET(EAGAIN);
}

int build_filesystems(text_buffer*b){
	fs_driver**drivers=NULL;
	size_t count=0;
	int r=driver_records_get(&drivers,&count);
	if(unlikely(r!=0))return r;
	for(size_t i=0;i<count;i++){
		if(!drivers[i]->requires_device)
			if(unlikely((r=text_puts(b,"nodev\t"))!=0))break;
		if(unlikely((r=text_printf(b,"%s\n",drivers[i]->name))!=0))break;
	}
	free(drivers);
	return r;
}

int build_meminfo(text_buffer*b){
	uint64_t total=(uint64_t)mm_page_total_count()*PAGE_SIZE/1024;
	uint64_t free=(uint64_t)mm_page_free_count()*PAGE_SIZE/1024;
	uint64_t heap=(uint64_t)mm_get_heap_usage()/1024;
	return text_printf(
		b,
		"MemTotal:       %8llu kB\n"
		"MemFree:        %8llu kB\n"
		"MemAvailable:   %8llu kB\n"
		"Buffers:        %8u kB\n"
		"Cached:         %8u kB\n"
		"KernelHeap:     %8llu kB\n",
		(unsigned long long)total,(unsigned long long)free,
		(unsigned long long)free,0U,0U,(unsigned long long)heap
	);
}

int build_cpuinfo(text_buffer*b){
	size_t found=0;
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		if(!cpus_virt_map[i])continue;
#if defined(__aarch64__)
		CHKRET(text_printf(
			b,
			"processor\t: %zu\nmodel name\t: ARMv8 Processor rev 0\n"
			"BogoMIPS\t: 100.00\nFeatures\t: fp asimd\n\n",found++));
#elif defined(__arm__)
		CHKRET(text_printf(
			b,
			"processor\t: %zu\nmodel name\t: ARMv7 Processor rev 0\n"
			"BogoMIPS\t: 100.00\nFeatures\t: swp half thumb fastmult vfp\n\n",
			found++));
#else
		CHKRET(text_printf(b,"processor\t: %zu\n\n",found++));
#endif
	}
	return 0;
}
