/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "klog-persist"
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/types.h>
#include<time.h>
#include<config.h>
#include<generated/build-info.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/panic.h>
#include<kernel/core/reboot.h>
#include<kernel/fs/block-volume.h>
#include<kernel/fs/fat.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/storage/block-partition.h>
#include<kernel/storage/block-registry.h>
#include<kernel/task/workqueue.h>
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#endif
#include<kernel/time/rtc.h>
#include<kernel/time/timer.h>
#include "persist-private.h"

#define KLOG_PARTITION "logfs"
#define KLOG_PREFIX "klog-"
#define KLOG_SUFFIX ".log"
#define KLOG_SEQUENCE_DIGITS 10U
#define KLOG_FILENAME_LENGTH (sizeof(KLOG_PREFIX)-1U+KLOG_SEQUENCE_DIGITS+sizeof(KLOG_SUFFIX)-1U)
#define KLOG_DEFAULT_QUOTA (16ULL*1024ULL*1024ULL)
#define KLOG_MAX_QUOTA (1ULL<<30)
#define KLOG_DEFAULT_KEEP 8U
#define KLOG_MAX_KEEP 4096U
#define KLOG_BATCH_BYTES 8192U
#define KLOG_MAX_PERIODIC_RECORDS 128U
#define KLOG_DIR_MAX (FILE_PATH_MAX-KLOG_FILENAME_LENGTH-2U)
#define KLOG_HEADER_MAX (CMDLINE_VALUE_MAX+1024U)
#define KLOG_LINE_BYTES (LOG_LINE_MAX+1024U)

typedef struct klog_file_entry{
	uint64_t sequence;
	size_t size;
	char name[KLOG_FILENAME_LENGTH+1U];
	uint8_t short_name[11];
}klog_file_entry;

static bool klog_short_name_valid(uint64_t sequence,const uint8_t name[11]){
	unsigned tilde=0,index,digits=0;
	uint64_t divisor=1000000000ULL;
	for(index=0;index<8;index++)if(name[index]=='~'){tilde=index;break;}
	if(!tilde||tilde>6)return false;
	for(index=0;index<tilde;index++){
		uint8_t expected;
		if(index<5)expected=(uint8_t)"KLOG-"[index];
		else expected=(uint8_t)('0'+(sequence/divisor)%10U);
		if(index>=5)divisor/=10U;
		if(name[index]!=expected)return false;
	}
	for(index=tilde+1;index<8&&name[index]>='0'&&name[index]<='9';index++)digits++;
	if(!digits||index!=8||digits!=7U-tilde)return false;
	return !memcmp(name+8,"LOG",3);
}

typedef struct klog_persist_state{
	bool initialized;
	bool probe_ready;
	bool requested;
	bool enabled;
	bool fatal;
	bool stopping;
	bool missing_logged;
	uint64_t quota;
	unsigned keep;
	char command[CMDLINE_VALUE_MAX];
	char directory[FILE_PATH_MAX];
	file*root;
	file*directory_file;
	file*log_file;
	char filename[FILE_PATH_MAX];
	char file_name[FILE_NAME_MAX];
	uint8_t file_short_name[11];
	uint64_t cursor;
	uint64_t sequence;
	uint64_t disk_id;
	uint64_t parent_id;
	uint64_t quota_base;
	uint64_t file_bytes;
	uint64_t written_bytes;
	uint64_t dropped_records;
	uint64_t dropped_reported;
	int last_error;
	workqueue*queue;
	work_struct probe_work;
	delayed_work probe_retry;
	delayed_work work;
	work_struct detach_work;
}klog_persist_state;

static klog_persist_state klog={
	.quota=KLOG_DEFAULT_QUOTA,
	.keep=KLOG_DEFAULT_KEEP,
};
static mutex klog_persist_lock=mutex_initiator("klog-persist");
/* Serializes the observer's check and enqueue with stopping and bind changes. */
static spinlock klog_queue_lock=spinlock_initiator;
static unsigned klog_detaching;
static char klog_command[CMDLINE_VALUE_MAX];

static volatile bool klog_panic_stopping;
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
static void(*klog_test_worker_hook)(void*);
static void*klog_test_worker_data;
#endif

static bool klog_stopping(void){
	return __atomic_load_n(&klog.stopping,__ATOMIC_ACQUIRE);
}

static bool klog_panicking(void){
	return __atomic_load_n(&klog_panic_stopping,__ATOMIC_ACQUIRE)||kern_panic_in_progress();
}

static void klog_panic_notify(void*data,unsigned event){
	(void)data;
	if(event&KERN_PANIC_EVENT_PANICKED)
		__atomic_store_n(&klog_panic_stopping,true,__ATOMIC_RELEASE);
}

