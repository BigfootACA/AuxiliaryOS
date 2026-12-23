/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"toolbox.h"
#include"bugreport-file.h"
#include"mount_table.h"
#include<dropbox.h>
#include<ipcbus.h>
#include<kernel/task/syscall.h>
#include<errno.h>
#include<fcntl.h>
#include<getopt.h>
#include<limits.h>
#include<signal.h>
#include<stdarg.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/file.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<time.h>
#include<unistd.h>

#define DROPBOX_DEFAULT_LIMIT 16
#define DROPBOX_MIN_LIMIT 1
#define DROPBOX_MAX_LIMIT DROPBOX_MAX_REPORTS
#define DROPBOX_MAX_RECORDS 256
#define DROPBOX_SHARE_DIVISOR 4
#define DROPBOX_SYSTEM_RESERVED 4
#define DROPBOX_BOOT_ID_SIZE 37
#define DROPBOX_MAX_ATTEMPTS 16
#define DROPBOX_LOCK_ATTEMPTS 1000
#define DROPBOX_COPY_SIZE 65536
#define DROPBOX_MAX_REPORT_BYTES (32U*1024U*1024U)
#define DROPBOX_MAX_TOTAL_BYTES (256U*1024U*1024U)
#define DROPBOX_TMPFS_MAGIC 0x01021994
#define DROPBOX_TXN_FILE ".dropbox-transaction"
#define DROPBOX_TXN_TEMP ".dropbox-transaction.tmp"
#define DROPBOX_TXN_MAGIC "dropbox-transaction-v1"
#define DROPBOX_TXN_BUFFER_SIZE \
	(DROPBOX_MAX_RECORDS*(DROPBOX_NAME_MAX+8)+256)

static unsigned dropbox_test_total;
#ifdef CONFIG_SELFTEST
static unsigned dropbox_test_fail_unlink_after;
static unsigned dropbox_test_unlink_calls;
static bool dropbox_test_fail_rotation_sync;
static bool dropbox_test_copy_stall;
static bool dropbox_test_uid_set,dropbox_test_sequence_set;
static bool dropbox_test_batch_active;
static uint32_t dropbox_test_uid;
static uint64_t dropbox_test_sequence;
#endif

typedef struct dropbox_view{
	size_t used;
	unsigned limit;
	uint64_t kernel_sequence;
	uint64_t policy_drops;
	char boot_id[DROPBOX_BOOT_ID_SIZE];
	dropbox_record records[DROPBOX_MAX_RECORDS];
}dropbox_view;

typedef enum dropbox_admission{
	DROPBOX_ADMISSION_ERROR=-1,
	DROPBOX_ADMISSION_STORED,
	DROPBOX_ADMISSION_SEEN,
	DROPBOX_ADMISSION_DROPPED,
}dropbox_admission;

typedef struct dropbox_replay_item{
	uint64_t sequence;
	uint32_t uid;
	bool resolved;
	bool dropped;
	char name[DROPBOX_NAME_MAX];
}dropbox_replay_item;

typedef struct dropbox_transaction{
	bool committed;
	uint64_t id;
	size_t count;
	char final_name[DROPBOX_NAME_MAX];
	char stage_name[DROPBOX_NAME_MAX];
	char old_names[DROPBOX_MAX_RECORDS][DROPBOX_NAME_MAX];
}dropbox_transaction;

static char dropbox_entries_buffer[4096];
static char dropbox_replay_entries_buffer[4096];
static dropbox_replay_item dropbox_replay_items[DROPBOX_MAX_RECORDS];
static char dropbox_copy_buffer[DROPBOX_COPY_SIZE];
static char dropbox_store_line_buffer[DROPBOX_LINE_MAX];
static char dropbox_view_generated_buffer[DROPBOX_NAME_MAX];
static char dropbox_add_name_buffer[DROPBOX_NAME_MAX];
static char dropbox_add_report_buffer[DROPBOX_NAME_MAX];
static char dropbox_get_destination_buffer[DROPBOX_PATH_MAX];
static char dropbox_header_buffer[DROPBOX_LINE_MAX];
static dropbox_transaction dropbox_txn_state;
static char dropbox_txn_buffer[DROPBOX_TXN_BUFFER_SIZE];

static int dropbox_usage(void){
	return toolbox_print_help("dropbox")<0?1:0;
}

static const char*dropbox_type_name(dropbox_type type){
	switch(type){
		case DROPBOX_TYPE_BUGREPORT:return "bugreport";
		case DROPBOX_TYPE_TOMBSTONE:return "tombstone";
		case DROPBOX_TYPE_ANR:return "anr";
		default:return NULL;
	}
}

static int dropbox_parse_type(const char*name,dropbox_type*type){
	if(!name){errno=EINVAL;return -1;}
	for(dropbox_type value=0;value<DROPBOX_TYPE_COUNT;value++)
		if(!strcmp(name,dropbox_type_name(value))){
			*type=value;
			return 0;
		}
	errno=EINVAL;
	return -1;
}

static bool dropbox_name_valid(const char*name){
	if(!name||!*name||strlen(name)>=DROPBOX_NAME_MAX)return false;
	if(*name=='.'&&(name[1]==0||(name[1]=='.'&&name[2]==0)))return false;
	if(strchr(name,'/')||strchr(name,'\n'))return false;
	for(const unsigned char*at=(const unsigned char*)name;*at;at++)
		if (*at <= 0x20 || *at == 0x7f)
			return false;
	return true;
}

static bool dropbox_source_name(const char*path,char*name,size_t size){
	const char*base;
	if(!path||!*path)return false;
	base=strrchr(path,'/');
	base=base?base+1:path;
	if(!dropbox_name_valid(base))return false;
	if(strlen(base)+1>size)return false;
	memcpy(name,base,strlen(base)+1);
	return true;
}

static bool dropbox_report_name(const char*path,char*name,size_t size){
	static const char prefix[]=DROPBOX_DIRECTORY "/";
	size_t length=strlen(prefix);
	if(!strncmp(path,prefix,length)&&dropbox_name_valid(path+length)&&
	   !strchr(path+length,'/')){
		if(strlen(path+length)+1>size)return false;
		memcpy(name,path+length,strlen(path+length)+1);
		return true;
	}
	return dropbox_source_name(path,name,size);
}

static bool dropbox_tmpfs_allowed(void){
#ifdef CONFIG_SELFTEST
	const char*allow=getenv("DROPBOX_TEST_ALLOW_TMPFS");
	return allow&&!strcmp(allow,"1")&&
		!getenv("DROPBOX_TEST_ALLOW_EXT4");
#else
	return false;
#endif
}

static bool dropbox_test_ext4_allowed(void)
{
#ifdef CONFIG_SELFTEST
	const char*allow=getenv("DROPBOX_TEST_ALLOW_EXT4");
	return allow&&!strcmp(allow,"1");
#else
	return false;
#endif
}

static bool dropbox_service_tmpfs_allowed(void){
#ifdef CONFIG_SELFTEST
	const char*allow=getenv("DROPBOX_TEST_ALLOW_TMPFS");
	return allow&&!strcmp(allow,"1")&&
		!dropbox_test_ext4_allowed();
#else
	return false;
#endif
}

static int dropbox_data_mount_ready(void){
	struct toolbox_mount_info*mounts=NULL;
	size_t count=0;
	struct statfs stats;
	bool ready=false;
	if(mount_table_snapshot(&mounts,&count)<0)return -1;
	for(size_t index=0;index<count;index++)
		if(!strcmp(mounts[index].target,"/data")&&
		   !strcmp(mounts[index].filesystemtype,"ext4")&&
		   !(mounts[index].flags&MS_RDONLY)){
			ready=true;
			break;
		}
	free(mounts);
	if(!ready||statfs("/data",&stats)<0||stats.f_type!=0xef53||
	   (stats.f_flags&ST_RDONLY)){
		errno=EAGAIN;
		return -1;
	}
	return 0;
}


static bool dropbox_filename(dropbox_type*type,uint64_t*sequence,
	char*name,const char*source,const char*existing)
{
	const char*base;
	int written;
	char source_name[DROPBOX_NAME_MAX],expected_name[DROPBOX_NAME_MAX];
	if(!dropbox_type_name(*type)||!source||!*source)return false;
	if(!dropbox_source_name(source,source_name,sizeof(source_name)))return false;
	base=source_name;
	written=snprintf(expected_name,sizeof(expected_name),"%s-%016llx-%s",
		dropbox_type_name(*type),
		(unsigned long long)*sequence,base);
	if(written<0||(size_t)written>=sizeof(expected_name))return false;
	if(existing&&strcmp(existing,expected_name))return false;
	memcpy(name,expected_name,(size_t)written+1);
	return true;
}

static bool dropbox_kernel_name(const char*name,uint32_t*uid,uint64_t*sequence)
{
	const char*format;
	int pid;
	unsigned owner;
	unsigned long long instance,serial;
	char extra;
	if(!name)return false;
	format=!strncmp(name,"anr-",4)?
		"anr-%d-%u-%llu-%llx.txt%c":
		"tombstone-%d-%u-%llu-%llx.txt%c";
	if(sscanf(name,format,&pid,&owner,
		&instance,&serial,&extra)!=4||pid<=0||!serial||serial==UINT64_MAX)
		return false;
	*uid=owner;
	*sequence=serial;
	return true;
}

static int open_store(void){
	const char*const*names;
	static const char*const test_names[]={"var","log","dropbox"};
	static const char*const production_names[]={"data","auxiliaryos","dropbox"};
	const int flags=O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC;
	int parent=open("/",flags);
	names=dropbox_tmpfs_allowed()||dropbox_test_ext4_allowed()?
		test_names:production_names;
	if(!dropbox_tmpfs_allowed()&&!dropbox_test_ext4_allowed()&&
		dropbox_data_mount_ready()<0){
		if(parent>=0)close(parent);
		return -1;
	}
	for(size_t index=0;parent>=0&&index<3;index++){
		struct stat st;
		struct statfs fs;
		int child=openat(parent,names[index],flags);
		if(child<0&&errno==ENOENT){
		#ifdef CONFIG_SELFTEST
			mode_t mode=index==2?0700:0755;
			if(mkdirat(parent,names[index],mode)==0||errno==EEXIST)
				child=openat(parent,names[index],flags);
#else
			errno=EAGAIN;
#endif
		}
		int saved=errno;
		close(parent);
		if(child<0){errno=saved;return -1;}
		if(fstat(child,&st)<0||st.st_uid||st.st_gid||(st.st_mode&0022)||
		   (index==2&&(st.st_mode&07777)!=0700)||
		   (index==2&&!dropbox_tmpfs_allowed()&&
		    (fstatfs(child,&fs)<0||fs.f_type!=0xef53||
		     (fs.f_flags&ST_RDONLY)))){
			close(child);errno=EACCES;return -1;
		}
		parent=child;
	}
	return parent;
}

static bool dropbox_access_allowed(void){
	return getuid()==0&&geteuid()==0;
}

static int dropbox_require_root(void){
	if(dropbox_access_allowed())return 0;
	error_msg("dropbox requires real root");
	errno=EACCES;
	return -1;
}

static int lock_store(int store){
	int fd=openat(store,".lock",O_RDWR|O_CREAT|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW,0600);
	if(fd<0)return -1;
	struct stat st;
	if(fstat(fd,&st)<0)goto fail;
	if(!S_ISREG(st.st_mode)||st.st_uid||st.st_gid||(st.st_mode&07777)!=0600){
		errno=EACCES;
		goto fail;
	}
	for (unsigned int attempt = 0; attempt < DROPBOX_LOCK_ATTEMPTS;
		attempt++) {
		if(flock(fd,LOCK_EX|LOCK_NB)==0)return fd;
		if(errno!=EWOULDBLOCK&&errno!=EINTR)goto fail;
		usleep(10000);
	}
	errno=EBUSY;
fail:
	{
		int saved=errno;
		close(fd);
		errno=saved;
	}
	return -1;
}

static int unlock_store(int fd)
{
	int saved=0,result=0;
	if(fd<0)return 0;
	if(flock(fd,LOCK_UN)<0){saved=errno;result=-1;}
	if(close(fd)<0&&!result){saved=errno;result=-1;}
	if(result)errno=saved;
	return result;
}

static uint64_t dropbox_max_report_bytes(void){
	return DROPBOX_MAX_REPORT_BYTES;
}

