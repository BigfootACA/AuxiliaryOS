/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Process and system information virtual filesystem.
 */

#include"procfs-private.h"
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/mm/memory.h>
#if defined(__aarch64__)
#include<cpu-identity.h>
#endif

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
	data=kvmalloc(capacity);
	if(unlikely(!data))RET(ENOMEM);
	if(b->len)memcpy(data,b->data,b->len);
	data[b->len]=0;
	kvfree(b->data);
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
	uint64_t namespace_id,filesystem_mount_record**out,size_t*count
){
	filesystem_mount_record*records=NULL;
	size_t initial,written,total;
	int r;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		CHKRET(filesystem_mount_namespace_snapshot(
			namespace_id,NULL,0,&written,&initial
		));
		if(unlikely(initial>SIZE_MAX/sizeof(*records)))RET(EOVERFLOW);
		if(initial){
			records=kvzalloc(initial*sizeof(*records));
			if(unlikely(!records))RET(ENOMEM);
		}
		r=filesystem_mount_namespace_snapshot(
			namespace_id,records,initial,&written,&total
		);
		if(unlikely(r!=0)){
			kvfree(records);
			RET(r);
		}
		if(total<=initial){
			*out=records,*count=written;
			return 0;
		}
		kvfree(records),records=NULL;
	}
	RET(EAGAIN);
}

int build_mounts(text_buffer*b,bool mountinfo){
	filesystem_mount_record*records=NULL;
	size_t count=0;
	int r=mount_records_get(filesystem_mount_namespace_current(),&records,&count);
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
	kvfree(records);
	return r;
}