static void klog_block_changed(uint64_t generation,uint64_t id,blk_registry_event event){
	(void)generation;
	if(klog_stopping()||klog_panicking())return;
	uintn_t flags=spinlock_lock_irqsave(&klog_queue_lock);
	if(klog.probe_ready&&!klog_stopping()){
		if(event==BLK_DISK_ADDED)
			(void)queue_work(klog.queue,&klog.probe_work);
		else if((event==BLK_DISK_REMOVING||event==BLK_DISK_REMOVED||
			event==BLK_DISK_MEDIA_CHANGED)&&id&&(id==klog.disk_id||id==klog.parent_id))
			(void)queue_work(klog.queue,&klog.detach_work);
	}
	spinlock_unlock_irqrestore(&klog_queue_lock,flags);
}
REGISTER_BLOCK_OBSERVER(klog_persist,klog_block_changed);

static void klog_schedule_flush_locked(unsigned delay){
	uintn_t flags=spinlock_lock_irqsave(&klog_queue_lock);
	if(!klog_stopping())(void)queue_delayed_work(klog.queue,&klog.work,delay);
	spinlock_unlock_irqrestore(&klog_queue_lock,flags);
}

REGISTER_CMDLINE(klog_persist){
	.key="klog_persist=",
	.type=cmd_cb_str,
	.target.ptr=klog_command,
	.val_len=sizeof(klog_command),
};

static bool klog_name_parse(const char*name,uint64_t*sequence){
	uint64_t value=0;
	if(!name||strlen(name)!=KLOG_FILENAME_LENGTH||
		memcmp(name,KLOG_PREFIX,sizeof(KLOG_PREFIX)-1U)!=0||
		memcmp(name+sizeof(KLOG_PREFIX)-1U+KLOG_SEQUENCE_DIGITS,
			KLOG_SUFFIX,sizeof(KLOG_SUFFIX)-1U)!=0)
		return false;
	for(size_t i=0;i<KLOG_SEQUENCE_DIGITS;i++){
		unsigned digit=(unsigned char)name[sizeof(KLOG_PREFIX)-1U+i]-'0';
		if(digit>9U)return false;
		if(value>(UINT64_MAX-digit)/10U)return false;
		value=value*10U+digit;
	}
	if(sequence)*sequence=value;
	return true;
}

static int klog_parse_uint(const char*text,uint64_t*value,uint64_t maximum){
	char*end=NULL;
	uint64_t result;
	if(!text||!*text)return EINVAL;
	errno=0;
	result=strtoull(text,&end,10);
	if(errno||end==text||*end||result>maximum||!result)return EINVAL;
	*value=result;
	return 0;
}

static int klog_parse_size(const char*text,uint64_t*value){
	char number[32];
	size_t length=strlen(text),digits=length;
	uint64_t multiplier=1,result;
	if(!length||length>=sizeof(number))return EINVAL;
	if(text[length-1]=='K'||text[length-1]=='k')multiplier=1024,digits--;
	else if(text[length-1]=='M'||text[length-1]=='m')multiplier=1024ULL*1024ULL,digits--;
	else if(text[length-1]=='G'||text[length-1]=='g')multiplier=1024ULL*1024ULL*1024ULL,digits--;
	if(!digits||digits>=sizeof(number))return EINVAL;
	memcpy(number,text,digits),number[digits]=0;
	if(klog_parse_uint(number,&result,UINT64_MAX/multiplier))return EINVAL;
	result*=multiplier;
	if(result>KLOG_MAX_QUOTA)return EINVAL;
	*value=result;
	return 0;
}

static bool klog_valid_directory(const char*path){
	const char*start;
	if(!path||path[0]!='/'||strlen(path)>KLOG_DIR_MAX)return false;
	if(path[1]==0)return true;
	if(strstr(path,".."))return false;
	start=path+1U;
	for(;;){
		const char*end=strchr(start,'/');
		size_t length=end?(size_t)(end-start):strlen(start);
		if(!length||length>=FILE_NAME_MAX)return false;
		if(length==1U&&start[0]=='.')return false;
		if(!end)break;
		start=end+1U;
	}
	return true;
}

static int klog_parse_command(void){
	char*value=NULL;
	uint64_t quota=KLOG_DEFAULT_QUOTA,keep=KLOG_DEFAULT_KEEP;
	bool have_quota=false,have_keep=false,have_dir=false;
	char*cursor,*comma;
	int r=0;
	if(!klog_command[0])return 0;
	if(!(value=malloc(CMDLINE_VALUE_MAX)))return ENOMEM;
	strlcpy(value,klog_command,CMDLINE_VALUE_MAX);
	cursor=value;
	comma=strchr(cursor,',');
	if(comma){
		*comma=0;
		if(!comma[1]){r=EINVAL;goto out;}
	}
	if(strcmp(cursor,"logfs")){r=EINVAL;goto out;}
	cursor=comma?comma+1U:NULL;
	while(cursor){
		comma=strchr(cursor,',');
		if(comma){
			*comma=0;
			if(!comma[1]){r=EINVAL;goto out;}
		}
		if(!*cursor){r=EINVAL;goto out;}
		if(!strncmp(cursor,"quota=",6U)){
			if(have_quota||klog_parse_size(cursor+6U,&quota)){r=EINVAL;goto out;}
			have_quota=true;
		}else if(!strncmp(cursor,"keep=",5U)){
			if(have_keep||klog_parse_uint(cursor+5U,&keep,KLOG_MAX_KEEP)){r=EINVAL;goto out;}
			have_keep=true;
		}else if(!strncmp(cursor,"dir=",4U)){
			if(have_dir||!klog_valid_directory(cursor+4U)){r=EINVAL;goto out;}
			strlcpy(klog.directory,cursor+4U,sizeof(klog.directory));
			have_dir=true;
		}else{r=EINVAL;goto out;}
		cursor=comma?comma+1U:NULL;
	}
	klog.quota=quota,klog.keep=(unsigned)keep,klog.requested=true;
	out:
	free(value);
	return r;
}