static uint64_t dropbox_max_total_bytes(void){
	if (dropbox_test_total)
		return dropbox_test_total;
	return DROPBOX_MAX_TOTAL_BYTES;
}

static int dropbox_write_all(int fd,const void*data,size_t length){
	return full_write(fd,data,length)<0?-1:0;
}

static int dropbox_unlink_rotated(int store,const char*name){
#ifdef CONFIG_SELFTEST
	if(dropbox_test_fail_unlink_after&&
	   ++dropbox_test_unlink_calls==dropbox_test_fail_unlink_after){
		dropbox_test_fail_unlink_after=0;
		fprintf(stderr,"dropbox test: rotation unlink failure injected\n");
		errno=EIO;
		return -1;
	}
#endif
	return unlinkat(store,name,0);
}

static int dropbox_sync_rotation(int store){
#ifdef CONFIG_SELFTEST
	if(dropbox_test_fail_rotation_sync){
		dropbox_test_fail_rotation_sync=false;
		fprintf(stderr,"dropbox test: rotation sync failure injected\n");
		errno=EIO;
		return -1;
	}
#endif
	return fsync(store);
}



static int dropbox_read_line(char*buffer,size_t size,int fd){
	size_t used=0;
	for(;;){
		char byte;
		ssize_t length=read(fd,&byte,1);
		if(length<0&&errno==EINTR)continue;
		if(length<0)return -1;
		if(!length)break;
		if(used+1>=size){errno=EINVAL;return -1;}
		buffer[used++]=byte;
		if(byte=='\n'){
			buffer[used]=0;
			return (int)used;
		}
	}
	if(used){errno=EINVAL;return -1;}
	return 0;
}

static int dropbox_read_tombstone_metadata(int input,uint32_t*uid,
	uint64_t*sequence)
{
	char line[DROPBOX_LINE_MAX];
	bool have_uid=false,have_sequence=false;
	int result;
	if(!uid||!sequence){errno=EINVAL;return -1;}
	if(lseek(input,0,SEEK_SET)<0)return -1;
	while((result=dropbox_read_line(line,sizeof(line),input))>0){
		unsigned long long value;
		if(sscanf(line,"uid: %llu",&value)==1&&value<=UINT32_MAX){
			*uid=(uint32_t)value;
			have_uid=true;
		}
		if(sscanf(line,"sequence: %llu",&value)==1&&value&&
			value<UINT64_MAX){
			*sequence=(uint64_t)value;
			have_sequence=true;
		}
	}
	if(result<0)return -1;
	if(!have_uid||!have_sequence){errno=EBADMSG;return -1;}
	return lseek(input,0,SEEK_SET)<0?-1:0;
}

static int dropbox_write_line(int fd,const char*text){
	size_t used=0,length=strlen(text);
	while(used<length){
		ssize_t written=write(fd,text+used,length-used);
		if(written<0&&errno==EINTR)continue;
		if(written<=0)return -1;
		used+=(size_t)written;
	}
	return 0;
}

static int copy_exact(int input,int output,uint64_t expected){
	uint64_t remaining=expected;
	for(;;){
		ssize_t got=read(input,dropbox_copy_buffer,sizeof(dropbox_copy_buffer));
		if(got<0&&errno==EINTR)continue;
		if(got<0)return -1;
		if(!got){
			if(!remaining)return 0;
			errno=EIO;
			return -1;
		}
		if((uint64_t)got>remaining){errno=EFBIG;return -1;}
		if(dropbox_write_all(output,dropbox_copy_buffer,(size_t)got)<0)return -1;
		remaining-=(uint64_t)got;
#ifdef CONFIG_SELFTEST
		if(dropbox_test_copy_stall)usleep(100000);
#endif
	}
}

static int dropbox_store_report(int store,int input,const char*destination,
	const char*type,unsigned long long sequence,uint32_t uid,
	const struct stat*st,const char*name){
	char*line=dropbox_store_line_buffer;
	bugreport_output output;
	int written;

	written = snprintf(line, DROPBOX_LINE_MAX,
		"type=%s sequence=%llu uid=%u size=%llu name=%s\n",
		type, sequence, (unsigned int)uid,
		(unsigned long long)st->st_size,
		name ? name : "");
	if(written<0||written>=DROPBOX_LINE_MAX){errno=ENAMETOOLONG;return -1;}
	if(bugreport_open_output_at(store,destination,&output)<0)return -1;
	int result=dropbox_write_line(output.fd,line);
	if (!result) {
		result = copy_exact(input, output.fd, (uint64_t)st->st_size);
	}

	int saved=errno;
#ifdef CONFIG_SELFTEST
	if(dropbox_test_batch_active){
		if(bugreport_close_output_nosync(&output,result<0)<0)return -1;
	}else
#endif
	if(bugreport_close_output(&output,result<0)<0)return -1;
	errno=saved;
	return result;
}

static int dropbox_view_scan(int store,dropbox_view*view);
static int dropbox_rotate(int store,dropbox_view*view);
static int dropbox_remove_oldest(int store,dropbox_view*view,size_t count);
static int dropbox_txn_recover(int store);
static int dropbox_transaction_apply(int store,dropbox_view*view,size_t count,
	int input,const char*final_name,const char*type,
	unsigned long long sequence,uint32_t uid,const struct stat*source_stat,
	const char*name);
static int dropbox_index_write(int store,const dropbox_view*view);

#ifdef CONFIG_SELFTEST
static int dropbox_test_clear_store(int store){
	static dropbox_view view;
	if(dropbox_view_scan(store,&view)<0)return -1;
	for(size_t index=0;index<view.used;index++)
		if(unlinkat(store,view.records[index].name,0)<0&&errno!=ENOENT)
			return -1;
	memset(&view,0,sizeof(view));
	view.limit=DROPBOX_DEFAULT_LIMIT;
	return dropbox_index_write(store,&view);
}
#endif

static bool dropbox_export_temp_name(const char*name)
{
	size_t length;
	if(!name||strncmp(name,".dropbox-export-",16))return false;
	length=strlen(name);
	if(length!=32&&length!=40)return false;
	if(length==40&&strcmp(name+32,".pending"))return false;
	for(size_t index=16;index<32;index++){
		unsigned char c=(unsigned char)name[index];
		if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')||
			(c>='A'&&c<='F')))return false;
	}
	return true;
}