int build_task_mounts(text_buffer*b,bool mountinfo,task*t){
	filesystem_mount_record*records=NULL;
	size_t count=0;
	uint64_t namespace_id;
	int r;
	if(!t)RET(ESRCH);
	CHKRET(filesystem_mount_namespace_of_task(
		task_get_pid(t),task_start_ns(t),&namespace_id
	));
	if(namespace_id!=filesystem_mount_namespace_current()){
		task*reader=task_current();
		if(!reader||!filesystem_mount_namespace_may_read(
			t,reader->euid,task_capable(reader,NS_CAP_SYS_PTRACE)))RET(EACCES);
	}
	r=mount_records_get(namespace_id,&records,&count);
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
	kvfree(records);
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

static int meminfo_line(text_buffer*b,const char*name,uint64_t value){
	return text_printf(b,"%-16s%8llu kB\n",name,(unsigned long long)value);
}

int build_meminfo(text_buffer*b){
	system_memory memory;
	system_memory_snapshot(&memory);
	uint64_t total=memory.total_bytes/1024;
	uint64_t free=memory.free_bytes/1024;
	uint64_t available=(memory.have_available?memory.available_bytes:0)/1024;
	uint64_t buffers=(memory.have_buffers?memory.buffers_bytes:0)/1024;
	uint64_t cached=(memory.have_cached?memory.cached_bytes:0)/1024;
	uint64_t slab=(memory.have_slab?memory.slab_bytes:0)/1024;
	uint64_t swap_total=(memory.have_swap?memory.swap_total_bytes:0)/1024;
	uint64_t swap_free=(memory.have_swap?memory.swap_free_bytes:0)/1024;
	CHKRET(meminfo_line(b,"MemTotal:",total));
	CHKRET(meminfo_line(b,"MemFree:",free));
	CHKRET(meminfo_line(b,"MemAvailable:",available));
	CHKRET(meminfo_line(b,"Buffers:",buffers));
	CHKRET(meminfo_line(b,"Cached:",cached));
	CHKRET(meminfo_line(b,"SwapCached:",0));
	CHKRET(meminfo_line(b,"Active:",0));
	CHKRET(meminfo_line(b,"Inactive:",0));
	CHKRET(meminfo_line(b,"Active(anon):",0));
	CHKRET(meminfo_line(b,"Inactive(anon):",0));
	CHKRET(meminfo_line(b,"Active(file):",0));
	CHKRET(meminfo_line(b,"Inactive(file):",0));
	CHKRET(meminfo_line(b,"Unevictable:",0));
	CHKRET(meminfo_line(b,"Mlocked:",0));
	CHKRET(meminfo_line(b,"SwapTotal:",swap_total));
	CHKRET(meminfo_line(b,"SwapFree:",swap_free));
	CHKRET(meminfo_line(b,"Dirty:",0));
	CHKRET(meminfo_line(b,"Writeback:",0));
	CHKRET(meminfo_line(b,"AnonPages:",0));
	CHKRET(meminfo_line(b,"Mapped:",0));
	CHKRET(meminfo_line(b,"Shmem:",0));
	CHKRET(meminfo_line(b,"KReclaimable:",0));
	CHKRET(meminfo_line(b,"Slab:",slab));
	CHKRET(meminfo_line(b,"SReclaimable:",0));
	CHKRET(meminfo_line(b,"SUnreclaim:",slab));
	CHKRET(meminfo_line(b,"KernelStack:",0));
	CHKRET(meminfo_line(b,"PageTables:",0));
	CHKRET(meminfo_line(b,"SecPageTables:",0));
	CHKRET(meminfo_line(b,"NFS_Unstable:",0));
	CHKRET(meminfo_line(b,"Bounce:",0));
	CHKRET(meminfo_line(b,"WritebackTmp:",0));
	CHKRET(meminfo_line(b,"CommitLimit:",0));
	CHKRET(meminfo_line(b,"Committed_AS:",0));
	CHKRET(meminfo_line(b,"VmallocTotal:",0));
	CHKRET(meminfo_line(b,"VmallocUsed:",0));
	CHKRET(meminfo_line(b,"VmallocChunk:",0));
	CHKRET(meminfo_line(b,"Percpu:",0));
#ifdef CONFIG_MEMORY_FAILURE
	CHKRET(meminfo_line(b,"HardwareCorrupted:",0));
#endif
#ifdef CONFIG_TRANSPARENT_HUGEPAGE
	CHKRET(meminfo_line(b,"AnonHugePages:",0));
	CHKRET(meminfo_line(b,"ShmemHugePages:",0));
	CHKRET(meminfo_line(b,"ShmemPmdMapped:",0));
	CHKRET(meminfo_line(b,"FileHugePages:",0));
	CHKRET(meminfo_line(b,"FilePmdMapped:",0));
#endif
#ifdef CONFIG_HUGETLB_PAGE
	CHKRET(text_printf(b,"HugePages_Total: %7u\nHugePages_Free:  %7u\n"
		"HugePages_Rsvd:  %7u\nHugePages_Surp:  %7u\n",0U,0U,0U,0U));
	CHKRET(meminfo_line(b,"Hugepagesize:",0));
	CHKRET(meminfo_line(b,"Hugetlb:",0));
#endif
#ifdef CONFIG_X86
	CHKRET(meminfo_line(b,"DirectMap4k:",0));
	CHKRET(meminfo_line(b,"DirectMap2M:",0));
	CHKRET(meminfo_line(b,"DirectMap1G:",0));
#endif
	CHKRET(meminfo_line(b,"Balloon:",0));
	CHKRET(meminfo_line(b,"GPUActive:",0));
	CHKRET(meminfo_line(b,"GPUReclaim:",0));
	return 0;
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
		records=kvmalloc(initial*sizeof(*records));
		if(!records)RET(ENOMEM);
		r=blk_registry_snapshot(records,initial,&written,&total);
		if(!r&&total>initial){
			kvfree(records),records=NULL;
			continue;
		}
		if(r){
			kvfree(records);
			return r;
		}
		for(size_t i=0;i<written;i++){
			gendisk*disk;
			blk_stat_summary stats;
			/* Linux omits empty partition devices from diskstats while
			 * retaining the whole-disk row. */
			if((records[i].parent_id||records[i].partition.number)&&
				!records[i].capacity)continue;
			disk=blk_disk_get_by_id(records[i].id);
			if(!disk)continue;
			blk_disk_stats_get(disk,&stats);
			r=text_printf(b,
				"%4u %7u %s %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",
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
		kvfree(records);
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
		CHKRET(text_printf(b,"BogoMIPS\t: %llu.%02llu\nFeatures\t: ",
			(unsigned long long)(rows[i].bogomips_x100/100U),
			(unsigned long long)(rows[i].bogomips_x100%100U)));
		for(size_t f=0;f<rows[i].nfeatures;f++){
			if(f)CHKRET(text_puts(b," "));
			CHKRET(text_puts(b,rows[i].features[f]));
		}
		#if defined(__aarch64__)
			arm_cpu_identity identity;
			if(arm_cpu_identity_get(rows[i].cpu,&identity)){
				uint64_t midr=identity.midr;
				CHKRET(text_printf(b,
					"CPU implementer\t: 0x%02llx\nCPU architecture: 8\n"
					"CPU variant\t: 0x%llx\nCPU part\t: 0x%03llx\nCPU revision\t: %llu\n",
					(unsigned long long)((midr>>24)&0xffU),
					(unsigned long long)((midr>>20)&0xfU),
					(unsigned long long)((midr>>4)&0xfffU),
					(unsigned long long)(midr&0xfU)));
			}
		#endif
		CHKRET(text_puts(b,"\n"));
		#else
		CHKRET(text_puts(b,"\n"));
		#endif
	}
	free(rows);
	return 0;
}