static int klog_snapshot(klog_file_entry**entries,size_t*count,size_t*total_bytes){
	klog_file_entry*list=NULL;
	size_t capacity=0,used=0,total=0;
	char name[FILE_NAME_MAX];
	int r=0;
	for(size_t index=0;;index++){
		uint64_t sequence;
		size_t size;
		file*fo=NULL;
		r=file_readdir(klog.directory_file,index,name,sizeof(name));
		if(r==ENOENT){r=0;break;}
		if(r)break;
		if(!klog_name_parse(name,&sequence))continue;
		if(used==capacity){
			if(capacity>SIZE_MAX/sizeof(*list)/2U){
				r=EOVERFLOW;
				break;
			}
			size_t next=capacity?capacity*2U:16U;
			klog_file_entry*grown=realloc(list,next*sizeof(*grown));
			if(!grown){r=ENOMEM;break;}
			list=grown,capacity=next;
		}
		r=file_open(klog.directory_file,&fo,name,FILE_READ|FILE_NOFOLLOW);
		if(r)break;
		if(fo->type!=FILE_NORMAL){
			file_unref(fo);
			continue;
		}
		if(fat_file_get_short_name(fo,list[used].short_name)!=0||
			!klog_short_name_valid(sequence,list[used].short_name)){
			file_unref(fo);
			continue;
		}
		r=file_get_size(fo,&size);
		file_unref(fo);
		if(r||size>SIZE_MAX-total){if(!r)r=EOVERFLOW;break;}
		list[used].sequence=sequence,list[used].size=size;
		strlcpy(list[used].name,name,sizeof(list[used].name));
		used++,total+=size;
	}
	if(r){free(list);return r;}
	for(size_t i=1;i<used;i++){
		klog_file_entry entry=list[i];
		size_t j=i;
		while(j&&list[j-1].sequence>entry.sequence)list[j]=list[j-1],j--;
		list[j]=entry;
	}
	*entries=list,*count=used,*total_bytes=total;
	return 0;
}

static int klog_remove_oldest(klog_file_entry*entries,size_t*count,size_t*total){
	file*fo=NULL;
	int r=file_open(klog.directory_file,&fo,entries[0].name,FILE_READ|FILE_NOFOLLOW);
	if(r)return r;
	if(fo->type!=FILE_NORMAL){file_unref(fo);return EINVAL;}
	uint8_t short_name[11];
	if(fat_file_get_short_name(fo,short_name)!=0||
		memcmp(short_name,entries[0].short_name,11)){
		file_unref(fo);
		return ESTALE;
	}
	r=file_remove(fo);
	file_unref(fo);
	if(r)return r;
	*total-=entries[0].size;
	memmove(entries,entries+1U,(*count-1U)*sizeof(*entries));
	(*count)--;
	return 0;
}

static int klog_write_exact_locked(const void*data,size_t length){
	size_t written=0;
	int r;
	if(!length)return 0;
	r=file_write(klog.log_file,data,length,&written);
	if(r)return r;
	if(written!=length)return EIO;
	klog.file_bytes+=written,klog.written_bytes+=written;
	return 0;
}

static int klog_sync_locked(void){
	/* An fsync on vfat syncs the whole volume, including the directory. */
	return file_sync(klog.log_file);
}

static void klog_boot_time(char*text,size_t size){
	timespec now={0},elapsed;
	/* CLOCK_REALTIME can stay anchored to zero if first read before RTC probe. */
	strlcpy(text,"unknown",size);
	if(rtc_read_time(&now)!=0||!timer_read_timespec(&elapsed))return;
	if(now.tv_nsec<0||now.tv_nsec>=1000000000)return;
	if(now.tv_sec<elapsed.tv_sec)return;
	now.tv_sec-=elapsed.tv_sec;
	now.tv_nsec-=elapsed.tv_nsec;
	if(now.tv_nsec<0){
		now.tv_sec--;
		now.tv_nsec+=1000000000;
	}
	if(now.tv_sec>0)snprintf(text,size,"%lld.%09ld",(long long)now.tv_sec,(long)now.tv_nsec);
}