static int dropbox_unlink_owned_temp(int store,const char*name)
{
	struct stat before,opened,after;
	int fd,saved,close_result,result=0;
	if(fstatat(store,name,&before,AT_SYMLINK_NOFOLLOW)<0)
		return errno==ENOENT?0:-1;
	if(!S_ISREG(before.st_mode)||before.st_uid||before.st_gid||
		(before.st_mode&07777)!=0600)return 0;
	fd=openat(store,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return errno==ENOENT?0:-1;
	if(fstat(fd,&opened)<0){saved=errno;close(fd);errno=saved;return -1;}
	if(fstatat(store,name,&after,AT_SYMLINK_NOFOLLOW)<0){
		saved=errno;close(fd);errno=saved;return errno==ENOENT?0:-1;
	}
	if(opened.st_dev!=before.st_dev||opened.st_ino!=before.st_ino||
		opened.st_dev!=after.st_dev||opened.st_ino!=after.st_ino||
		opened.st_uid||opened.st_gid||
		(opened.st_mode&07777)!=0600||after.st_uid||after.st_gid||
		(after.st_mode&07777)!=0600){
		close(fd);
		return 0;
	}
	if(unlinkat(store,name,0)<0&&errno!=ENOENT)
		result=-1;
	saved=errno;
	close_result=close(fd);
	if(close_result<0&&!result){result=-1;saved=errno;}
	if(result)errno=saved;
	return result;
}

static int dropbox_cleanup_temp_entry(int store,const char*name)
{
	if(!dropbox_export_temp_name(name))return 0;
	return dropbox_unlink_owned_temp(store,name);
}

static int dropbox_cleanup_temps(int store)
{
	int fd;
	ssize_t length;
	if(dropbox_txn_recover(store)<0)return -1;
	if(dropbox_unlink_owned_temp(store,"index.tmp")<0)return -1;
	if(dropbox_unlink_owned_temp(store,BUGREPORT_STORE_TEMP)<0)return -1;
	if((fd=openat(store,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0)
		return -1;
	while((length=getdents64(fd,dropbox_entries_buffer,
		sizeof(dropbox_entries_buffer)))>0)
		for(ssize_t offset=0;offset<length;){
			struct linux_dirent64*entry=(void*)(dropbox_entries_buffer+offset);
			char*end;
			if(entry->reclen<offsetof(struct linux_dirent64,name)+1||
				offset+entry->reclen>length){
				close(fd);errno=EBADMSG;return -1;
			}
			end=memchr(entry->name,0,entry->reclen-
					offsetof(struct linux_dirent64,name));
			if(!end){close(fd);errno=EBADMSG;return -1;}
			offset+=entry->reclen;
			if(dropbox_cleanup_temp_entry(store,entry->name)<0){
				int saved=errno;close(fd);errno=saved;return -1;
			}
		}
	if(length<0){int saved=errno;close(fd);errno=saved;return -1;}
	return close(fd);
}

typedef struct dropbox_share{
	uint64_t bytes;
	size_t count;
	uint32_t uid;
}dropbox_share;

static bool dropbox_plan_admission(dropbox_view*view,uint64_t incoming,
	bool kernel,uint32_t uid,uint64_t sequence,size_t*remove)
{
	const uint64_t total_limit=dropbox_max_total_bytes();
	const uint64_t share_bytes=total_limit/DROPBOX_SHARE_DIVISOR;
	const size_t share_count=MAX(1U,view->limit/DROPBOX_SHARE_DIVISOR);
	const size_t reserved=MIN(DROPBOX_SYSTEM_RESERVED,view->limit);
	static dropbox_share shares[DROPBOX_MAX_RECORDS+2];
	unsigned owners[DROPBOX_MAX_RECORDS];
	bool selected[DROPBOX_MAX_RECORDS]={0};
	uint64_t total=0;
	size_t count=0,used_shares=kernel?2:1;
	const unsigned owner=kernel?1:0;
	memset(shares,0,sizeof(shares));
	shares[owner].uid=uid;
	if(incoming>total_limit||(kernel&&incoming>share_bytes))
		return false;
	for(size_t index=0;index<view->used;index++){
		const dropbox_record*record=&view->records[index];
		unsigned bucket=0;
		if(record->kernel){
			for(bucket=1;bucket<used_shares;bucket++)
				if(shares[bucket].uid==record->uid)break;
			if(bucket==used_shares)shares[used_shares++].uid=record->uid;
		}
		owners[index]=bucket;
		shares[bucket].bytes+=record->size;
		shares[bucket].count++;
		total+=record->size;
	}
	for(;;){
		size_t kept=view->used-count;
		bool own_over=kernel&&(shares[owner].count>=share_count||
			shares[owner].bytes>share_bytes-incoming);
		bool reserve_count=kernel&&kept-shares[0].count>=view->limit-reserved;
		bool reserve_bytes=kernel&&total-shares[0].bytes>
			total_limit-share_bytes-incoming;
		bool count_over=kept>=view->limit;
		bool bytes_over=total>total_limit-incoming;
		size_t victim=SIZE_MAX,peer=SIZE_MAX;
		if(!own_over&&!reserve_count&&!reserve_bytes&&!count_over&&!bytes_over)
			break;
		for(size_t index=0;index<view->used;index++){
			const dropbox_record*record=&view->records[index];
			unsigned bucket=owners[index];
			const dropbox_share*share=&shares[bucket];
			if(selected[index])continue;
			if(record->kernel==kernel&&record->sequence>=sequence)continue;
			if(bucket==owner){victim=index;break;}
			if(own_over||peer!=SIZE_MAX)continue;
			if(!bucket){
				/* Only reclaim the capacity that root reports borrowed. */
				if(reserve_count||reserve_bytes||share->count<=reserved)
					continue;
				if(bytes_over&&share->bytes-record->size<share_bytes)
					continue;
			}else if(!((count_over||reserve_count)&&share->count>share_count)&&
				 !((bytes_over||reserve_bytes)&&share->bytes>share_bytes))
				continue;
			peer=index;
		}
		if(victim==SIZE_MAX)victim=peer;
		if(victim==SIZE_MAX)return false;
		selected[victim]=true;
		count++;
		total-=view->records[victim].size;
		shares[owners[victim]].count--;
		shares[owners[victim]].bytes-=view->records[victim].size;
	}
	/* Transaction application removes a prefix of the view. */
	for(size_t index=0,out=0;index<view->used;index++)
		if(selected[index]){
			dropbox_record swap=view->records[out];
			view->records[out++]=view->records[index];
			view->records[index]=swap;
		}
	*remove=count;
	return true;
}

static int dropbox_report_header_size(const char*type,
	uint64_t sequence,uint32_t uid,uint64_t payload,const char*name,
	uint64_t*size)
{
	char line[DROPBOX_LINE_MAX];
	int written;
	if(!size){errno=EINVAL;return -1;}
	written=snprintf(line,sizeof(line),
		"type=%s sequence=%llu uid=%u size=%llu name=%s\n",
		type,(unsigned long long)sequence,(unsigned)uid,
		(unsigned long long)payload,name);
	if(written<0||(size_t)written>=sizeof(line)){
		errno=ENAMETOOLONG;
		return -1;
	}
	*size=(uint64_t)written;
	return 0;
}

static int dropbox_add_source(int store,const char*type_name,const char*source,
	uint64_t*sequence)
{
	struct stat source_stat;
	char*name=dropbox_add_name_buffer;
	char*report_name=dropbox_add_report_buffer;
	static dropbox_view view;
	uint64_t next_sequence=1,report_sequence;
	size_t remove_count;
	int result=-1,source_fd=-1;
	dropbox_type type;

	if(dropbox_require_root()<0)return -1;
	if (!dropbox_source_name(source, name, DROPBOX_NAME_MAX)) {
		errno = EINVAL;
		return -1;
	}
	if(dropbox_parse_type(type_name,&type)<0)return -1;
	char *path_copy,*leaf;
	int parent=bugreport_open_parent(source,&path_copy,&leaf);
	if(parent<0)return -1;
	source_fd=openat(parent,leaf,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
	int open_error=errno;
	close(parent);
	free(path_copy);
	if(source_fd<0){errno=open_error;return -1;}
	if(fstat(source_fd,&source_stat)<0||!S_ISREG(source_stat.st_mode)||
	   source_stat.st_size<0||source_stat.st_size>DROPBOX_MAX_REPORT_BYTES){
		close(source_fd);
		errno=EFBIG;
		return -1;
	}
	if(dropbox_view_scan(store,&view)<0)goto out;
	for(size_t index=0;index<view.used;index++)
		if(!view.records[index].kernel&&view.records[index].sequence>=next_sequence)
			next_sequence=view.records[index].sequence+1;
	if((unsigned long long)time(NULL)>next_sequence)
		next_sequence=(uint64_t)time(NULL);
	for(unsigned attempt=0;attempt<DROPBOX_MAX_ATTEMPTS;attempt++){
		uint64_t header_size,incoming;
		report_sequence=next_sequence+attempt;
		if(!dropbox_filename(&type,&report_sequence,report_name,
		   source,NULL)){errno=EINVAL;goto out;}
		if(dropbox_report_header_size(type_name,report_sequence,0,
			(uint64_t)source_stat.st_size,name,&header_size)<0||
			(uint64_t)source_stat.st_size>UINT64_MAX-header_size){
			if(!errno)errno=EOVERFLOW;
			goto out;
		}
		incoming=(uint64_t)source_stat.st_size+header_size;
		if(!dropbox_plan_admission(&view,incoming,false,0,report_sequence,&remove_count)){
			errno=EFBIG;
			goto out;
		}
		if(remove_count)
			result=dropbox_transaction_apply(store,&view,remove_count,
				source_fd,report_name,type_name,report_sequence,
					0,&source_stat,name);
			else result=dropbox_store_report(store,source_fd,report_name,
						type_name,report_sequence,0,
			&source_stat,name);
		if(!result)break;
		if(errno!=EEXIST)goto out;
	}
	if(result<0)goto out;
	*sequence=report_sequence;
	result=0;
out:
	{
		int saved=errno;
		if(source_fd>=0&&close(source_fd)<0&&result==0){
			result=-1;
			saved=errno;
		}
		errno=saved;
	}
	return result<0?-1:0;
}


static dropbox_admission dropbox_store_descriptor(int store,int input,const char*type_name,
	uint32_t uid, uint64_t sequence, const char *name, bool trusted_metadata,
	bool kernel_cursor,bool replay)
{
	static dropbox_view view;
	struct stat source_stat;
	char report_name[DROPBOX_NAME_MAX];
	dropbox_type type;
	bool kernel;
	dropbox_admission admission=DROPBOX_ADMISSION_STORED;
	size_t remove_count;
	int result;
	if(!dropbox_source_name(name,dropbox_add_name_buffer,
		DROPBOX_NAME_MAX)||dropbox_parse_type(type_name,&type)<0){
		errno=EINVAL;
		return -1;
	}
	if(fstat(input,&source_stat)<0||!S_ISREG(source_stat.st_mode)||
		source_stat.st_size<0||source_stat.st_size>DROPBOX_MAX_REPORT_BYTES){
		errno=EFBIG;
		return -1;
	}
	/* Only the kernel channel and its replay vouch for the metadata of an ANR trace. */
	kernel=type==DROPBOX_TYPE_TOMBSTONE||
		(type==DROPBOX_TYPE_ANR&&kernel_cursor&&trusted_metadata);
	if(kernel){
		uint32_t file_uid;
		uint64_t file_sequence;
		if(!trusted_metadata){errno=EPERM;return -1;}
		if(kernel_cursor&&(!dropbox_kernel_name(name,&file_uid,&file_sequence)||
		   file_uid!=uid||file_sequence!=sequence)){
			errno=EPERM;
			return -1;
		}
		if(dropbox_read_tombstone_metadata(input,&file_uid,&file_sequence)<0)
			return -1;
		if(uid!=file_uid||sequence!=file_sequence){
			errno=EPERM;
			return -1;
		}
	}
	if(!trusted_metadata&&!kernel){
		uid=0;
		sequence=0;
	}
	if(source_stat.st_uid||source_stat.st_gid||
	   (kernel?
		(source_stat.st_mode&07777)!=0400:
		(source_stat.st_mode&0022)!=0)){
		error_msg("dropbox rejects staged descriptor type=%s uid=%u gid=%u mode=%o size=%llu",
			type_name,(unsigned)source_stat.st_uid,(unsigned)source_stat.st_gid,
			(unsigned)(source_stat.st_mode&07777),
			(unsigned long long)source_stat.st_size);
		errno=EACCES;
		return -1;
	}
	if(lseek(input,0,SEEK_SET)<0)return -1;
	if(dropbox_view_scan(store,&view)<0)return -1;
	if(kernel&&replay&&sequence<=view.kernel_sequence)
		return DROPBOX_ADMISSION_SEEN;
	if(!sequence){
		uint64_t next=1,now=(uint64_t)time(NULL);
		for(size_t index=0;index<view.used;index++)
			if(!view.records[index].kernel&&view.records[index].sequence>=next)
				next=view.records[index].sequence+1;
		sequence=MAX(next,now);
	}
	if(!dropbox_filename(&type,&sequence,report_name,name,NULL)){
		errno=EINVAL;
		return -1;
	}
	for(size_t index=0;index<view.used;index++)
		if(!strcmp(view.records[index].name,report_name)){
			admission=DROPBOX_ADMISSION_SEEN;
			goto finish;
		}
	{
		uint64_t header_size,incoming;
		if(dropbox_report_header_size(type_name,sequence,uid,
			(uint64_t)source_stat.st_size,name,&header_size)<0||
			(uint64_t)source_stat.st_size>UINT64_MAX-header_size){
			if(!errno)errno=EOVERFLOW;
			return -1;
		}
		incoming=(uint64_t)source_stat.st_size+header_size;
		if(!dropbox_plan_admission(&view,incoming,kernel,uid,sequence,&remove_count)){
			admission=DROPBOX_ADMISSION_DROPPED;
			goto finish;
		}
	}
	if(remove_count)
		result=dropbox_transaction_apply(store,&view,remove_count,input,
			report_name,type_name,(unsigned long long)sequence,uid,
			&source_stat,name);
	else result=dropbox_store_report(store,input,report_name,type_name,
			(unsigned long long)sequence,uid,&source_stat,name);
	if(result<0)return -1;
finish:
	if(kernel&&kernel_cursor){
		view.kernel_sequence=MAX(view.kernel_sequence,sequence);
		if(admission==DROPBOX_ADMISSION_DROPPED&&view.policy_drops<UINT64_MAX)
			view.policy_drops++;
		if(dropbox_index_write(store,&view)<0)return -1;
	}
	return admission;
}

#ifdef CONFIG_SELFTEST
static int dropbox_add_test_source(int store,const char*type_name,
	const char*source,uint32_t uid,uint64_t sequence)
{
	char *copy,*leaf,name[DROPBOX_NAME_MAX];
	int parent,input,result;
	if(!dropbox_source_name(source,name,sizeof(name))){errno=EINVAL;return -1;}
	parent=bugreport_open_parent(source,&copy,&leaf);
	if(parent<0)return -1;
	input=openat(parent,leaf,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	result=errno;
	close(parent);free(copy);errno=result;
	if(input<0)return -1;
	result=dropbox_store_descriptor(store,input,type_name,uid,sequence,
		name,true,false,false);
	if(close(input)<0&&result>=0)return -1;
	if(result==DROPBOX_ADMISSION_DROPPED){errno=EFBIG;return -1;}
	return result;
}

static int dropbox_add_test_manifest(int store,const char*type_name,
	const char*manifest)
{
	static char line[DROPBOX_PATH_MAX+64],source[DROPBOX_PATH_MAX];
	unsigned long long uid,sequence;
	int fd,length,result=0;
	fd=open(manifest,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return -1;
	while((length=dropbox_read_line(line,sizeof(line),fd))>0){
		if(sscanf(line,"%llu %llu %4095s",&uid,&sequence,source)!=3||
		   uid>UINT32_MAX||!sequence||sequence==UINT64_MAX){
			errno=EINVAL;
			result=-1;
			break;
		}
		result=dropbox_add_test_source(store,type_name,source,
			(uint32_t)uid,(uint64_t)sequence);
		if(result<0)break;
		result=0;
	}
	if(length<0)result=-1;
	if(close(fd)<0&&result==0)result=-1;
	return result;
}
#endif

static int dropbox_parse_record(const char*line,dropbox_record*record){
	unsigned long long sequence,uid,size;
	char type[32],name[DROPBOX_NAME_MAX];
	if(sscanf(line,"type=%31s sequence=%llu uid=%llu size=%llu name=%255s",
	   type,&sequence,&uid,&size,name)!=5||sequence>UINT64_MAX||
	   uid>UINT32_MAX||size>UINT64_MAX||
	   dropbox_parse_type(type,&record->type)<0||
	   !dropbox_name_valid(name))return -1;
	record->sequence=sequence;
	record->uid=uid;
	record->size=size;
	strlcpy(record->name,name,sizeof(record->name));
	return 0;
}

static int dropbox_parse_limit(const char*line,unsigned*limit){
	char*end;
	unsigned long long value;
	if(strncmp(line,"limit=",6))return -1;
	value=strtoull(line+6,&end,10);
	if(end==line+6||value<DROPBOX_MIN_LIMIT||value>DROPBOX_MAX_LIMIT)
		return -1;
	*limit=(unsigned)value;
	return 0;
}

static int dropbox_parse_counter(const char*line,const char*key,uint64_t*counter){
	char*end;
	unsigned long long value;
	size_t length=strlen(key);
	if(strncmp(line,key,length))return -1;
	value=strtoull(line+length,&end,10);
	if(end==line+length||(*end!='\n'&&*end)||value>UINT64_MAX)return -1;
	*counter=(uint64_t)value;
	return 0;
}

static int dropbox_index_write(int store,const dropbox_view*view){
	char text[160];
	int fd,length;
	if(!view){errno=EINVAL;return -1;}
	fd=openat(store,"index.tmp",O_WRONLY|O_CREAT|O_EXCL|
		O_CLOEXEC|O_NOFOLLOW,0600);
	if(fd<0)return -1;
	length=snprintf(text,sizeof(text),
		"limit=%u\nkernel-sequence=%llu\ntombstones-dropped=%llu\nboot-id=%s\n",
		view->limit,(unsigned long long)view->kernel_sequence,
		(unsigned long long)view->policy_drops,view->boot_id);
	if(length<0||(size_t)length>=sizeof(text)||
		dropbox_write_line(fd,text)<0||fchmod(fd,0600)<0||fsync(fd)<0){
		int saved=errno;close(fd);unlinkat(store,"index.tmp",0);errno=saved;
		return -1;
	}
	if(close(fd)<0||renameat(store,"index.tmp",store,"index")<0||fsync(store)<0){
		int saved=errno;unlinkat(store,"index.tmp",0);errno=saved;return -1;
	}
	return 0;
}

static int dropbox_index_read(int store,dropbox_view*view){
	char line[DROPBOX_LINE_MAX];
	int index=openat(store,"index",O_RDONLY|O_CLOEXEC|O_NOFOLLOW),length,saved;
	if(index<0)return errno==ENOENT?0:-1;
	while((length=dropbox_read_line(line,sizeof(line),index))>0){
		(void)dropbox_parse_limit(line,&view->limit);
		(void)dropbox_parse_counter(line,"kernel-sequence=",&view->kernel_sequence);
		(void)dropbox_parse_counter(line,"tombstones-dropped=",&view->policy_drops);
		if(length==8+DROPBOX_BOOT_ID_SIZE&&!strncmp(line,"boot-id=",8)){
			line[length-1]=0;
			strlcpy(view->boot_id,line+8,sizeof(view->boot_id));
		}
	}
	saved=errno;
	if(close(index)<0&&length==0)return -1;
	errno=saved;
	return length<0?-1:0;
}

static int dropbox_compare_sequence(const void*a,const void*b){
	const dropbox_record*left=a,*right=b;
	if(left->kernel!=right->kernel)return left->kernel?-1:1;
	return left->sequence<right->sequence?-1:left->sequence>right->sequence;
}

static bool dropbox_view_add(int store,dropbox_view*view,const char*path){
	char*line=dropbox_header_buffer;
	struct stat report;
	dropbox_record record;
	char expected[DROPBOX_NAME_MAX];
	uint64_t declared_size;
	int fd,header_length;
	if(view->used==ARRAY_SIZE(view->records))return false;
	if(!dropbox_source_name(path,expected,sizeof(expected)))return false;
	if((fd=openat(store,path,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW))<0)return false;
	if(fstat(fd,&report)<0||!S_ISREG(report.st_mode)||report.st_uid||report.st_gid||
	   (report.st_mode&07777)!=0600){close(fd);return false;}
	memset(&record,0,sizeof(record));
	if((header_length=dropbox_read_line(line,DROPBOX_LINE_MAX,fd))<0||
	   dropbox_parse_record(line,&record)<0||report.st_size<0||
	   (declared_size=record.size)>dropbox_max_report_bytes()||
	   declared_size>UINT64_MAX-(uint64_t)header_length||
	   declared_size+(uint64_t)header_length!=(uint64_t)report.st_size||
	   (uint64_t)report.st_size>dropbox_max_report_bytes()+DROPBOX_LINE_MAX||
	   report.st_uid){
		close(fd);
		return false;
	}
	record.size=(uint64_t)report.st_size;
	close(fd);
	if(!dropbox_filename(&record.type,&record.sequence,
	   dropbox_view_generated_buffer,record.name,expected)){
		return false;
	}
	if(record.type==DROPBOX_TYPE_TOMBSTONE||record.type==DROPBOX_TYPE_ANR){
		uint64_t sequence;
		uint32_t uid;
		record.kernel=record.uid!=0||
			(dropbox_kernel_name(record.name,&uid,&sequence)&&
			 uid==record.uid&&sequence==record.sequence);
	}
	strlcpy(record.name,expected,sizeof(record.name));
	for(size_t index=0;index<view->used;index++)
		if(!strcmp(view->records[index].name,record.name))return false;
	view->records[view->used++]=record;
	return true;
}

static int dropbox_view_scan(int store,dropbox_view*view){
	char*entries=dropbox_entries_buffer;
	int fd,result=-1;
	ssize_t length;
	memset(view,0,sizeof(*view));
	view->limit=DROPBOX_DEFAULT_LIMIT;
	if(dropbox_index_read(store,view)<0)return -1;
	if((fd=openat(store,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0)
		return -1;
	while((length=getdents64(fd,entries,4096))>0){
		for(ssize_t offset=0;offset<length;){
			struct linux_dirent64*entry=(void*)(entries+offset);
			size_t name_bytes;
			if(entry->reclen<offsetof(struct linux_dirent64,name)+1||
			   offset+entry->reclen>length){errno=EBADMSG;goto out;}
			name_bytes=entry->reclen-
				offsetof(struct linux_dirent64,name);
			if(!memchr(entry->name,0,name_bytes)){errno=EBADMSG;goto out;}
			if(!strcmp(entry->name,".")||!strcmp(entry->name,"..")||
			   !strcmp(entry->name,"index")||entry->name[0]=='.'||
			   !dropbox_name_valid(entry->name))
				goto next;
			(void)dropbox_view_add(store,view,entry->name);
next:
			offset+=entry->reclen;
		}
	}
	if(length<0)goto out;
	qsort(view->records,view->used,sizeof(dropbox_record),
		dropbox_compare_sequence);
	result=0;
out:
	close(fd);
	return result;
}

static int dropbox_txn_append(size_t*used,const char*format,...){
	va_list args;
	int written;
	if(*used>=sizeof(dropbox_txn_buffer)){errno=ENAMETOOLONG;return -1;}
	va_start(args,format);
	written=vsnprintf(dropbox_txn_buffer+*used,
		sizeof(dropbox_txn_buffer)-*used,format,args);
	va_end(args);
	if(written<0||(size_t)written>=sizeof(dropbox_txn_buffer)-*used){
		errno=ENAMETOOLONG;
		return -1;
	}
	*used+=(size_t)written;
	return 0;
}

static char*dropbox_txn_next_line(char**cursor){
	char*line,*end;
	if(!cursor||!*cursor||!**cursor)return NULL;
	line=*cursor;
	end=strchr(line,'\n');
	if(!end){*cursor=NULL;return line;}
	*end=0;
	*cursor=end+1;
	return line;
}

static bool dropbox_txn_old_name_valid(const char*name){
	return dropbox_name_valid(name)&&name[0]!='.';
}

static int dropbox_txn_backup_name(
	const dropbox_transaction*txn,size_t index,char*name,size_t size
){
	int written=snprintf(name,size,".dropbox-old-%016llx-%03zu.pending",
		(unsigned long long)txn->id,index);
	if(written<0||(size_t)written>=size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static int dropbox_txn_encode(const dropbox_transaction*txn){
	size_t used=0;
	if(dropbox_txn_append(&used,"%s\nstate=%s\nid=%016llx\nnew=%s\n"
		"stage=%s\ncount=%zu\n",DROPBOX_TXN_MAGIC,
		txn->committed?"committed":"prepared",
		(unsigned long long)txn->id,txn->final_name,txn->stage_name,
		txn->count)<0)return -1;
	for(size_t index=0;index<txn->count;index++)
		if(dropbox_txn_append(&used,"old=%s\n",txn->old_names[index])<0)
			return -1;
	return 0;
}

static int dropbox_txn_parse(dropbox_transaction*txn,size_t length){
	char*cursor=dropbox_txn_buffer,*line,*end;
	unsigned long long id;
	unsigned long count;
	if(!length||dropbox_txn_buffer[length-1]!='\n')goto invalid;
	memset(txn,0,sizeof(*txn));
	line=dropbox_txn_next_line(&cursor);
	if(!line||strcmp(line,DROPBOX_TXN_MAGIC))goto invalid;
	line=dropbox_txn_next_line(&cursor);
	if(!line)goto invalid;
	if(!strcmp(line,"state=prepared"))txn->committed=false;
	else if(!strcmp(line,"state=committed"))txn->committed=true;
	else goto invalid;
	line=dropbox_txn_next_line(&cursor);
	if(!line||strncmp(line,"id=",3)||strlen(line+3)!=16)goto invalid;
	errno=0;id=strtoull(line+3,&end,16);
	if(errno||end!=line+19||*end)goto invalid;
	txn->id=(uint64_t)id;
	line=dropbox_txn_next_line(&cursor);
	if(!line||strncmp(line,"new=",4)||
	   strlcpy(txn->final_name,line+4,sizeof(txn->final_name))>=
	   sizeof(txn->final_name))goto invalid;
	line=dropbox_txn_next_line(&cursor);
	if(!line||strncmp(line,"stage=",6)||
	   strlcpy(txn->stage_name,line+6,sizeof(txn->stage_name))>=
	   sizeof(txn->stage_name))goto invalid;
	if(!!txn->final_name[0]!=!!txn->stage_name[0])goto invalid;
	if(txn->final_name[0]&&
	   (!dropbox_txn_old_name_valid(txn->final_name)||
	    !dropbox_name_valid(txn->stage_name)||
	    strncmp(txn->stage_name,".dropbox-new-",13)))goto invalid;
	line=dropbox_txn_next_line(&cursor);
	if(!line||strncmp(line,"count=",6))goto invalid;
	errno=0;count=strtoul(line+6,&end,10);
	if(errno||end==line+6||*end||count>DROPBOX_MAX_RECORDS)goto invalid;
	txn->count=(size_t)count;
	for(size_t index=0;index<txn->count;index++){
		line=dropbox_txn_next_line(&cursor);
		if(!line||strncmp(line,"old=",4)||
		   !dropbox_txn_old_name_valid(line+4)||
		   strlcpy(txn->old_names[index],line+4,
			sizeof(txn->old_names[index]))>=
		   sizeof(txn->old_names[index]))goto invalid;
		for(size_t prior=0;prior<index;prior++)
			if(!strcmp(txn->old_names[prior],txn->old_names[index]))
				goto invalid;
	}
	if(dropbox_txn_next_line(&cursor))goto invalid;
	return 0;
invalid:
	errno=EBADMSG;
	return -1;
}

static int dropbox_txn_stat(
	int store,const char*name,struct stat*st,bool*exists
){
	if(fstatat(store,name,st,AT_SYMLINK_NOFOLLOW)<0){
		if(errno==ENOENT){*exists=false;return 0;}
		return -1;
	}
	if(!S_ISREG(st->st_mode)||st->st_uid||st->st_gid||
	   (st->st_mode&07777)!=0600){errno=EACCES;return -1;}
	*exists=true;
	return 0;
}

static int dropbox_txn_load(int store,dropbox_transaction*txn){
	struct stat st;
	size_t used=0;
	int fd=openat(store,DROPBOX_TXN_FILE,
		O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return -1;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_uid||st.st_gid||
	   (st.st_mode&07777)!=0600||st.st_size<=0||
	   (uint64_t)st.st_size>=sizeof(dropbox_txn_buffer)){
		int saved=errno?:EBADMSG;
		close(fd);errno=saved;return -1;
	}
	while(used<(size_t)st.st_size){
		ssize_t length=read(fd,dropbox_txn_buffer+used,
			sizeof(dropbox_txn_buffer)-used-1);
		if(length<0&&errno==EINTR)continue;
		if(length<=0){int saved=length<0?errno:EBADMSG;close(fd);errno=saved;return -1;}
		used+=(size_t)length;
	}
	char extra;
	ssize_t more=read(fd,&extra,1);
	int saved=errno;
	if(close(fd)<0&&more==0){more=-1;saved=errno;}
	if(more!=0){errno=more<0?saved:EBADMSG;return -1;}
	if(memchr(dropbox_txn_buffer,0,used)){errno=EBADMSG;return -1;}
	dropbox_txn_buffer[used]=0;
	return dropbox_txn_parse(txn,used);
}

static int dropbox_txn_save(int store,const dropbox_transaction*txn){
	int fd=-1,result=-1,saved;
	if(dropbox_txn_encode(txn)<0)return -1;
	fd=openat(store,DROPBOX_TXN_TEMP,
		O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
	if(fd<0)return -1;
	if(dropbox_write_all(fd,dropbox_txn_buffer,strlen(dropbox_txn_buffer))<0||
	   fchmod(fd,0600)<0||fsync(fd)<0)goto out;
	if(close(fd)<0){fd=-1;goto out;}
	fd=-1;
	if(renameat(store,DROPBOX_TXN_TEMP,store,DROPBOX_TXN_FILE)<0)goto out;
	return fsync(store);
out:
	saved=errno;
	if(fd>=0)close(fd);
	(void)unlinkat(store,DROPBOX_TXN_TEMP,0);
	errno=saved;
	return result;
}

static int dropbox_txn_remove_temp(int store){
	struct stat st;
	bool exists;
	if(dropbox_txn_stat(store,DROPBOX_TXN_TEMP,&st,&exists)<0)return -1;
	if(!exists)return 0;
	if(unlinkat(store,DROPBOX_TXN_TEMP,0)<0)return -1;
	return fsync(store);
}

static int dropbox_txn_remove_journal(int store){
	if(unlinkat(store,DROPBOX_TXN_FILE,0)<0&&errno!=ENOENT)return -1;
	return fsync(store);
}

static int dropbox_txn_restore(int store,dropbox_transaction*txn){
	struct stat st;
	bool final_exists,stage_exists,backup_exists,old_exists;
	char backup[DROPBOX_NAME_MAX];
	if(txn->final_name[0]){
		if(dropbox_txn_stat(store,txn->final_name,&st,&final_exists)<0||
		   dropbox_txn_stat(store,txn->stage_name,&st,&stage_exists)<0)
			return -1;
		if(final_exists){
			if(stage_exists){errno=EEXIST;return -1;}
			if(renameat(store,txn->final_name,store,txn->stage_name)<0)
				return -1;
		}
	}
	for(size_t offset=txn->count;offset>0;offset--){
		size_t index=offset-1;
		if(dropbox_txn_backup_name(txn,index,backup,sizeof(backup))<0||
		   dropbox_txn_stat(store,backup,&st,&backup_exists)<0||
		   dropbox_txn_stat(store,txn->old_names[index],&st,&old_exists)<0)
			return -1;
		if(backup_exists){
			if(old_exists){errno=EEXIST;return -1;}
			if(renameat(store,backup,store,txn->old_names[index])<0)
				return -1;
		}else if(!old_exists){errno=EIO;return -1;}
	}
	if(fsync(store)<0)return -1;
	if(txn->stage_name[0]){
		if(dropbox_txn_stat(store,txn->stage_name,&st,&stage_exists)<0)
			return -1;
		if(stage_exists&&unlinkat(store,txn->stage_name,0)<0)return -1;
	}
	if(fsync(store)<0)return -1;
	return dropbox_txn_remove_journal(store);
}

static int dropbox_txn_finish_commit(int store,dropbox_transaction*txn){
	struct stat st;
	bool exists;
	char backup[DROPBOX_NAME_MAX];
	if(txn->final_name[0]&&
	   (dropbox_txn_stat(store,txn->final_name,&st,&exists)<0||!exists)){
		errno=EIO;return -1;
	}
	for(size_t index=0;index<txn->count;index++){
		if(dropbox_txn_backup_name(txn,index,backup,sizeof(backup))<0||
		   dropbox_txn_stat(store,backup,&st,&exists)<0)return -1;
		if(exists&&dropbox_unlink_rotated(store,backup)<0)return -1;
	}
	if(fsync(store)<0)return -1;
	return dropbox_txn_remove_journal(store);
}

static int dropbox_txn_recover(int store){
	int result;
	if(dropbox_txn_remove_temp(store)<0)return -1;
	result=dropbox_txn_load(store,&dropbox_txn_state);
	if(result<0){if(errno==ENOENT)return 0;return -1;}
	if(dropbox_txn_state.committed)
		return dropbox_txn_finish_commit(store,&dropbox_txn_state);
	return dropbox_txn_restore(store,&dropbox_txn_state);
}

static int dropbox_transaction_apply(int store,dropbox_view*view,size_t count,
	int input,const char*final_name,const char*type,
	unsigned long long sequence,uint32_t uid,const struct stat*source_stat,
	const char*name)
{
	static uint64_t serial;
	struct stat st;
	bool exists;
	char backup[DROPBOX_NAME_MAX];
	uint64_t base;
	int saved;
	bool selected=false;
	if(count>view->used){errno=EINVAL;return -1;}
	if(!count&&!final_name)return 0;
	if(dropbox_txn_recover(store)<0)return -1;
	memset(&dropbox_txn_state,0,sizeof(dropbox_txn_state));
	dropbox_txn_state.count=count;
	dropbox_txn_state.final_name[0]=0;
	dropbox_txn_state.stage_name[0]=0;
	if(final_name){
		if(!type||!source_stat||!name||input<0||
		   !dropbox_txn_old_name_valid(final_name)){
			errno=EINVAL;return -1;
		}
		if(fstatat(store,final_name,&st,AT_SYMLINK_NOFOLLOW)==0){
			errno=EEXIST;return -1;
		}
		if(errno!=ENOENT)return -1;
		strlcpy(dropbox_txn_state.final_name,final_name,
			sizeof(dropbox_txn_state.final_name));
	}
	for(size_t index=0;index<count;index++)
		strlcpy(dropbox_txn_state.old_names[index],
			view->records[index].name,
			sizeof(dropbox_txn_state.old_names[index]));
	base=((uint64_t)(uint32_t)getpid()<<32)^(uint64_t)time(NULL)^sequence;
	for(unsigned attempt=0;attempt<DROPBOX_MAX_ATTEMPTS;attempt++){
		dropbox_txn_state.id=base^(++serial+(uint64_t)attempt);
		if(!dropbox_txn_state.id)continue;
		if(final_name){
			int length=snprintf(dropbox_txn_state.stage_name,
				sizeof(dropbox_txn_state.stage_name),
				".dropbox-new-%016llx.pending",
				(unsigned long long)dropbox_txn_state.id);
			if(length<0||length>=sizeof(dropbox_txn_state.stage_name)){
				errno=ENAMETOOLONG;return -1;
			}
		}
		bool collision=false;
		if(final_name&&dropbox_txn_stat(store,
			dropbox_txn_state.stage_name,&st,&exists)<0)return -1;
		if(final_name&&exists)collision=true;
		for(size_t index=0;!collision&&index<count;index++){
			if(dropbox_txn_backup_name(&dropbox_txn_state,index,
				backup,sizeof(backup))<0||
			   dropbox_txn_stat(store,backup,&st,&exists)<0)return -1;
			if(exists)collision=true;
		}
		if(!collision){selected=true;break;}
	}
	if(!selected){errno=EEXIST;return -1;}
	if(dropbox_txn_save(store,&dropbox_txn_state)<0){
		saved=errno;
		(void)dropbox_txn_recover(store);
		errno=saved;
		return -1;
	}
	if(final_name){
		if(lseek(input,0,SEEK_SET)<0||dropbox_store_report(store,input,
			dropbox_txn_state.stage_name,type,sequence,uid,source_stat,
			name)<0)goto rollback;
	}
	for(size_t index=0;index<count;index++){
		if(dropbox_txn_backup_name(&dropbox_txn_state,index,
			backup,sizeof(backup))<0||
		   renameat(store,dropbox_txn_state.old_names[index],
			store,backup)<0)goto rollback;
	}
	if(final_name&&renameat(store,dropbox_txn_state.stage_name,
		store,dropbox_txn_state.final_name)<0)goto rollback;
	if(dropbox_sync_rotation(store)<0)goto rollback;
	dropbox_txn_state.committed=true;
	if(dropbox_txn_save(store,&dropbox_txn_state)<0){
		saved=errno;
		if(dropbox_txn_recover(store)==0&&
		   dropbox_txn_state.committed){
			memmove(view->records,view->records+count,
				(view->used-count)*sizeof(dropbox_record));
			view->used-=count;
			return 0;
		}
		errno=saved;
		return -1;
	}
	if(dropbox_txn_recover(store)<0)
		perror_msg("committed report rotation cleanup will be retried");
	memmove(view->records,view->records+count,
		(view->used-count)*sizeof(dropbox_record));
	view->used-=count;
	return 0;
rollback:
	saved=errno;
	dropbox_txn_state.committed=false;
	if(dropbox_txn_restore(store,&dropbox_txn_state)<0)
		perror_msg("report rotation rollback will be retried");
	errno=saved;
	return -1;
}

static int dropbox_limit_set(int store,unsigned limit){
	static dropbox_view view;
	if(limit<DROPBOX_MIN_LIMIT||limit>DROPBOX_MAX_LIMIT){errno=EINVAL;return -1;}
	if(dropbox_view_scan(store,&view)<0)return -1;
	view.limit=limit;
	return dropbox_index_write(store,&view);
}

static int dropbox_rotate(int store,dropbox_view*view){
	if(view->used<=view->limit)return 0;
	return dropbox_remove_oldest(store,view,view->used-view->limit);
}

static int dropbox_remove_oldest(int store,dropbox_view*view,size_t count){
	return dropbox_transaction_apply(store,view,count,-1,NULL,NULL,0,0,
		NULL,NULL);
}

static int dropbox_list(int store,dropbox_view*view){
	if(dropbox_view_scan(store,view)<0)return -1;
	if(dropbox_rotate(store,view)<0)return -1;
	for(size_t index=0;index<view->used;index++){
		const dropbox_record*record=&view->records[index];
		if(printf("%llu %u %s %s/%s\n",
		   (unsigned long long)record->sequence,record->uid,
		   dropbox_type_name(record->type),DROPBOX_DIRECTORY,
		   record->name)<0)return -1;
	}
	return 0;
}

static int dropbox_find(const dropbox_view*view,const char*path,
	const dropbox_record**found)
{
	char name[DROPBOX_NAME_MAX];
	if(!dropbox_report_name(path,name,sizeof(name))){errno=EINVAL;return -1;}
	for(size_t index=0;index<view->used;index++)
		if(!strcmp(view->records[index].name,name)){
			*found=&view->records[index];
			return 0;
		}
	errno=ENOENT;
	return -1;
}

static int dropbox_get(int store,const dropbox_view*view,const char*path,const char*output){
	const dropbox_record*record;
	bugreport_output handle;
	struct stat st;
	if(dropbox_find(view,path,&record)<0)return -1;
	if(!output){
		int length=snprintf(dropbox_get_destination_buffer,DROPBOX_PATH_MAX,"%s.copy",record->name);
		if(length<0||length>=DROPBOX_PATH_MAX){errno=ENAMETOOLONG;return -1;}
		output=dropbox_get_destination_buffer;
	}
	int input=openat(store,record->name,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
	if(input<0)return -1;
	int result=-1;
	if(fstat(input,&st)<0)goto out;
	if(st.st_size<0||(uint64_t)st.st_size>record->size+DROPBOX_LINE_MAX){errno=EFBIG;goto out;}
	if(bugreport_cleanup_output(output)<0)goto out;
	if(bugreport_open_output(output,&handle)<0)goto out;
	result=copy_exact(input,handle.fd,(uint64_t)st.st_size);

	int saved=errno;
	if(bugreport_close_output(&handle,result<0)<0)result=-1;
	else errno=saved;
	if(!result&&printf("%s\n",output)<0)result=-1;
out:
	{
		int saved=errno;
		if(close(input)<0&&result==0){
			result=-1;
			saved=errno;
		}
		errno=saved;
	}
	return result;
}

static int dropbox_delete(int store,dropbox_view*view,const char*path){
	const dropbox_record*record;
	if(dropbox_find(view,path,&record)<0)return -1;
	if (unlinkat(store,record->name,0) < 0)
		return -1;
	return fsync(store);
}

typedef struct dropbox_service_context{
	int store,tombstone;
	unsigned replay_count;
}dropbox_service_context;

static int dropbox_open_service_stage(void)
{
	char directory[]="/tmp/dropbox-service.XXXXXX";
	int dir=-1,fd=-1,saved;
	if(!mkdtemp(directory))return -1;
	if(chmod(directory,0700)<0||
	   (dir=open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0)
		goto fail;
	fd=openat(dir,"input",O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
	if(fd<0)goto fail;
	if(unlinkat(dir,"input",0)<0)goto fail;
	if(close(dir)<0){dir=-1;goto fail;}
	dir=-1;
	if(rmdir(directory)<0)goto fail;
	if(fchmod(fd,0600)<0){saved=errno;close(fd);errno=saved;return -1;}
	return fd;
fail:
	saved=errno;
	if(fd>=0)close(fd);
	if(dir>=0){(void)unlinkat(dir,"input",0);close(dir);}
	(void)rmdir(directory);
	errno=saved;
	return -1;
}

static int dropbox_stage_service_input(int input, const char *type)
{
	struct stat source;
	int fd, saved;

	if (fstat(input, &source) < 0 || !S_ISREG(source.st_mode) ||
		source.st_size < 0 || source.st_size > DROPBOX_MAX_REPORT_BYTES) {
		error_msg("dropbox stages invalid input type=%s errno=%s",type,
			strerror(errno));
		errno = EFBIG;
		return -1;
	}
	fd=dropbox_open_service_stage();
	if (fd < 0)
		return -1;
	if (lseek(input, 0, SEEK_SET) < 0 ||
		copy_exact(input, fd, (uint64_t)source.st_size) < 0 ||
		fsync(fd) < 0 ||
		fchown(fd, 0, 0) < 0 ||
		fchmod(fd, (!strcmp(type, "tombstone")||!strcmp(type, "anr")) ? 0400 : 0600) < 0 ||
		fsync(fd) < 0 || lseek(fd, 0, SEEK_SET) < 0) {
		goto fail_fd;
	}
	return fd;
fail_fd:
	saved = errno;
	if (fd >= 0)
		(void)close(fd);
	errno = saved;
	return -1;
}

static dropbox_admission dropbox_service_submit(dropbox_service_context*context,int input,
	const char*type,uint32_t uid,uint64_t sequence,const char*name,
	bool trusted_metadata,bool replay)
{
	int lock, staged, result, saved;

	staged = dropbox_stage_service_input(input, type);
	if (staged < 0)
		return -1;
	lock=lock_store(context->store);
	if (lock < 0) {
		saved = errno;
		close(staged);
		errno = saved;
		return -1;
	}
	result = dropbox_store_descriptor(context->store, staged, type, uid,
		sequence, name, trusted_metadata, true,replay);
	saved=errno;
	if(unlock_store(lock)<0&&result>=0){
		result=-1;
		saved=errno;
	}
	if (close(staged) < 0 && result >= 0) {
		result = -1;
		saved = errno;
	}
	errno=saved;
	return result;
}

static volatile sig_atomic_t dropbox_service_stopping;

static int dropbox_replay_compare(const void*left,const void*right)
{
	const dropbox_replay_item*a=left,*b=right;
	return a->sequence<b->sequence?-1:a->sequence>b->sequence;
}

static int dropbox_reset_replay(int store,const char*boot_id)
{
	static dropbox_view view;
	size_t count=0;
	int lock=lock_store(store),result=-1,saved;
	if(lock<0)return -1;
	if(dropbox_view_scan(store,&view)<0)goto out;
	if(boot_id&&!strcmp(boot_id,view.boot_id))goto done;
	while(count<view.used&&view.records[count].kernel)count++;
	if(count&&dropbox_remove_oldest(store,&view,count)<0)goto out;
	if(boot_id||view.kernel_sequence){
		view.kernel_sequence=0;
		if(boot_id)strlcpy(view.boot_id,boot_id,sizeof(view.boot_id));
		if(dropbox_index_write(store,&view)<0)goto out;
	}
done:
	result=0;
out:
	saved=errno;
	if(unlock_store(lock)<0&&result==0)return -1;
	errno=saved;
	return result;
}

static int dropbox_replay_drop(dropbox_service_context*context,
	uint64_t sequence,size_t count)
{
	static dropbox_view view;
	int lock,result=-1,saved;
	lock=lock_store(context->store);
	if(lock<0)return -1;
	if(dropbox_view_scan(context->store,&view)<0)goto out;
	view.kernel_sequence=MAX(view.kernel_sequence,sequence);
	if(count>UINT64_MAX-view.policy_drops)
		view.policy_drops=UINT64_MAX;
	else view.policy_drops+=count;
	result=dropbox_index_write(context->store,&view);
out:
	saved=errno;
	if(unlock_store(lock)<0&&result==0){
		result=-1;
		saved=errno;
	}
	errno=saved;
	return result;
}

static int dropbox_service_replay(dropbox_service_context*context)
{
	static dropbox_view checkpoint;
	char*entries=dropbox_replay_entries_buffer;
	int dirfd,first_error=0;
	unsigned count=0;
	bool found=false;
	uint64_t dropped_sequence=0;
	size_t dropped_count=0;
	ssize_t length=0;
	context->replay_count=0;
	dirfd=openat(context->tombstone,".",
		O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(dirfd<0)return -1;
	while (!dropbox_service_stopping &&
		(length = getdents64(dirfd, entries,
		sizeof(dropbox_entries_buffer))) > 0) {
		for(ssize_t offset=0;offset<length;){
			struct linux_dirent64*entry=(void*)(entries+offset);
			uint32_t uid;
			uint64_t sequence;
			if (dropbox_service_stopping)
				break;
			if(entry->reclen<offsetof(struct linux_dirent64,name)+1||
			   offset+entry->reclen>length){
				first_error=EBADMSG;
				error_msg("dropbox malformed tombstone dirent offset=%zd "
					"reclen=%u length=%zd",offset,entry->reclen,length);
				break;
			}
			if(!memchr(entry->name,0,entry->reclen-
				offsetof(struct linux_dirent64,name))){
				first_error=EBADMSG;
				error_msg("dropbox malformed tombstone name");
				break;
			}
			offset+=entry->reclen;
			if(strlen(entry->name)>=DROPBOX_NAME_MAX||
			   !dropbox_kernel_name(entry->name,&uid,&sequence))
				continue;
			if(count==ARRAY_SIZE(dropbox_replay_items)){
				if(!first_error)first_error=E2BIG;
				continue;
			}
			dropbox_replay_items[count].sequence=sequence;
			dropbox_replay_items[count].uid=uid;
			dropbox_replay_items[count].resolved=false;
			dropbox_replay_items[count].dropped=false;
			strlcpy(dropbox_replay_items[count].name,entry->name,
				sizeof(dropbox_replay_items[count].name));
			count++;
		}
	}
	if (dropbox_service_stopping) {
		close(dirfd);
		return 0;
	}
	if(length<0&&!first_error)first_error=errno;
	close(dirfd);
	if(first_error){errno=first_error;return -1;}
	checkpoint.kernel_sequence=0;
	if(dropbox_index_read(context->store,&checkpoint)<0)return -1;
	qsort(dropbox_replay_items,count,sizeof(dropbox_replay_items[0]),
		dropbox_replay_compare);
	context->replay_count=count;
	for(unsigned index=0;index<count&&!dropbox_service_stopping;index++){
		dropbox_replay_item*item=&dropbox_replay_items[index];
		struct stat st;
		int source,result,saved;
#ifdef CONFIG_SELFTEST
		const char*vanish=getenv("DROPBOX_TEST_REPLAY_VANISH");
		if(dropbox_test_ext4_allowed()&&vanish&&!strcmp(vanish,item->name))
			(void)unlinkat(context->tombstone,item->name,0);
#endif
		source=openat(context->tombstone,item->name,
			O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
		if(source<0){
			saved=errno;
			if(saved==ENOENT)continue;
			error_msg("dropbox replay drops unreadable tombstone %s: %s",
				item->name,strerror(saved));
			item->dropped=true;
			dropped_sequence=MAX(dropped_sequence,item->sequence);
			dropped_count++;
			continue;
		}
		found=true;
		if(item->sequence<=checkpoint.kernel_sequence){
			item->resolved=true;
			if(close(source)<0)return -1;
			continue;
		}
		if(fstat(source,&st)<0){
			saved=errno;
			error_msg("dropbox replay drops unreadable tombstone %s: %s",
				item->name,strerror(saved));
			close(source);
			item->dropped=true;
			dropped_sequence=MAX(dropped_sequence,item->sequence);
			dropped_count++;
			continue;
		}
		if(!S_ISREG(st.st_mode)||st.st_uid||st.st_gid||(st.st_mode&07777)!=0400){
			error_msg("dropbox replay drops invalid tombstone %s",
				item->name);
			close(source);
			item->dropped=true;
			dropped_sequence=MAX(dropped_sequence,item->sequence);
			dropped_count++;
			continue;
		}
		const char*type=!strncmp(item->name,"anr-",4)?"anr":"tombstone";
		result=dropbox_service_submit(context,source,type,
			item->uid,item->sequence,item->name,true,true);
		saved=errno;
		if(close(source)<0)
			error_msg("dropbox cannot close replay tombstone %s",item->name);
		if(result<0){
			error_msg("dropbox replay drops tombstone %s: %s",
				item->name,strerror(saved));
			item->dropped=true;
			dropped_sequence=MAX(dropped_sequence,item->sequence);
			dropped_count++;
		}else item->resolved=true;
	}
	if(dropped_count){
		if(dropbox_replay_drop(context,dropped_sequence,dropped_count)<0)
			return -1;
		for(unsigned index=0;index<count;index++)
			if(dropbox_replay_items[index].dropped)
				dropbox_replay_items[index].resolved=true;
	}
	if(first_error){errno=first_error;return -1;}
	if(!found&&!dropbox_service_stopping)return dropbox_reset_replay(context->store,NULL);
	return 0;
}

static int32_t dropbox_service_submit_method(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*userdata)
{
	dropbox_service_context*context=userdata;
	ipcbus_view value;
	const char*type,*name,*credential;
	int input;
	dropbox_type parsed_type;
	(void)bus;(void)call;
	if(!message)return -EACCES;
	value=message->value;
	if(message->uid!=0||
	   !(type=ipcbus_view_string(ipcbus_view_get(value,"type"),NULL))||
	   !(credential=ipcbus_view_string(ipcbus_view_get(value,"credential"),NULL))||
	   strcmp(credential,"service")||dropbox_parse_type(type,&parsed_type)<0||
	   !(name=ipcbus_view_string(ipcbus_view_get(value,"name"),NULL))||
	   parsed_type==DROPBOX_TYPE_TOMBSTONE||!dropbox_name_valid(name)||(input=ipcbus_view_fd(
		ipcbus_view_get(value,"file")))<0)return -EACCES;
	int result=dropbox_service_submit(context,input,type,0,0,name,false,false);
	if(result<0)
		return -errno;
	if(result==DROPBOX_ADMISSION_DROPPED)
		return -EFBIG;
	return 0;
}

int dropbox_submit_file(const char*type,const char*path){
	char*copy=NULL,*leaf,name[DROPBOX_NAME_MAX];
	struct stat source_stat;
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=60000};
	dropbox_type parsed;
	int parent=-1,input=-1,bus=-1,result=-1,saved;
	if(dropbox_require_root()<0)return -1;
	if(dropbox_parse_type(type,&parsed)<0||
	   !dropbox_source_name(path,name,sizeof(name))){errno=EINVAL;return -1;}
	parent=bugreport_open_parent(path,&copy,&leaf);
	if(parent<0)return -1;
	input=openat(parent,leaf,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	saved=errno;close(parent);free(copy);errno=saved;
	if(input<0)return -1;
	if(fstat(input,&source_stat)<0||!S_ISREG(source_stat.st_mode)||
	   source_stat.st_uid||source_stat.st_gid||source_stat.st_size<0||
	   (uint64_t)source_stat.st_size>dropbox_max_report_bytes()||
	   (source_stat.st_mode&0022)){
		errno=EACCES;goto out;
	}
	if((bus=ipcbus_create())<0)goto out;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"credential");ipcbus_write_string(&writer,"service");
	ipcbus_write_key(&writer,"file");ipcbus_write_fd(&writer,input);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,name);
	ipcbus_write_key(&writer,"type");ipcbus_write_string(&writer,type);
	ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(bus,DROPBOX_SERVICE_PATH,"Submit",
		&writer,&reply)>=0){
		result=reply.status;
		ipcbus_result_release(bus,&reply);
		if(result<0)errno=-result;
	}
	saved=errno;
	ipcbus_writer_fini(&writer);
	errno=saved;
	if(result<0&&errno==0)errno=EIO;
out:
	saved=errno;
	if(bus>=0)ipcbus_destroy(bus);
	if(close(input)<0&&result==0){result=-1;saved=errno;}
	errno=saved;
	return result<0?-1:0;
}

static void dropbox_service_signal(int signal_number){
	(void)signal_number;
	dropbox_service_stopping=1;
}

static int dropbox_startup_fd(void)
{
	const char*text=getenv("ESYSMGR_STARTUP_FD");
	char*end;
	long value;
	if(!text)return -1;
	errno=0;
	value=strtol(text,&end,10);
	if(errno||end==text||*end||value<3||value>INT_MAX){
		errno=EINVAL;
		return -2;
	}
	return (int)value;
}

static int dropbox_startup_ready(int*fd)
{
	int saved;
	if(!fd||*fd<0)return 0;
	if(dropbox_write_all(*fd,"OK\n",3)<0){
		saved=errno;
		close(*fd);
		*fd=-1;
		errno=saved;
		return -1;
	}
	if(close(*fd)<0){*fd=-1;return -1;}
	*fd=-1;
	return 0;
}

static int dropbox_prepare_service_storage(void);

static int dropbox_open_child(int parent,const char*name,mode_t mode,bool create)
{
	struct stat st;
	int fd;
	fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0&&errno==ENOENT&&create){
		if(mkdirat(parent,name,mode)<0&&errno!=EEXIST)return -1;
		fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	}
	if(fd<0)return -1;
	int error=fstat(fd,&st)<0?errno:0;
	if(!error&&(st.st_uid||st.st_gid||(st.st_mode&0022)))error=EACCES;
	if(!error&&(fchmod(fd,mode)<0||fstat(fd,&st)<0))error=errno;
	if(!error&&(st.st_mode&07777)!=mode)error=EACCES;
	if(error){
		close(fd);
		errno=error;
		return -1;
	}
	return fd;
}

static int dropbox_open_parent_component(int parent,const char*name,mode_t mode)
{
	struct stat st;
	int fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return -1;
	int error=fstat(fd,&st)<0?errno:0;
	if(!error&&(st.st_uid||st.st_gid||(st.st_mode&07777)!=mode))error=EACCES;
	if(error){
		close(fd);
		errno=error;
		return -1;
	}
	return fd;
}

static int dropbox_open_service_parent(void)
{
	struct stat st;
	struct statfs stats;
	const bool test_tmpfs=dropbox_service_tmpfs_allowed();
	const bool test_ext4=dropbox_test_ext4_allowed();
	int root=-1,parent=-1,storage=-1;
	root=open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(root<0)return -1;
	if(test_tmpfs||test_ext4){
		parent=dropbox_open_parent_component(root,"var",0755);
		if(parent>=0&&fstatfs(parent,&stats)==0&&
			((test_tmpfs&&stats.f_type==DROPBOX_TMPFS_MAGIC)||
			 (test_ext4&&stats.f_type==0xef53)))
			storage=dropbox_open_child(parent,"log",0755,true);
		else if(parent>=0){close(parent);parent=-1;errno=EAGAIN;}
	}else{
		parent=dropbox_open_parent_component(root,"data",0755);
		if(parent>=0&&fstat(parent,&st)==0&&fstatfs(parent,&stats)==0&&
			!st.st_uid&&!st.st_gid&&!(st.st_mode&0022)&&
			stats.f_type==0xef53&&!(stats.f_flags&ST_RDONLY))
			storage=dropbox_open_child(parent,"auxiliaryos",0700,true);
		else if(parent>=0){close(parent);parent=-1;errno=EAGAIN;}
	}
	if(parent>=0)close(parent);
	close(root);
	return storage;
}

static void dropbox_mounts_changed(int bus,int handle,const ipcbus_message*message,void*userdata)
{
	(void)bus;(void)handle;
	if(message->type==IPCBUS_MSG_LOST||(message->type==IPCBUS_MSG_CHANGED&&
		message->name&&!strcmp(message->name,"Generation")))
		*(bool*)userdata=true;
}

#define DROPBOX_RETRY_MIN_MS 5000
#define DROPBOX_RETRY_MAX_MS 300000

/* Starting again would fail alike until the storage changes. */
static bool dropbox_storage_waits(int error)
{
	return error==EAGAIN||error==EACCES||error==EROFS||error==ENOSPC;
}

static int dropbox_wait_for_storage(void)
{
	int bus=-1,reported=EAGAIN,delay=0,error;
	bool changed=false;
	for(;;){
		if(!dropbox_prepare_service_storage()){error=0;break;}
		error=errno;
		if(!dropbox_storage_waits(error))break;
		if(error!=EAGAIN&&error!=reported)
			error_msg("report storage: %s, waiting for it to change",strerror(error));
		reported=error;
		/* Watched before the next look, so that no change falls between. */
		if(bus<0){
			if((bus=ipcbus_create())<0||ipcbus_watch_properties(bus,"/kernel/mounts",
				dropbox_mounts_changed,&changed)<0){error=errno;break;}
			continue;
		}
		/* Nothing tells of space or permissions given back, so look again, ever more rarely. */
		if(error==ENOSPC||error==EACCES)
			delay=!delay?DROPBOX_RETRY_MIN_MS:delay>=DROPBOX_RETRY_MAX_MS/2?DROPBOX_RETRY_MAX_MS:delay*2;
		else delay=0;
		while(!changed){
			int count=ipcbus_poll(bus,delay?delay:-1);
			if(count<0&&errno!=EINTR){error=errno;goto out;}
			if(!count&&delay)break;
		}
		if(changed)delay=0;
		changed=false;
	}
out:
	if(bus>=0)ipcbus_destroy(bus);
	errno=error;
	return error?-1:0;
}

static int dropbox_prepare_service_storage(void){
	int storage,store=-1,tombstone=-1,result=0,saved=0;
	if(!dropbox_service_tmpfs_allowed()&&!dropbox_test_ext4_allowed()&&
		dropbox_data_mount_ready()<0)return -1;
	storage=dropbox_open_service_parent();
	if(storage<0){if(errno==ENOENT)errno=EAGAIN;return -1;}
	store=dropbox_open_child(storage,"dropbox",0700,true);
	tombstone=dropbox_open_child(storage,"tombstone",0711,true);
	if(store<0||tombstone<0||fsync(storage)<0||fsync(store)<0||
		fsync(tombstone)<0)result=-1;
	saved=errno;
	if(store>=0&&close(store)<0&&!result){result=-1;saved=errno;}
	if(tombstone>=0&&close(tombstone)<0&&!result){result=-1;saved=errno;}
	if(close(storage)<0&&!result){result=-1;saved=errno;}
	if(result<0){errno=saved;return -1;}
	return 0;
}

static int dropbox_open_tombstone_directory(void){
	struct stat st;
	struct statfs stats;
	int storage=dropbox_open_service_parent();
	int fd=storage<0?-1:openat(storage,"tombstone",
		O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(storage>=0)close(storage);
	if(fd<0)return -1;
	if(fstat(fd,&st)<0||st.st_uid||st.st_gid||(st.st_mode&07777)!=0711||
	   fstatfs(fd,&stats)<0||
	   (dropbox_service_tmpfs_allowed()?
		stats.f_type!=DROPBOX_TMPFS_MAGIC:
		(stats.f_type!=0xef53||(stats.f_flags&ST_RDONLY)))){
		int saved=errno?:EACCES;
		close(fd);errno=saved;return -1;
	}
	return fd;
}

static int dropbox_storage_ready(int bus,int tombstone){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=10000};
	int result,saved;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"directory");ipcbus_write_fd(&writer,tombstone);
	ipcbus_write_map_end(&writer);
	result=ipcbus_call_method_writer(bus,DROPBOX_KERNEL_PATH,
		DROPBOX_STORAGE_METHOD,&writer,&reply);
	if(result>=0){
		result=reply.status;
		ipcbus_result_release(bus,&reply);
		if(result<0)errno=-result;
	}
	saved=errno;
	ipcbus_writer_fini(&writer);
	errno=saved;
	return result<0?-1:0;
}

static int dropbox_storage_release(int bus)
{
	ipcbus_result reply={.timeout_ms=10000};
	int result=ipcbus_call_method(bus,DROPBOX_KERNEL_PATH,
		DROPBOX_STORAGE_RELEASE_METHOD,NULL,&reply);
	if(result>=0){
		result=reply.status;
		ipcbus_result_release(bus,&reply);
		if(result<0)errno=-result;
	}
	return result<0?-1:0;
}

static void dropbox_service_ready_event(int bus,int sub,
	const ipcbus_message*message,void*userdata){
	(void)bus;(void)sub;
	if(message->type==IPCBUS_MSG_EVENT)
		*(bool*)userdata=true;
}

#ifdef CONFIG_SELFTEST
static void dropbox_test_queue_event(int bus,int sub,
	const ipcbus_message*message,void*userdata)
{
	(void)bus;(void)sub;(void)message;(void)userdata;
}
#endif

static void dropbox_service_report_event(int bus,int sub,
	const ipcbus_message*message,void*userdata){
	dropbox_service_context*context=userdata;
	ipcbus_view value=message->value;
	const char*type,*name,*credential;
	int64_t uid,sequence;
	int input=-1;
	bool valid;
	(void)bus;(void)sub;
	if (dropbox_service_stopping)
		return;
	if (message->type == IPCBUS_MSG_LOST) {
#ifdef CONFIG_SELFTEST
		if(dropbox_test_ext4_allowed()&&getenv("DROPBOX_TEST_SMALL_BUS"))
			fputs("dropbox test: IPCBUS_MSG_LOST\n",stderr);
#endif
		if(dropbox_service_replay(context)<0)
			error_msg("dropbox tombstone replay after event loss: %s",strerror(errno));
		return;
	}
	if(message->type!=IPCBUS_MSG_EVENT)return;
	type=ipcbus_view_string(ipcbus_view_get(value,"type"),NULL);
	credential=ipcbus_view_string(ipcbus_view_get(value,"credential"),NULL);
	name=ipcbus_view_string(ipcbus_view_get(value,"name"),NULL);
	valid=!(message->flags&IPCBUS_MSGF_FDS_TRUNC)&&type&&credential&&
		!strcmp(credential,DROPBOX_SUBMIT_CREDENTIAL)&&
		ipcbus_view_int(ipcbus_view_get(value,"uid"),&uid)&&
		uid>=0&&uid<=UINT32_MAX&&
		ipcbus_view_int(ipcbus_view_get(value,"sequence"),&sequence)&&
		sequence>=0&&name&&dropbox_name_valid(name);
	if(valid)input=ipcbus_view_fd(ipcbus_view_get(value,"file"));
	if(!valid||input<0){
		error_msg("dropbox rejected kernel report event type=%d flags=%x "
			"valid=%d fd=%d",message->type,message->flags,valid,input);
		return;
	}
	/* Replay may have handled queued events using their directory entries. */
	if((!strcmp(type,"tombstone")||!strcmp(type,"anr"))&&context->replay_count){
		if((uint64_t)sequence>dropbox_replay_items[context->replay_count-1].sequence)
			context->replay_count=0;
		else for(unsigned i=0;i<context->replay_count;i++){
			const dropbox_replay_item*item=&dropbox_replay_items[i];
			if(item->resolved&&item->sequence==(uint64_t)sequence&&
			   !strcmp(item->name,name))return;
		}
	}
	if (dropbox_service_submit(context, input, type, (uint32_t)uid,
		(uint64_t)sequence, name, true,false) < 0)
		error_msg("dropbox could not store kernel report %s uid=%lld "
			"sequence=%lld: %s",name,(long long)uid,(long long)sequence,
			strerror(errno));
}

static int dropbox_check_boot_id(int bus,int store)
{
	ipcbus_result reply={.timeout_ms=10000};
	const char*boot_id;
	size_t length;
	int result,saved;
	if(ipcbus_read_property(bus,"/kernel/boot","BootId",&reply)<0)return -1;
	boot_id=ipcbus_view_string(reply.value,&length);
	if(reply.status<0){result=-1;errno=-reply.status;}
	else if(!boot_id||length!=DROPBOX_BOOT_ID_SIZE-1){result=-1;errno=EBADMSG;}
	else result=dropbox_reset_replay(store,boot_id);
	saved=errno;
	ipcbus_result_release(bus,&reply);
	errno=saved;
	return result;
}

static int dropbox_service(int store){
	struct sigaction old_int,old_term,action={.sa_handler=dropbox_service_signal};
	bool ready=false;
	bool storage_attached = false;
	bool installed_int=false,installed_term=false;
	dropbox_service_context context={.store=store,.tombstone=-1};
	int tombstone=-1,bus=-1,ready_sub=-1,event_sub=-1,submit_method=-1;
	int result=-1,saved;
	int startup_fd=dropbox_startup_fd();
	if(startup_fd==-2)return -1;
	dropbox_service_stopping=0;
	if(sigemptyset(&action.sa_mask)||sigaction(SIGINT,&action,&old_int)<0){
		if(startup_fd>=0)close(startup_fd);
		return -1;
	}
	installed_int=true;
	if(sigaction(SIGTERM,&action,&old_term)<0)goto out;
	installed_term=true;
	{
		int lock=lock_store(store);
		int cleanup;
		if(lock<0)goto out;
		cleanup=dropbox_cleanup_temps(store);
		saved=errno;
		if(unlock_store(lock)<0&&!cleanup){cleanup=-1;saved=errno;}
		errno=saved;
		if(cleanup<0)goto out;
	}
	tombstone=dropbox_open_tombstone_directory();
	if(tombstone<0){error_msg("dropbox cannot open tombstone storage: %s",strerror(errno));goto out;}
	context.tombstone=tombstone;
#ifdef CONFIG_SELFTEST
	bool small_bus=dropbox_test_ext4_allowed()&&getenv("DROPBOX_TEST_SMALL_BUS");
	if(small_bus)
		bus=ipcbus_create_ex(IPCBUS_CLOEXEC,IPCBUS_POOL_MIN);
	else
#endif
		bus=ipcbus_create();
	if(bus<0)goto out;
	if(ipcbus_set_mode(bus,0600)<0)goto out;
	if(dropbox_check_boot_id(bus,store)<0)goto out;
#ifdef CONFIG_SELFTEST
	if(small_bus&&ipcbus_subscribe(bus,"/test/dropbox","Fill",
		dropbox_test_queue_event,NULL)<0)goto out;
#endif
	ready_sub=ipcbus_subscribe(bus,DROPBOX_KERNEL_PATH,DROPBOX_READY_CHANNEL,
		dropbox_service_ready_event,&ready);
	event_sub=ipcbus_subscribe(bus,DROPBOX_KERNEL_PATH,DROPBOX_EVENT_CHANNEL,
		dropbox_service_report_event,&context);
	submit_method=ipcbus_create_method(bus,DROPBOX_SERVICE_PATH,"Submit",
		dropbox_service_submit_method,&context);
	if(ready_sub<0||event_sub<0||submit_method<0){
		error_msg("dropbox cannot install service IPCBUS endpoints");
		goto out;
	}
	if(dropbox_storage_ready(bus,tombstone)<0){
		error_msg("dropbox StorageReady failed: %s",strerror(errno));
		goto out;
	}
	/*
	 * A successful StorageReady reply is authoritative; the event is
	 * asynchronous and may be delivered after this call returns.
	 */
	ready = true;
	storage_attached = true;
	if(dropbox_service_replay(&context)<0)
		error_msg("dropbox initial tombstone replay: %s",strerror(errno));
	if (dropbox_startup_ready(&startup_fd) < 0)
		goto out;
	puts("dropbox: persistent store attached");
	while(!dropbox_service_stopping){
		if(ipcbus_poll(bus,-1)<0&&errno!=EINTR)goto out;
	}
	result=0;
out:
	saved=errno;
	if(startup_fd>=0)close(startup_fd);
	/* Let shutdown callbacks consume queued event descriptors first. */
	if (bus >= 0) {
		for (unsigned int drain = 0; drain < 32; drain++) {
			int pending = ipcbus_poll(bus, 0);

			if (pending <= 0)
				break;
		}
	}
	if (event_sub >= 0)
		ipcbus_close(event_sub);
	if (ready_sub >= 0)
		ipcbus_close(ready_sub);
	if (submit_method >= 0)
		ipcbus_close(submit_method);
	/* Stop callbacks before releasing the kernel-owned storage. */
	if (bus >= 0 && tombstone >= 0 && storage_attached)
		if(dropbox_storage_release(bus)<0&&result==0){result=-1;saved=errno;}
	if(bus>=0)ipcbus_destroy(bus);
	if(tombstone>=0)close(tombstone);
	if(installed_term)sigaction(SIGTERM,&old_term,NULL);
	if(installed_int)sigaction(SIGINT,&old_int,NULL);
	errno=saved;
	return result;
}

int dropbox_main(int argc,char**argv){
	static const struct option options[]={
		{"help",no_argument,NULL,'h'},
		{"list",no_argument,NULL,'l'},
		{"limit",required_argument,NULL,'L'},
		{"get",required_argument,NULL,'g'},
		{"delete",required_argument,NULL,'d'},
		{"add",no_argument,NULL,'a'},
		{"submit",no_argument,NULL,'P'},
		{"type",required_argument,NULL,'t'},
		{"source",required_argument,NULL,'s'},
		{"test-total",required_argument,NULL,'T'},
#ifdef CONFIG_SELFTEST
		{"test-fail-unlink",required_argument,NULL,'u'},
		{"test-fail-sync",no_argument,NULL,'F'},
		{"test-copy-stall",no_argument,NULL,'C'},
		{"test-add-count",required_argument,NULL,'B'},
		{"test-add-manifest",required_argument,NULL,'M'},
		{"test-clear",no_argument,NULL,'R'},
		{"test-uid",required_argument,NULL,'U'},
		{"test-sequence",required_argument,NULL,'Q'},
#endif
		{"service",no_argument,NULL,'S'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0}
	};
	static dropbox_view view;
	static const char version[]="dropbox build v20261117-a";
	const char*type="tombstone",*source=NULL,*argument=NULL;
	const char*output=NULL;
	const char*limit_value_str=NULL;
	unsigned long long limit_value=0;
	uint64_t sequence=0;
#ifdef CONFIG_SELFTEST
	unsigned test_add_count=0;
	const char*test_add_manifest=NULL;
	bool test_clear=false;
#endif
	int option,action=0,status=1,store=-1,lock=-1;
	optind=0;
	if(argc==2&&!strcmp(argv[1],"--test-version"))
		return puts(version)<0?1:0;
	if(argc==2&&!strcmp(argv[1],"--test-filename")){
		dropbox_type test_type=DROPBOX_TYPE_BUGREPORT;
		uint64_t test_sequence=0x1234;
		char test_name[DROPBOX_NAME_MAX];
		if(!dropbox_filename(&test_type,&test_sequence,test_name,
		   "source.txt",NULL))return 1;
		return puts(test_name)<0?1:0;
	}
	while((option=getopt_long(argc,argv,"hlL:g:d:aPt:s:T:u:FCSVU:Q:",options,NULL))!=-1)
		switch(option){
			case 'h':return dropbox_usage();
			case 'l':action='l';break;
			case 'L':action='L';limit_value_str=optarg;break;
			case 'g':action='g';argument=optarg;break;
			case 'd':action='d';argument=optarg;break;
			case 'a':action='a';break;
			case 'P':action='P';break;
			case 't':type=optarg;break;
			case 's':source=optarg;break;
			case 'T':
				if(!parse_ull(optarg,&limit_value,10) || !limit_value ||
				   limit_value>DROPBOX_MAX_TOTAL_BYTES){error_msg("invalid test total");return 1;}
				dropbox_test_total=(unsigned)limit_value;
				break;
#ifdef CONFIG_SELFTEST
			case 'u':
				if(!parse_ull(optarg,&limit_value,10)||!limit_value||
				   limit_value>DROPBOX_MAX_RECORDS){error_msg("invalid test unlink point");return 1;}
				dropbox_test_fail_unlink_after=(unsigned)limit_value;
				dropbox_test_unlink_calls=0;
				break;
			case 'F':dropbox_test_fail_rotation_sync=true;break;
			case 'C':dropbox_test_copy_stall=true;break;
			case 'B':
				if(!parse_ull(optarg,&limit_value,10)||!limit_value||
				   limit_value>DROPBOX_MAX_RECORDS){error_msg("invalid test add count");return 1;}
				test_add_count=(unsigned)limit_value;
				break;
			case 'M':test_add_manifest=optarg;break;
			case 'R':test_clear=true;action='R';break;
			case 'U':
				if(!parse_ull(optarg,&limit_value,10)||limit_value>UINT32_MAX)
					{error_msg("invalid test uid");return 1;}
				dropbox_test_uid=(uint32_t)limit_value;
				dropbox_test_uid_set=true;
				break;
			case 'Q':
				if(!parse_ull(optarg,&limit_value,10)||!limit_value||limit_value==UINT64_MAX)
					{error_msg("invalid test sequence");return 1;}
				dropbox_test_sequence=(uint64_t)limit_value;
				dropbox_test_sequence_set=true;
				break;
#endif
			case 'S':action='S';break;
			case 'V':return toolbox_print_version("dropbox")<0?1:0;
			default:return 1;
		}
	if(action=='g'){
		if(optind==argc)output=NULL;
		else if(optind+1==argc)output=argv[optind++];
		else{error_msg("unexpected argument '%s'",argv[optind]);return 1;}
	}else if(action!='d'&&action!='S'&&optind!=argc){
		error_msg("unexpected argument '%s'",argv[optind]);
		return 1;
	}
	if(!action)return dropbox_usage();
	if(dropbox_require_root()<0)goto out;
	if(action=='P'){
		if(!source){error_msg("missing --source");goto out;}
		if(dropbox_submit_file(type,source)<0){perror_msg("submit report");goto out;}
		status=0;
		goto out;
	}
	if (action == 'S' && dropbox_wait_for_storage() < 0) {
		perror_msg("prepare persistent report storage");
		goto out;
	}
	if((store=open_store())<0){perror_msg("open report store");goto out;}
	if(action=='S'){
		status=dropbox_service(store);
		goto out;
	}
	if((lock=lock_store(store))<0){perror_msg("lock report store");goto out;}
	if (dropbox_cleanup_temps(store) < 0) {
		perror_msg("clean report store");
		goto out;
	}
	if(action=='L'){
		if(!parse_ull(limit_value_str,&limit_value,10)||limit_value>DROPBOX_MAX_LIMIT){error_msg("invalid limit");goto out;}
		if(dropbox_limit_set(store,(unsigned)limit_value)<0){perror_msg("set dropbox limit");goto out;}
		status=0;
		goto out;
	}
	if(action=='l'){
		if(dropbox_list(store,&view)<0){perror_msg("list dropbox");goto out;}
		status=0;
		goto out;
	}
#ifdef CONFIG_SELFTEST
	if(action=='R'){
		if(!test_clear||dropbox_test_clear_store(store)<0){
			perror_msg("clear test report store");
			goto out;
		}
		status=0;
		goto out;
	}
#endif
	if(action=='a'){
		if(!source
#ifdef CONFIG_SELFTEST
			&&!test_add_manifest
#endif
		){error_msg("missing --source");goto out;}
		{
			int add_result;
#ifdef CONFIG_SELFTEST
			if(test_add_manifest){
				dropbox_test_batch_active=true;
				status=dropbox_add_test_manifest(store,type,test_add_manifest);
				dropbox_test_batch_active=false;
				if(!status&&(syscall(SYS_syncfs,(uintn_t)store,0,0,0,0,0)<0||
				   fsync(store)<0))status=1;
				if(status){perror_msg("manifest add reports");goto out;}
				goto out;
			}
			if(test_add_count){
				status=0;
				dropbox_test_batch_active=true;
				for(unsigned index=0;index<test_add_count;index++){
					add_result=dropbox_add_source(store,type,source,&sequence);
					if(add_result<0){status=1;break;}
				}
				dropbox_test_batch_active=false;
				if(syscall(SYS_syncfs,(uintn_t)store,0,0,0,0,0)<0||
				   fsync(store)<0)status=1;
				if(status){perror_msg("batch add report");goto out;}
				if(printf("%llu\n",(unsigned long long)sequence)<0)goto out;
				goto out;
			}
			if(type&&!strcmp(type,"tombstone")&&dropbox_test_uid_set&&
				dropbox_test_sequence_set)
			{
				add_result=dropbox_add_test_source(store,type,source,
					dropbox_test_uid,dropbox_test_sequence);
				sequence=dropbox_test_sequence;
			}
			else
#endif
				add_result=dropbox_add_source(store,type,source,&sequence);
			if(add_result<0){perror_msg("add report");goto out;}
		}
		if(printf("%llu\n",(unsigned long long)sequence)<0)goto out;
		status=0;
		goto out;
	}
	if(dropbox_view_scan(store,&view)<0){perror_msg("open dropbox");goto out;}
	if(dropbox_rotate(store,&view)<0){perror_msg("rotate dropbox");goto out;}
	if(action=='g'){
		if(dropbox_get(store,&view,argument,output)<0){perror_msg("get report");goto out;}
	}else if(action=='d'){
		if(dropbox_delete(store,&view,argument)<0){perror_msg("delete report");goto out;}
	}
	status=0;
out:
	if(lock>=0&&unlock_store(lock)<0)status=1;
	if(store>=0)close(store);
	return status;
}
