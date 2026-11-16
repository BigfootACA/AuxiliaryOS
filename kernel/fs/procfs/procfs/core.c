/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Process and system information virtual filesystem.
 */

#include"procfs-private.h"
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>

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
	size_t need=0,used=0;
	CHKRET(filesystem_mount_escape(NULL,0,value,&need));
	CHKRET(text_reserve(b,need));
	CHKRET(filesystem_mount_escape(b->data+b->len,b->capacity-b->len,value,&used));
	b->len+=used;
	return 0;
}

static int append_mount_options(text_buffer*b,uint64_t flags,const char*extra){
	char token[FILE_PATH_MAX];
	size_t count=filesystem_mount_option_count(flags,extra);
	for(size_t i=0;i<count;i++){
		CHKRET(filesystem_mount_option(flags,extra,i,token,sizeof(token)));
		if(i)CHKRET(text_append(b,",",1));
		CHKRET(append_escaped(b,token));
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
		CHKRET(filesystem_mount_namespace_snapshot(
			filesystem_mount_namespace_current(),NULL,0,&written,&initial
		));
		if(unlikely(initial>SIZE_MAX/sizeof(*records)))RET(EOVERFLOW);
		if(initial){
			records=zalloc(initial*sizeof(*records));
			if(unlikely(!records))RET(ENOMEM);
		}
		r=filesystem_mount_namespace_snapshot(
			filesystem_mount_namespace_current(),records,initial,&written,&total
		);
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
				b,"%llu %llu %u:%u ",
				(unsigned long long)m->mount_id,(unsigned long long)m->parent_id,
				major(m->dev),minor(m->dev)
			);
			if(unlikely(r!=0))break;
			if((r=append_escaped(b,m->root))!=0)break;
			if((r=text_append(b," ",1))!=0)break;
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

int build_filesystems(text_buffer*b){
	system_filesystem*rows=NULL;
	system_snapshot_info info;
	int r=system_filesystems_get(&rows,&info);
	if(unlikely(r!=0))return r;
	for(size_t i=0;i<info.count;i++){
		if(rows[i].nodev)r=text_puts(b,"nodev\t");
		else r=text_puts(b,"\t");
		if(!r)r=text_printf(b,"%s\n",rows[i].name);
		if(unlikely(r!=0))break;
	}
	free(rows);
	return r;
}

int build_meminfo(text_buffer*b){
	system_memory memory;
	system_memory_snapshot(&memory);
	uint64_t total=memory.total_bytes/1024;
	uint64_t free=memory.free_bytes/1024;
	uint64_t available=(memory.have_available?memory.available_bytes:0)/1024;
	uint64_t buffers=(memory.have_buffers?memory.buffers_bytes:0)/1024;
	uint64_t cached=(memory.have_cached?memory.cached_bytes:0)/1024;
	uint64_t swap_total=(memory.have_swap?memory.swap_total_bytes:0)/1024;
	uint64_t swap_free=(memory.have_swap?memory.swap_free_bytes:0)/1024;
	uint64_t heap=(uint64_t)mm_get_heap_usage()/1024;
	return text_printf(
		b,
		"MemTotal:       %8llu kB\n"
		"MemFree:        %8llu kB\n"
		"MemAvailable:   %8llu kB\n"
		"Buffers:        %8llu kB\n"
		"Cached:         %8llu kB\n"
		"SwapTotal:      %8llu kB\n"
		"SwapFree:       %8llu kB\n"
		"KernelHeap:     %8llu kB\n",
		(unsigned long long)total,(unsigned long long)free,
		(unsigned long long)available,(unsigned long long)buffers,
		(unsigned long long)cached,(unsigned long long)swap_total,
		(unsigned long long)swap_free,(unsigned long long)heap
	);
}

int build_diskstats(text_buffer*b){
	blk_disk_record*records=NULL;
	size_t initial,written,total;
	int r;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		CHKRET(blk_registry_snapshot(NULL,0,&written,&initial));
		if(!initial)return 0;
		if(initial>SIZE_MAX/sizeof(*records))RET(EOVERFLOW);
		records=malloc(initial*sizeof(*records));
		if(!records)RET(ENOMEM);
		r=blk_registry_snapshot(records,initial,&written,&total);
		if(!r&&total>initial){
			free(records),records=NULL;
			continue;
		}
		if(r){
			free(records);
			return r;
		}
		for(size_t i=0;i<written;i++){
			gendisk*disk=blk_disk_get_by_name(records[i].name);
			blk_stat_summary stats;
			if(!disk)continue;
			blk_disk_stats_get(disk,&stats);
			r=text_printf(b,
				"%u %u %s %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",
				(unsigned)major(records[i].dev),(unsigned)minor(records[i].dev),
				records[i].name,
				(unsigned long long)stats.reads,
				(unsigned long long)stats.read_merges,
				(unsigned long long)stats.read_sectors,
				(unsigned long long)stats.read_ticks,
				(unsigned long long)stats.writes,
				(unsigned long long)stats.write_merges,
				(unsigned long long)stats.write_sectors,
				(unsigned long long)stats.write_ticks,
				(unsigned long long)stats.in_flight,
				(unsigned long long)stats.io_ticks,
				(unsigned long long)stats.total_ticks,
				(unsigned long long)stats.discards,
				(unsigned long long)stats.discard_merges,
				(unsigned long long)stats.discard_sectors,
				(unsigned long long)stats.discard_ticks,
				(unsigned long long)stats.flushes,
				(unsigned long long)stats.flush_ticks);
			blk_disk_put(disk);
			if(r)break;
		}
		free(records);
		return r;
	}
	return EAGAIN;
}

int build_cpuinfo(text_buffer*b){
	system_cpu*rows=NULL;
	system_snapshot_info info;
	CHKRET(system_cpu_topology_get(&rows,&info));
	for(size_t i=0;i<info.count;i++){
		CHKRET(text_printf(b,"processor\t: %u\n",rows[i].cpu));
		CHKRET(text_printf(b,"model name\t: %s\n",rows[i].model));
		#if defined(__aarch64__)||defined(__arm__)
		CHKRET(text_puts(b,"BogoMIPS\t: 100.00\nFeatures\t: "));
		for(size_t f=0;f<rows[i].nfeatures;f++){
			if(f)CHKRET(text_puts(b," "));
			CHKRET(text_puts(b,rows[i].features[f]));
		}
		CHKRET(text_puts(b,"\n\n"));
		#else
		CHKRET(text_puts(b,"\n"));
		#endif
	}
	free(rows);
	return 0;
}