static int klog_create_file_locked(void){
	klog_file_entry*entries=NULL;
	char*header=NULL;
	size_t count=0,total=0;
	uint64_t next_sequence=1;
	char name[FILE_NAME_MAX];
	char boot_time[32];
	int r=0,length;
	if(!(header=malloc(KLOG_HEADER_MAX)))return ENOMEM;
	if((r=klog_snapshot(&entries,&count,&total))!=0)goto out;
	if(count)next_sequence=entries[count-1U].sequence+1U;
	if(next_sequence>9999999999ULL){r=EOVERFLOW;goto out;}
	klog_boot_time(boot_time,sizeof(boot_time));
	length=snprintf(header,KLOG_HEADER_MAX,
		"# kernel=%s git_tip=%s boot_time=%s cmdline=%s\n",
		CONFIG_VERSION,CONFIG_GIT_TIP,boot_time,klog.command);
	if(length<0||(size_t)length>=KLOG_HEADER_MAX){r=EOVERFLOW;goto out;}
	if((size_t)length>klog.quota){r=ENOSPC;goto out;}
	for(;;){
		if(count<klog.keep&&total<=klog.quota&&
			(size_t)length<=klog.quota-total)
			break;
		if(!count){r=ENOSPC;goto out;}
		if((r=klog_remove_oldest(entries,&count,&total))!=0)goto out;
	}
	snprintf(name,sizeof(name),KLOG_PREFIX"%010llu"KLOG_SUFFIX,
		(unsigned long long)next_sequence);
	r=file_open_mode(klog.directory_file,&klog.log_file,name,
		FILE_WRITE|FILE_APPEND|FILE_CREATE|FILE_EXCL,0600);
	if(r)goto out;
	if(klog.log_file->type!=FILE_NORMAL){
		file_unref(klog.log_file),klog.log_file=NULL;
		r=EINVAL;
		goto out;
	}
	if((r=fat_file_get_short_name(klog.log_file,klog.file_short_name))!=0)goto out;
	strlcpy(klog.file_name,name,sizeof(klog.file_name));
	strlcpy(klog.filename,klog.directory[0]?klog.directory:"/",sizeof(klog.filename));
	if(klog.filename[strlen(klog.filename)-1U]!='/')strlcat(klog.filename,"/",sizeof(klog.filename));
	strlcat(klog.filename,name,sizeof(klog.filename));
	klog.quota_base=total,klog.file_bytes=0;
	r=klog_write_exact_locked(header,(size_t)length);
	if(!r)r=klog_sync_locked();
	out:
	free(entries);
	free(header);
	return r;
}

static int klog_reopen_file_locked(void){
	klog_file_entry*entries=NULL;
	size_t count=0,total=0,size;
	uint8_t short_name[11];
	int r;
	if(!klog.file_name[0]||!klog.directory_file)return ENOENT;
	r=file_open_mode(klog.directory_file,&klog.log_file,klog.file_name,
		FILE_WRITE|FILE_APPEND|FILE_NOFOLLOW,0);
	if(r)return r;
	if(klog.log_file->type!=FILE_NORMAL){
		file_unref(klog.log_file),klog.log_file=NULL;
		return EINVAL;
	}
	if((r=fat_file_get_short_name(klog.log_file,short_name))!=0||
		memcmp(short_name,klog.file_short_name,sizeof(short_name))){
		file_unref(klog.log_file),klog.log_file=NULL;
		return r?:ESTALE;
	}
	if((r=file_get_size(klog.log_file,&size))!=0)goto fail;
	if((r=klog_snapshot(&entries,&count,&total))!=0)goto fail;
	klog.file_bytes=size;
	klog.quota_base=total>=size?total-size:0;
	free(entries);
	return 0;
fail:
	free(entries);
	if(klog.log_file)file_unref(klog.log_file),klog.log_file=NULL;
	return r;
}

static int klog_write_batch_locked(const char*data,size_t length){
	klog_file_entry*entries=NULL;
	size_t count,total;
	uint64_t room;
	int r;
	if(__atomic_load_n(&klog_panic_stopping,__ATOMIC_ACQUIRE)||kern_panic_in_progress())return EBUSY;
	if(klog.file_bytes>klog.quota||length>klog.quota-klog.file_bytes)return ENOSPC;
	room=klog.quota-klog.file_bytes-length;
	if(klog.quota_base>room){
		if((r=klog_snapshot(&entries,&count,&total))!=0)return r;
		if(!count||total<klog.file_bytes){
			free(entries);
			return EIO;
		}
		klog.quota_base=total-klog.file_bytes;
		/* The current file is newest; never remove it to extend itself. */
		while(count>1U&&klog.quota_base>room){
			r=klog_remove_oldest(entries,&count,&total);
			if(r)break;
			klog.quota_base=total-klog.file_bytes;
		}
		free(entries);
		if(r)return r;
		if(klog.quota_base>room)return ENOSPC;
	}
	if((r=klog_write_exact_locked(data,length))!=0)return r;
	return klog_sync_locked();
}

static int klog_flush_locked(bool final){
	char*line,*batch;
	uint64_t limit;
	size_t used=0;
	int r=0;
	if(klog_panicking())return EBUSY;
	line=malloc(KLOG_LINE_BYTES),batch=malloc(KLOG_BATCH_BYTES);
	limit=log_stored_bytes();
	if(!line||!batch){
		free(line),free(batch);
		return ENOMEM;
	}
	for(unsigned records=0;klog.cursor<limit&&(final||records<KLOG_MAX_PERIODIC_RECORDS);records++){
		size_t got=0;
		uint64_t lost=0;
		r=log_read_record_sequence(
			&klog.cursor,line,KLOG_LINE_BYTES,&got,&klog.sequence,&lost
		);
		klog.dropped_records+=lost;
		if(r==EAGAIN){r=0;break;}
		if(r)break;
		if(!got)continue;
		if(used&&used+got>KLOG_BATCH_BYTES){
			r=klog_write_batch_locked(batch,used);
			if(r)break;
			used=0;
		}
		if(got>KLOG_BATCH_BYTES){
			r=klog_write_batch_locked(line,got);
			if(r)break;
			continue;
		}
		memcpy(batch+used,line,got),used+=got;
		if(used==KLOG_BATCH_BYTES){
			r=klog_write_batch_locked(batch,used);
			used=0;
			if(r)break;
		}
	}
	if(!r&&used)r=klog_write_batch_locked(batch,used);
	free(line),free(batch);
	return r;
}

static void klog_close_locked(void){
	if(klog.log_file)file_unref(klog.log_file),klog.log_file=NULL;
	if(klog.directory_file)file_unref(klog.directory_file),klog.directory_file=NULL;
	if(klog.root)file_unref(klog.root),klog.root=NULL;
	/* The private root owns the block volume's disk pin. */
	uintn_t flags=spinlock_lock_irqsave(&klog_queue_lock);
	klog.disk_id=0,klog.parent_id=0;
	spinlock_unlock_irqrestore(&klog_queue_lock,flags);
}

static int klog_open_directory_locked(fs_driver*driver,uint64_t disk_id){
	const char*path=klog.directory;
	file*current=NULL,*next=NULL;
	int r;
	if((r=file_open_block_volume_ex(
		driver,disk_id,false,FAT_MOUNT_NO_RECOVERY,&klog.root
	))!=0)return r;
	if(!path[0]){
		klog.directory_file=file_ref(klog.root);
		return 0;
	}
	current=file_ref(klog.root);
	path++;
	while(*path){
		const char*end=strchr(path,'/');
		size_t length=end?(size_t)(end-path):strlen(path);
		char component[FILE_NAME_MAX];
		if(length>=sizeof(component)){r=ENAMETOOLONG;goto fail;}
		memcpy(component,path,length),component[length]=0;
		r=file_open_private(
			current,&next,
			component,
			FILE_READ|FILE_DIR|FILE_CREATE|FILE_PRIVATE|FILE_NOFOLLOW,
			0777
		);
		if(r)goto fail;
		if(next->type!=FILE_FOLDER){r=ENOTDIR;goto fail;}
		file_unref(current),current=next,next=NULL;
		path=end?end+1U:path+length;
	}
	klog.directory_file=current;
	return 0;
fail:
	if(next)file_unref(next);
	if(current)file_unref(current);
	klog_close_locked();
	return r;
}

static void klog_fail_locked(int error){
	if(!error)error=EIO;
	klog.last_error=error,klog.fatal=true,klog.enabled=false;
	klog_close_locked();
}

static void klog_workfn(work_struct*work){
	int r=0;
	uint64_t dropped=0,total_dropped=0;
	(void)work;
	if(klog_panicking())return;
	if(mutex_lock_uninterruptible(&klog_persist_lock)!=0)return;
	if(!klog_panicking()&&klog.enabled&&!klog_stopping()){
		r=klog_flush_locked(false);
		if(r&&!(r==EBUSY&&klog_panicking())){
			klog.dropped_records++;
			klog_fail_locked(r);
		}
		if(klog.dropped_records>klog.dropped_reported){
			dropped=klog.dropped_records-klog.dropped_reported;
			total_dropped=klog.dropped_records;
			klog.dropped_reported=klog.dropped_records;
		}
		if(!r)klog_schedule_flush_locked(1000);
	}
	mutex_unlock(&klog_persist_lock);
	if(r==EBUSY&&klog_panicking())return;
	if(dropped)log_warn(
		"dropped %llu records (total %llu) while draining the log ring",
		(unsigned long long)dropped,(unsigned long long)total_dropped
	);
	if(r==ENOSPC)log_warn("logfs quota or free space exhausted; persistence stopped");
	else if(r)log_warn("disabled after write error: %s",strerror(r));
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
	void(*hook)(void*)=__atomic_load_n(&klog_test_worker_hook,__ATOMIC_ACQUIRE);
	if(hook)hook(klog_test_worker_data);
#endif
}

static int klog_find_partition(uint64_t*id,uint64_t*parent_id,size_t*matches){
	blk_disk_record*records=NULL;
	size_t written=0,total=0,count=0;
	int r=blk_registry_snapshot(NULL,0,&written,&total);
	if(r)return r;
	if(total){
		records=calloc(total,sizeof(*records));
		if(!records)return ENOMEM;
		r=blk_registry_snapshot(records,total,&written,&total);
		if(!r&&written<total)r=EAGAIN;
	}
	if(!r)for(size_t i=0;i<written;i++)if(records[i].partition.scheme==BLK_PARTITION_GPT&&
		!strcmp(records[i].part_label,KLOG_PARTITION)){
		if(!count)*id=records[i].id,*parent_id=records[i].parent_id;
		count++;
	}
	free(records);
	*matches=count;
	return r;
}

static void klog_probe_workfn(work_struct*work){
	uint64_t id=0,parent_id=0;
	size_t matches=0;
	int r;
	(void)work;
	if(mutex_lock_uninterruptible(&klog_persist_lock)!=0)return;
	if(klog_panicking()||klog.fatal||klog_stopping())goto out;
	for(unsigned attempt=0;attempt<20U;attempt++){
		r=klog_find_partition(&id,&parent_id,&matches);
		if(r!=EAGAIN)break;
	}
	if(r){
		klog_fail_locked(r);
		log_warn("cannot inspect block registry: %s",strerror(r));
		goto out;
	}
	if(matches>1U){
		klog_fail_locked(EEXIST);
		log_warn("multiple GPT partitions named logfs; persistence skipped");
		goto out;
	}
	if(klog.enabled)goto out;
	if(!matches){
		if(!klog.missing_logged){
			klog.missing_logged=true;
			log_info("GPT partition logfs not found; persistence skipped");
		}
		goto out;
	}
	/* Publish the target before open takes the lifetime pin. */
	uintn_t flags=spinlock_lock_irqsave(&klog_queue_lock);
	klog.disk_id=id,klog.parent_id=parent_id;
	spinlock_unlock_irqrestore(&klog_queue_lock,flags);
	fs_driver*driver=fs_driver_lookup("vfat");
	if(!driver)r=ENODEV;
	else r=klog_open_directory_locked(driver,id);
	if(!r)r=klog_reopen_file_locked();
	if(r==ENOENT)r=klog_create_file_locked();
	if(!r){
		klog.enabled=true;
		klog_schedule_flush_locked(0);
		log_info("logfs active: %s",klog.filename);
		}else if(r==EBUSY){
			klog_close_locked();
			if(!klog_stopping())(void)queue_delayed_work(
				klog.queue,&klog.probe_retry,100
			);
	}else{
		klog_fail_locked(r);
		log_warn("disabled: %s",strerror(r));
	}
out:
	mutex_unlock(&klog_persist_lock);
}

static void klog_probe_retry_workfn(work_struct*work){
	(void)work;
	if(!klog_panicking()&&!klog_stopping())
		(void)queue_work(klog.queue,&klog.probe_work);
}

static void klog_persist_probe(void){
	if(!klog.initialized||klog_panicking())return;
	/* Initial GPT selection follows the boot device probe passes. */
	uintn_t flags=spinlock_lock_irqsave(&klog_queue_lock);
	klog.probe_ready=true;
	spinlock_unlock_irqrestore(&klog_queue_lock,flags);
	klog_block_changed(0,0,BLK_DISK_ADDED);
}
REGISTER_PROBE_INIT(klog_persist_probe);

static int klog_detach_locked(void){
	int r=klog.last_error;
	uint64_t dropped=0,total_dropped=0;
	bool active=klog.enabled;
	assert(mutex_is_locked(&klog_persist_lock));
	if(klog_panicking())return EBUSY;
	if(active){
		r=klog_flush_locked(true);
		if(!r&&klog.dropped_records){
			char note[80];
			int len=snprintf(note,sizeof(note),"# dropped_records=%llu\n",
				(unsigned long long)klog.dropped_records);
			if(len>0&&(size_t)len<sizeof(note))r=klog_write_batch_locked(note,(size_t)len);
		}
		if(!r)r=klog_sync_locked();
		if(r==EBUSY&&klog_panicking())return r;
		if(r)klog.last_error=r,klog.dropped_records++;
		total_dropped=klog.dropped_records;
		dropped=total_dropped-klog.dropped_reported;
		klog.dropped_reported=total_dropped;
	}
	klog_close_locked();
	klog.enabled=false,klog.fatal=false;
	if(dropped)log_warn(
		"dropped %llu records (total %llu) while draining the log ring",
		(unsigned long long)dropped,(unsigned long long)total_dropped
	);
	if(active&&r==ENOSPC)log_warn("logfs quota or free space exhausted; persistence stopped");
	else if(active&&r)log_warn("final flush failed: %s",strerror(r));
	return r;
}

static void klog_detach_workfn(work_struct*work){
	(void)work;
	if(mutex_lock_uninterruptible(&klog_persist_lock)!=0)return;
	if(!klog_stopping()&&klog.disk_id)(void)klog_detach_locked();
	mutex_unlock(&klog_persist_lock);
}

int klog_persist_detach_sync(void){
	if(klog_panicking())return -EBUSY;
	uintn_t flags=spinlock_lock_irqsave(&klog_queue_lock);
	__atomic_store_n(&klog.stopping,true,__ATOMIC_RELEASE);
	klog_detaching++;
	spinlock_unlock_irqrestore(&klog_queue_lock,flags);
	/* All three workers take klog_persist_lock; drain them before taking it. */
	if(klog.initialized){
		(void)cancel_delayed_work_sync(&klog.probe_retry);
		(void)cancel_work_sync(&klog.probe_work);
		(void)cancel_work_sync(&klog.detach_work);
		(void)cancel_delayed_work(&klog.work);
		(void)cancel_work_sync(&klog.work.work);
	}
	int r=mutex_lock_uninterruptible(&klog_persist_lock);
	if(!r){
		r=klog_detach_locked();
		mutex_unlock(&klog_persist_lock);
	}
	flags=spinlock_lock_irqsave(&klog_queue_lock);
	klog_detaching--;
	spinlock_unlock_irqrestore(&klog_queue_lock,flags);
	return r?-EIO:0;
}

int klog_persist_resume(void){
	int r=mutex_lock_uninterruptible(&klog_persist_lock);
	if(r)return r;
	uintn_t flags=spinlock_lock_irqsave(&klog_queue_lock);
	if(klog_detaching||klog_panicking())r=EBUSY;
	else if(klog_stopping()){
		klog.last_error=0;
		__atomic_store_n(&klog.stopping,false,__ATOMIC_RELEASE);
		if(klog.probe_ready)(void)queue_work(klog.queue,&klog.probe_work);
	}
	spinlock_unlock_irqrestore(&klog_queue_lock,flags);
	mutex_unlock(&klog_persist_lock);
	return r;
}

static void klog_reboot_notify(kern_reboot_notify_data*data){
	(void)data;
	if(klog_panicking())return;
	(void)klog_persist_detach_sync();
	log_info("reboot notifier complete");
}

static void klog_resume_notify(kern_reboot_notify_data*data){
	if(klog_panicking()||!data||data->mode!=REBOOT_SUSPEND)return;
	if(klog_persist_resume()!=0)log_debug("suspend resume deferred");
	else log_debug("suspend resume complete");
}

static void klog_persist_init(void){
	int r;
	strlcpy(klog.command,klog_command,sizeof(klog.command));
	if((r=klog_parse_command())!=0){
		klog.last_error=r,klog.fatal=true;
		log_warn("invalid klog_persist command line: %s",strerror(r));
		return;
	}
	if(!klog.requested)return;
	klog.cursor=0;
	klog.sequence=0;
	if(!(klog.queue=alloc_ordered_workqueue("klog-persist",0))){
		klog.last_error=ENOMEM,klog.fatal=true;
		log_warn("cannot create worker: %s",strerror(ENOMEM));
		return;
	}
	if((r=kern_panic_notify_register(klog_panic_notify,NULL))!=0){
		klog.last_error=r,klog.fatal=true;
		destroy_workqueue(klog.queue),klog.queue=NULL;
		log_warn("cannot register panic guard: %s",strerror(r));
		return;
	}
	INIT_WORK(&klog.probe_work,klog_probe_workfn);
	INIT_DELAYED_WORK(&klog.probe_retry,klog_probe_retry_workfn);
	INIT_WORK(&klog.detach_work,klog_detach_workfn);
	INIT_DELAYED_WORK(&klog.work,klog_workfn);
	klog.initialized=true;
	if((r=kern_reboot_notify_register(REBOOT_PRIO_PRE,klog_reboot_notify,NULL))!=0){
		klog.last_error=r,klog.fatal=true,klog.initialized=false;
		(void)kern_panic_notify_unregister(klog_panic_notify,NULL);
		destroy_workqueue(klog.queue),klog.queue=NULL;
		log_warn("cannot register reboot flush: %s",strerror(r));
		return;
	}
	if((r=kern_reboot_notify_register(REBOOT_PRIO_POST,klog_resume_notify,NULL))!=0){
		klog.last_error=r,klog.fatal=true,klog.initialized=false;
		(void)kern_reboot_notify_unregister(REBOOT_PRIO_PRE,klog_reboot_notify,NULL);
		(void)kern_panic_notify_unregister(klog_panic_notify,NULL);
		destroy_workqueue(klog.queue),klog.queue=NULL;
		log_warn("cannot register suspend resume: %s",strerror(r));
	}
}
REGISTER_TASK_INIT(klog_persist_init);

int klog_persist_property_read(ipcbus_writer*w,unsigned id){
	bool enabled;
	char filename[FILE_PATH_MAX],directory[FILE_PATH_MAX];
	uint64_t written,dropped,quota;
	unsigned keep;
	int last_error;
	if(mutex_lock_uninterruptible(&klog_persist_lock)!=0)return EIO;
	enabled=klog.enabled;
	strlcpy(filename,klog.filename,sizeof(filename));
	strlcpy(directory,klog.directory[0]?klog.directory:"/",sizeof(directory));
	written=klog.written_bytes,dropped=klog.dropped_records,quota=klog.quota;
	keep=klog.keep,last_error=klog.last_error;
	mutex_unlock(&klog_persist_lock);
	switch(id){
		case KLOG_PROP_ENABLED:return ipcbus_write_bool(w,enabled);
		case KLOG_PROP_FILENAME:return ipcbus_write_string(w,filename);
		case KLOG_PROP_WRITTEN:return ipcbus_write_int(w,written);
		case KLOG_PROP_DROPPED:return ipcbus_write_int(w,dropped);
		case KLOG_PROP_LAST_ERROR:return ipcbus_write_int(w,last_error);
		case KLOG_PROP_QUOTA:return ipcbus_write_int(w,quota);
		case KLOG_PROP_KEEP:return ipcbus_write_int(w,keep);
		case KLOG_PROP_DIRECTORY:return ipcbus_write_string(w,directory);
		default:return ENOENT;
	}
}

#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
void klog_persist_test_suspend(void){
	kern_reboot_notify_data data={.mode=REBOOT_SUSPEND};
	klog_reboot_notify(&data);
}

void klog_persist_test_resume(void){
	kern_reboot_notify_data data={.mode=REBOOT_SUSPEND};
	klog_resume_notify(&data);
}

size_t klog_persist_test_partitions(uint64_t*id){
	uint64_t parent_id=0;
	size_t matches=0;
	return klog_find_partition(id,&parent_id,&matches)?SIZE_MAX:matches;
}

void klog_persist_test_status(klog_test_status*out){
	(void)mutex_lock_uninterruptible(&klog_persist_lock);
	out->active=klog.enabled,out->unavailable=klog.fatal;
	out->bound=klog.disk_id||klog.root;
	out->dropped=klog.dropped_records,out->error=klog.last_error;
	strlcpy(out->filename,klog.filename,sizeof(out->filename));
	mutex_unlock(&klog_persist_lock);
}

void klog_persist_test_probe(void){
	if(klog.initialized){
		(void)flush_work(&klog.probe_work);
		(void)flush_delayed_work(&klog.probe_retry);
		(void)flush_work(&klog.probe_work);
	}
}

void klog_persist_test_flush(void){
	if(klog.initialized)(void)flush_delayed_work(&klog.work);
}

void klog_persist_test_cancel_periodic(void){
	(void)cancel_delayed_work_sync(&klog.work);
}

void klog_persist_test_panic_worker(void){
	klog_workfn(NULL);
}

void klog_persist_test_worker_hook(void(*hook)(void*),void*data){
	if(hook)klog_test_worker_data=data;
	__atomic_store_n(&klog_test_worker_hook,hook,__ATOMIC_RELEASE);
}

bool klog_persist_test_stopping(void){
	return klog_stopping();
}

bool klog_persist_test_probe_pending(void){
	return work_pending(&klog.probe_work);
}

typedef struct klog_signal_case{
	completion start,done;
	bool reboot;
	int result;
}klog_signal_case;

static int klog_signal_waiter(void*context){
	klog_signal_case*test=context;
	int r=wait_for_completion_uninterruptible(&test->start);
	if(!r&&test->reboot)klog_reboot_notify(NULL);
	else if(!r){
		uint8_t data[32];
		ipcbus_writer writer;
		ipcbus_writer_init(&writer,data,sizeof(data));
		r=klog_persist_property_read(&writer,KLOG_PROP_ENABLED);
	}
	test->result=r;
	complete(&test->done);
	return 0;
}

static bool klog_signal_test(bool reboot){
	klog_signal_case test={.reboot=reboot};
	task*waiter;
	int r,early,code=-1;
	bool held,stopping;
	completion_init(&test.start,"klog-signal-start");
	completion_init(&test.done,"klog-signal-done");
	waiter=task_create_kernel_ex("klog-signal",klog_signal_waiter,&test,TASK_PRIORITY_DEFAULT,false);
	if(!waiter)return false;
	waiter->signals=signal_state_new();
	if(!waiter->signals||task_start(waiter)!=0){
		task_free(waiter);
		return false;
	}
	(void)mutex_lock_uninterruptible(&klog_persist_lock);
	r=signal_send(waiter,SIGUSR1,SI_KERNEL,0);
	complete(&test.start);
	early=wait_for_completion_timeout(&test.done,500);
	held=mutex_is_locked(&klog_persist_lock);
	if(held)mutex_unlock(&klog_persist_lock);
	if(selftest_task_join(waiter,&code)!=0||code||r)return false;
	stopping=klog_stopping();
	if(!held)return false;
	if(reboot){
		if(!stopping)return false;
		if(klog_persist_resume()!=0)return false;
	}
	else if(stopping)return false;
	return early==ETIMEDOUT&&!test.result;
}

static int klog_lock_selftest(void){
	bool property=klog_signal_test(false),reboot=klog_signal_test(true);
	log_info("klog signal property: %s; reboot: %s",property?"PASS":"FAIL",reboot?"PASS":"FAIL");
	return property&&reboot?0:EIO;
}
REGISTER_DRIVER_SELFTEST(
	klog_signal,"klog-signal","signals cannot bypass the klog mutex",klog_lock_selftest,SELFTEST_EXPLICIT
);
#endif
