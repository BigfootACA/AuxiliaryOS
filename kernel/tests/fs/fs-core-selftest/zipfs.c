/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fs-core-selftest-private.h"
#include<limits.h>
#include<sys/stat.h>
#include<kernel/fs/metadata.h>
#include<kernel/mm/page.h>
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>
#include<kernel/task/perm.h>

#define ZIPFS_TEST_TIME 1704164646LL
#define ZIPFS_TEST_CAPACITY (512U*1024U)
#define ZIPFS_SLOW_ENTRIES 4096U
#define ZIPFS_RACE_WORKERS 4U
#define ZIPFS_RACE_ITERATIONS 32U

typedef struct zipfs_test_buffer{
	uint8_t data[ZIPFS_TEST_CAPACITY];
	size_t size;
}zipfs_test_buffer;

typedef struct zipfs_test_entry{
	const char*name;
	const void*data;
	size_t size;
	mode_t mode;
	uint16_t method,flags,central_method;
	uint32_t crc_xor;
}zipfs_test_entry;

typedef struct zipfs_race_worker{
	file*handle;
	unsigned*go;
	unsigned*active;
	unsigned*stop;
}zipfs_race_worker;

typedef struct zipfs_race_unmount{
	file*root;
	unsigned*go;
	unsigned*active;
	unsigned*stop;
	unsigned workers;
}zipfs_race_unmount;

static void test_put16(zipfs_test_buffer*b,uint16_t value){
	b->data[b->size++]=(uint8_t)value;
	b->data[b->size++]=(uint8_t)(value>>8);
}

static void test_put32(zipfs_test_buffer*b,uint32_t value){
	for(unsigned shift=0;shift<32;shift+=8)b->data[b->size++]=(uint8_t)(value>>shift);
}

static uint32_t test_crc32(const void*data,size_t length){
	const uint8_t*bytes=data;
	uint32_t crc=0xffffffffU;
	for(size_t at=0;at<length;at++){
		crc^=bytes[at];
		for(unsigned bit=0;bit<8;bit++)crc=crc&1?crc>>1^0xedb88320U:crc>>1;
	}
	return ~crc;
}

static void test_local_header(
	zipfs_test_buffer*b,const zipfs_test_entry*entry,uint32_t crc
){
	size_t length=strlen(entry->name);
	test_put32(b,0x04034b50U),test_put16(b,20),test_put16(b,entry->flags);
	test_put16(b,entry->method),test_put16(b,0x1883),test_put16(b,0x5822);
	test_put32(b,crc^entry->crc_xor),test_put32(b,(uint32_t)entry->size);
	test_put32(b,(uint32_t)entry->size),test_put16(b,(uint16_t)length),test_put16(b,0);
	memcpy(b->data+b->size,entry->name,length),b->size+=length;
	memcpy(b->data+b->size,entry->data,entry->size),b->size+=entry->size;
}

static void test_central_header(
	zipfs_test_buffer*b,const zipfs_test_entry*entry,uint32_t crc,uint32_t offset
){
	size_t length=strlen(entry->name);
	test_put32(b,0x02014b50U),test_put16(b,(3U<<8)|20U),test_put16(b,20);
	test_put16(b,entry->flags),test_put16(b,entry->central_method);
	test_put16(b,0x1883),test_put16(b,0x5822),test_put32(b,crc^entry->crc_xor);
	test_put32(b,(uint32_t)entry->size),test_put32(b,(uint32_t)entry->size);
	test_put16(b,(uint16_t)length),test_put16(b,0),test_put16(b,0),test_put16(b,0);
	test_put16(b,0),test_put32(b,(uint32_t)entry->mode<<16),test_put32(b,offset);
	memcpy(b->data+b->size,entry->name,length),b->size+=length;
}

static void test_build_zip(
	zipfs_test_buffer*b,const zipfs_test_entry*entries,size_t count
){
	uint32_t offsets[16],crcs[16];
	size_t central_start,central_size;
	memzero(b,sizeof(*b));
	for(size_t index=0;index<count;index++){
		crcs[index]=test_crc32(entries[index].data,entries[index].size);
		offsets[index]=(uint32_t)b->size;
		test_local_header(b,entries+index,crcs[index]);
	}
	central_start=b->size;
	for(size_t index=0;index<count;index++)
		test_central_header(b,entries+index,crcs[index],offsets[index]);
	central_size=b->size-central_start;
	test_put32(b,0x06054b50U),test_put16(b,0),test_put16(b,0);
	test_put16(b,(uint16_t)count),test_put16(b,(uint16_t)count);
	test_put32(b,(uint32_t)central_size),test_put32(b,(uint32_t)central_start);
	test_put16(b,0);
}

static void test_slow_name(char*name,unsigned index){
	name[0]='e',name[5]=0;
	for(unsigned at=5;at>1;at--){
		name[at-1]=(char)('0'+index%10U);
		index/=10U;
	}
}

static int test_build_duplicate_zip(zipfs_test_buffer*b){
	const size_t count=ZIPFS_SLOW_ENTRIES+1U;
	uint32_t*offsets=NULL,*crcs=NULL;
	size_t central_start,central_size;
	int r=ENOMEM;
	if(!(offsets=malloc(count*sizeof(*offsets))))goto done;
	if(!(crcs=malloc(count*sizeof(*crcs))))goto done;
	memzero(b,sizeof(*b));
	/* The trailing slash collides only after the full index exists. */
	for(size_t index=0;index<count;index++){
		char name[7];
		bool directory=index>=ZIPFS_SLOW_ENTRIES;
		zipfs_test_entry entry;
		test_slow_name(name,directory?0U:(unsigned)index);
		if(directory)name[5]='/',name[6]=0;
		entry=(zipfs_test_entry){
			.name=name,.data="",.size=0,
			.mode=directory?S_IFDIR|0755:S_IFREG|0444,
			.method=0,.flags=0,.central_method=0,.crc_xor=0
		};
		crcs[index]=0,offsets[index]=(uint32_t)b->size;
		test_local_header(b,&entry,crcs[index]);
	}
	central_start=b->size;
	for(size_t index=0;index<count;index++){
		char name[7];
		bool directory=index>=ZIPFS_SLOW_ENTRIES;
		zipfs_test_entry entry;
		test_slow_name(name,directory?0U:(unsigned)index);
		if(directory)name[5]='/',name[6]=0;
		entry=(zipfs_test_entry){
			.name=name,.data="",.size=0,
			.mode=directory?S_IFDIR|0755:S_IFREG|0444,
			.method=0,.flags=0,.central_method=0,.crc_xor=0
		};
		test_central_header(b,&entry,crcs[index],offsets[index]);
	}
	central_size=b->size-central_start;
	test_put32(b,0x06054b50U),test_put16(b,0),test_put16(b,0);
	test_put16(b,(uint16_t)count),test_put16(b,(uint16_t)count);
	test_put32(b,(uint32_t)central_size),test_put32(b,(uint32_t)central_start);
	test_put16(b,0);
	r=0;
done:
	free(crcs);
	free(offsets);
	return r;
}

static int test_write_file(const char*path,const void*data,size_t size){
	uint8_t verify[256];
	file*fo=NULL;
	size_t done=0,actual=0,at=0;
	int r;
	if((r=file_open(NULL,&fo,path,FILE_RW|FILE_CREATE))!=0)return r;
	r=file_truncate(fo,size);
	r=r?:file_write(fo,data,size,&done);
	r=r?:file_sync(fo);
	file_unref(fo);
	fo=NULL;
	if(r)return r;
	if(done!=size)RET(EIO);
	if((r=file_open(NULL,&fo,path,FILE_READ))!=0)return r;
	if((r=file_get_size(fo,&actual))!=0||actual!=size){
		file_unref(fo);
		return r?:EIO;
	}
	while(at<size){
		size_t chunk=size-at<sizeof(verify)?size-at:sizeof(verify);
		done=0;
		if((r=file_read(fo,verify,chunk,&done))!=0||done!=chunk||
			memcmp(verify,(const uint8_t*)data+at,chunk)){
			file_unref(fo);
			return r?:EIO;
		}
		at+=done;
	}
	file_unref(fo);
	return 0;
}

static int test_url_open(file**out,const char*path,file_flag flags){
	return file_open_mode(NULL,out,path,flags|FILE_URL,0);
}

static bool test_open_error(const char*path,file_flag flag,int expected){
	file*fo=NULL;
	int r=test_url_open(&fo,path,flag);
	if(fo)file_unref(fo);
	return r==expected;
}

static bool test_listing(file*dir,const char*const*names,size_t count){
	char name[FILE_NAME_MAX];
	size_t pos=0;
	for(size_t index=0;index<count;index++){
		int r=file_readdir(dir,&pos,name,sizeof(name));
		if(r||strcmp(name,names[index])){
			log_error("zipfs: listing index %zu got '%s' (r=%d), expected '%s'",
				index,name,r,names[index]);
			return false;
		}
	}
	int r=file_readdir(dir,&pos,name,sizeof(name));
	if(r!=ENOENT)log_error("zipfs: listing ended with '%s' (r=%d)",name,r);
	return r==ENOENT;
}

static void test_zipfs_cycle_check(bool result,const char*cycle,const char*action){
	char label[128];
	snprintf(label,sizeof(label),"zipfs: %s %s",cycle,action);
	check(result,label);
}

static void test_zipfs_mount_cycle(const char*path,const char*cycle){
	static const char*const root_names[]={
		"badcrc.txt","deflate.bin","dir","empty","hello.txt","link",
		"long-link","made","secret.txt"
	};
	file*mount=NULL,*root=NULL,*hello=NULL,*cleanup=NULL;
	char data[16];
	size_t done=0;
	bool created=false,mounted=false;
	int r;
	r=file_open(NULL,&mount,path,FILE_READ|FILE_CREATE|FILE_DIR);
	test_zipfs_cycle_check(r==0,cycle,"creates a mountpoint");
	if(r)goto out;
	created=true;
	r=filesystem_mount(mount,"zip","/usr/lib/pkg[1].zip",NULL,NULL);
	test_zipfs_cycle_check(r==0,cycle,"mounts the archive");
	if(r)goto out;
	mounted=true;
	r=file_open(NULL,&root,path,FILE_READ|FILE_DIR);
	test_zipfs_cycle_check(r==0,cycle,"looks up the mounted root");
	if(r)goto out;
	test_zipfs_cycle_check(root->type==FILE_FOLDER&&
		file_get_mode(root)==(S_IFDIR|0555)&&root->ino==mount->ino&&mount->ino==1,
		cycle,"restores root type, mode, and inode");
	test_zipfs_cycle_check(test_listing(root,root_names,
		ARRAY_SIZE(root_names)),
		cycle,"lists archive contents from the root");
	r=file_open(root,&hello,"hello.txt",FILE_READ);
	if(!r)r=file_read(hello,data,10,&done);
	test_zipfs_cycle_check(r==0&&done==10&&!memcmp(data,"hello zip\n",10),
		cycle,"reads a file through the root");
	if(hello)file_unref(hello),hello=NULL;
	if(root)file_unref(root),root=NULL;
	r=filesystem_umount(mount);
	test_zipfs_cycle_check(r==0,cycle,"unmounts the archive");
	if(!r)mounted=false;
out:
	if(hello)file_unref(hello);
	if(root)file_unref(root);
	if(mounted&&mount){
		r=filesystem_umount(mount);
		test_zipfs_cycle_check(r==0,cycle,"cleans up the mounted archive");
		if(!r)mounted=false;
	}
	if(mount)file_unref(mount);
	if(created&&!mounted&&file_open(NULL,&cleanup,path,FILE_READ)==0){
		test_zipfs_cycle_check(file_remove(cleanup)==0,cycle,"removes the mountpoint");
		file_unref(cleanup);
	}else if(created&&!mounted)
		test_zipfs_cycle_check(false,cycle,"reopens the mountpoint for cleanup");
}

static int test_drop_url(const char*url){
	file*root=NULL;
	int r;
	if((r=test_url_open(&root,url,FILE_READ))!=0)return r;
	r=filesystem_umount(root);
	file_unref(root);
	return r;
}

static void test_reclaim_now(void){
	(void)mm_direct_reclaim(SIZE_MAX/PAGE_SIZE,0);
	flush_workqueue(system_wq);
}

/* Memory pressure takes the unused URL mounts and leaves the used ones. */
static void test_zipfs_reclaim(void){
	file*held=NULL,*unused=NULL;
	char data[16];
	size_t done=0;
	test_reclaim_now();
	unsigned base=file_url_cached_sources();
	bool opened=!test_url_open(&held,"zip://[/usr/lib/race.zip]/hello.txt",FILE_READ)&&
		!test_url_open(&unused,"zip://[/usr/lib/stale.zip]/hello.txt",FILE_READ);
	if(unused)file_unref(unused);
	check(opened&&file_url_cached_sources()==base+2U,"zipfs: two URL mounts to reclaim from");
	test_reclaim_now();
	check(file_url_cached_sources()==base+1U,"zipfs: reclaim drops the unused URL mount");
	check(held&&!file_read(held,data,sizeof(data),&done)&&done==10,"zipfs: the mount in use is kept and readable");
	if(held)file_unref(held);
	test_reclaim_now();
	check(file_url_cached_sources()==base,"zipfs: reclaim drops it once unused");
}

static int test_zipfs_race_run(void*context){
	zipfs_race_worker*worker=context;
	char data[10];
	size_t done=0;
	int r;
	while(!__atomic_load_n(worker->go,__ATOMIC_ACQUIRE))task_msleep(1);
	__atomic_add_fetch(worker->active,1U,__ATOMIC_RELEASE);
	for(;;){
		if((r=file_set_pos(worker->handle,0))!=0)return r;
		done=0;
		if((r=file_read(worker->handle,data,sizeof(data),&done))!=0)return r;
		if(done!=sizeof(data)||memcmp(data,"hello zip\n",sizeof(data)))return EIO;
		if(__atomic_load_n(worker->stop,__ATOMIC_ACQUIRE))break;
		task_msleep(1);
	}
	if((r=file_set_pos(worker->handle,0))!=0)return r;
	done=0;
	if((r=file_read(worker->handle,data,sizeof(data),&done))!=0)return r;
	if(done!=sizeof(data)||memcmp(data,"hello zip\n",sizeof(data)))return EIO;
	file_unref(worker->handle),worker->handle=NULL;
	return 0;
}

static int test_zipfs_race_unmount_run(void*context){
	zipfs_race_unmount*unmount=context;
	int r;
	while(!__atomic_load_n(unmount->go,__ATOMIC_ACQUIRE))task_msleep(1);
	while(__atomic_load_n(unmount->active,__ATOMIC_ACQUIRE)<unmount->workers)
		task_msleep(1);
	r=filesystem_umount(unmount->root);
	__atomic_store_n(unmount->stop,1U,__ATOMIC_RELEASE);
	return r;
}

static bool test_zipfs_race(const char*root_url,const char*file_url){
	zipfs_race_worker workers[ZIPFS_RACE_WORKERS]={0};
	zipfs_race_unmount unmount={0};
	task*tasks[ZIPFS_RACE_WORKERS]={0},*unmount_task=NULL;
	file*root=NULL;
	unsigned go=0,active=0,stop=0,started=0;
	bool ok=false,unmounted=false;
	int first=0;
	if(test_url_open(&root,root_url,FILE_READ)!=0)goto done;
	for(unsigned index=0;index<ZIPFS_RACE_WORKERS;index++){
		workers[index].go=&go,workers[index].active=&active;
		workers[index].stop=&stop;
		if(test_url_open(&workers[index].handle,file_url,FILE_READ)!=0)goto done;
		if(!(tasks[index]=task_create_kernel_ex(
			"zipfs-race",test_zipfs_race_run,workers+index,
			TASK_PRIORITY_DEFAULT,false
		)))goto done;
		if(task_start(tasks[index])!=0){
			task_free(tasks[index]);
			tasks[index]=NULL;
			goto done;
		}
		started++;
	}
	unmount.root=root,unmount.go=&go,unmount.active=&active;
	unmount.stop=&stop,unmount.workers=ZIPFS_RACE_WORKERS;
	if(!(unmount_task=task_create_kernel_ex(
		"zipfs-unmount",test_zipfs_race_unmount_run,&unmount,
		TASK_PRIORITY_DEFAULT,false
	)))goto done;
	if(task_start(unmount_task)!=0){
		task_free(unmount_task);
		unmount_task=NULL;
		goto done;
	}
	__atomic_store_n(&go,1U,__ATOMIC_RELEASE);
	if(task_join(unmount_task,&first)!=0)goto done;
	unmount_task=NULL;
	unmounted=first==0;
	for(unsigned index=0;index<started;index++){
		int result=0;
		if(task_join(tasks[index],&result)!=0)goto done;
		tasks[index]=NULL;
		if(!first&&result)first=result;
	}
	ok=!first;
done:
	__atomic_store_n(&stop,1U,__ATOMIC_RELEASE);
	__atomic_store_n(&go,1U,__ATOMIC_RELEASE);
	if(unmount_task){
		int result;
		task_join(unmount_task,&result);
	}
	for(unsigned index=0;index<ZIPFS_RACE_WORKERS;index++){
		if(tasks[index]){
			int result;
			task_join(tasks[index],&result);
		}
		if(workers[index].handle)file_unref(workers[index].handle);
	}
	if(root&&!unmounted)filesystem_umount(root);
	if(root)file_unref(root);
	return ok;
}

void test_zipfs(void){
	static char long_target[PATH_MAX],long_result[PATH_MAX];
	zipfs_test_entry entries[]={
		{"hello.txt","hello zip\n",10,S_IFREG|0644,0,0,0,0},
		{"dir/","",0,S_IFDIR|0755,0,0,0,0},
		{"dir/nested.bin","nested",6,S_IFREG|0751,0,0,0,0},
		{"link","dir/nested.bin",14,S_IFLNK|0777,0,0,0,0},
		{"long-link",long_target,PATH_MAX-1,S_IFLNK|0777,0,0,0,0},
		{"made/child.txt","child",5,S_IFREG|0644,0,0,0,0},
		{"empty","",0,S_IFREG|0444,0,0,0,0},
		{"badcrc.txt","crc-data",8,S_IFREG|0644,0,0,0,1},
		{"deflate.bin","data",4,S_IFREG|0644,8,0,8,0},
		{"secret.txt","secret",6,S_IFREG|0600,8,1,8,0},
		{"/absolute","bad",3,S_IFREG|0444,0,0,0,0},
	};
	static const char*root_names[]={
		"badcrc.txt","deflate.bin","dir","empty","hello.txt","link","long-link","made","secret.txt"
	};
	static const char*dir_names[]={"nested.bin"};
	static const char*made_names[]={"child.txt"};
	static const char*const root_url="zip://[/usr/lib/pkg%5B1%5D.zip]/";
	static const char*const nested_url=
		"zip://[zip://[/usr/lib/wrapper%5B.zip]/inner.zip]/";
	static const char*const nested_file_url=
		"zip://[zip://[/usr/lib/wrapper%5B.zip]/inner.zip]/hello.txt";
	zipfs_test_buffer*inner=NULL,*wrapper=NULL,*broken=NULL;
	zipfs_test_entry wrapper_entry={"inner.zip",NULL,0,S_IFREG|0444,0,0,0,0};
	file*mountpoint=NULL,*hello=NULL,*hello2=NULL,*bad=NULL,*empty=NULL,*folder=NULL;
	file*link=NULL,*made=NULL,*root=NULL,*nested=NULL,*nested_root=NULL,*root2=NULL;
	file*backing=NULL,*recovered=NULL,*stale=NULL,*stale_root=NULL,*stale_backing=NULL;
	file*escaped=NULL;
	file_times times,before,after;
	file_metadata metadata;
	static char path[FILE_PATH_MAX],data[32],target[FILE_PATH_MAX];
	uintptr_t map=0;
	off_t pos=-1;
	size_t done=0,size=0,used=0;
	int r=0;
	if(!(inner=malloc(sizeof(*inner)))||!(wrapper=malloc(sizeof(*wrapper)))||
		!(broken=malloc(sizeof(*broken)))){
		check(false,"zipfs: allocate test fixtures");
		goto out;
	}
	memset(long_target,'x',sizeof(long_target)-1);
	long_target[sizeof(long_target)-1]=0;
	test_build_zip(inner,entries,sizeof(entries)/sizeof(entries[0]));
	wrapper_entry.data=inner->data,wrapper_entry.size=inner->size;
	test_build_zip(wrapper,&wrapper_entry,1);
	if(file_open(NULL,&mountpoint,"/usr/lib",FILE_READ)!=0){
		check(false,"zipfs: open the tmpfs mount point");
		goto out;
	}
	if(filesystem_mount(mountpoint,"tmpfs","zipfs",NULL,NULL)!=0){
		check(false,"zipfs: mount the fixture tmpfs");
		goto out;
	}
	memcpy(broken->data,inner->data,inner->size),broken->size=inner->size;
	broken->data[broken->size-22U]^=0xffU;
	r=test_write_file("/usr/lib/pkg[1].zip",inner->data,inner->size);
	r=r?:test_write_file("/usr/lib/wrapper[.zip",wrapper->data,wrapper->size);
	r=r?:test_write_file("/usr/lib/broken.zip",broken->data,broken->size);
	r=r?:test_write_file("/usr/lib/stale.zip",inner->data,inner->size);
	r=r?:test_write_file("/usr/lib/race.zip",inner->data,inner->size);
	r=r?:test_write_file("/usr/lib/mix%[].zip",inner->data,inner->size);
	check(r==0,"zipfs: write the STORE fixtures");
	if(r)goto out;
	test_zipfs_reclaim();
	test_zipfs_mount_cycle("/usr/lib/zipfs-remount-1","initial mount");
	test_zipfs_mount_cycle("/usr/lib/zipfs-remount-2","first remount");
	test_zipfs_mount_cycle("/usr/lib/zipfs-remount-3","second remount");
	check(test_open_error("zip://[/usr/lib/broken.zip]/x",FILE_READ,EINVAL)&&
		test_open_error("zip://[/usr/lib/broken.zip]/x",FILE_READ,EINVAL),
		"zipfs: failed mounts leave no reusable state");
	r=test_write_file("/usr/lib/broken.zip",inner->data,inner->size);
	r=r?:test_url_open(&recovered,"zip://[/usr/lib/broken.zip]/hello.txt",FILE_READ);
	check(r==0,"zipfs: remount after a failed mount");
	if(!r){
		check(file_read(recovered,data,sizeof(data),&done)==0&&done==10,
			"zipfs: a repaired source mounts cleanly");
		file_unref(recovered),recovered=NULL;
		check(test_drop_url("zip://[/usr/lib/broken.zip]/")==0,
			"zipfs: release the repaired source");
	}
	r=test_build_duplicate_zip(broken);
	r=r?:test_write_file("/usr/lib/slow.zip",broken->data,broken->size);
	check(r==0,"zipfs: write the slow-cleanup fixture");
	if(r)goto out;
	check(test_open_error("zip://[/usr/lib/slow.zip]/x",FILE_READ,EINVAL),
		"zipfs: a duplicate entry fails after indexing");
	r=test_write_file("/usr/lib/slow.zip",inner->data,inner->size);
	r=r?:test_url_open(&recovered,"zip://[/usr/lib/slow.zip]/hello.txt",FILE_READ);
	check(r==0,"zipfs: remount after slow failed-mount cleanup");
	if(!r){
		check(file_read(recovered,data,sizeof(data),&done)==0&&done==10,
			"zipfs: the repaired slow source mounts cleanly");
		file_unref(recovered),recovered=NULL;
		check(test_drop_url("zip://[/usr/lib/slow.zip]/")==0,
			"zipfs: release the repaired slow source");
	}
	r=test_url_open(&hello,"zip://[/usr/lib/pkg%5B1%5D.zip]/hello.txt",FILE_READ);
	check(r==0,"zipfs: open a STORE entry through a path URL");
	if(r){
		log_error("zipfs URL open: %s",strerror(r));
		goto out;
	}
	check(file_get_size(hello,&size)==0&&size==10,"zipfs: report the stored size");
	check(file_get_mode(hello)==(S_IFREG|0444),"zipfs: clear write bits from the Unix mode");
	check(!strcmp(hello->fs->source_name,"zip://[/usr/lib/pkg%5B1%5D.zip]"),
		"zipfs: escape the canonical source name");
	if(test_url_open(&escaped,"zip://[/usr/lib/mix%25%5B%5D.zip]/hello.txt",FILE_READ)==0){
		check(!strcmp(escaped->fs->source_name,
			"zip://[/usr/lib/mix%25%5B%5D.zip]"),
			"zipfs: escape percent and both source-name brackets");
		file_unref(escaped),escaped=NULL;
		check(test_drop_url("zip://[/usr/lib/mix%25%5B%5D.zip]/")==0,
			"zipfs: release the escaped source name");
	}else check(false,"zipfs: open a source name needing all escapes");
	check(file_get_times(hello,&times)==0&&times.modify==ZIPFS_TEST_TIME&&
		times.access==ZIPFS_TEST_TIME&&times.change==ZIPFS_TEST_TIME,
		"zipfs: expose the DOS modification time as UTC");
	check(file_get_pos(hello,&pos)==0&&pos==0,"zipfs: a new handle starts at zero");
	check(file_set_pos(hello,6)==0,"zipfs: seek inside a stored entry");
	check(file_read(hello,data,4,&done)==0&&done==4&&!memcmp(data,"zip\n",4),
		"zipfs: read after a seek");
	check(file_read(hello,data,1,&done)==0&&done==0,"zipfs: read at the entry end");
	check(file_map(hello,&map,0,1,FILE_READ)==ENOTSUP,"zipfs: mmap is unsupported");
	if(test_url_open(&hello2,"zip://[/usr/lib/pkg%5B1%5D.zip]/hello.txt",FILE_READ)!=0){
		check(false,"zipfs: reopen the cached URL");
		goto out;
	}
	check(hello2->fs==hello->fs&&hello2->ino==hello->ino,
		"zipfs: URL cache reuses the mount and stable inode");
	if(test_url_open(&root,root_url,FILE_READ)!=0){
		check(false,"zipfs: open the archive root");
		goto out;
	}
	perm_cred root_cred={.uid=0},user_cred={.uid=1000,.gid=1000};
	check(file_permission_cred(root,&user_cred,PERM_WRITE)==EROFS&&
		file_permission_cred(root,&user_cred,PERM_EXEC|PERM_CHDIR)==EROFS,
		"zipfs: a non-root caller cannot write or search an archive root");
	check(file_permission_cred(root,&root_cred,PERM_WRITE)==EROFS&&
		file_permission_cred(root,&root_cred,PERM_EXEC|PERM_CHDIR)==0,
		"zipfs: root still cannot write an archive root but can search it");
	check(test_listing(root,root_names,sizeof(root_names)/sizeof(root_names[0])),
		"zipfs: readdir returns sorted synthetic and explicit entries");
	check(test_listing(root,root_names,sizeof(root_names)/sizeof(root_names[0])),
		"zipfs: repeated readdir is stable");
	if(test_url_open(&folder,"zip://[/usr/lib/pkg%5B1%5D.zip]/dir",FILE_READ)!=0){
		check(false,"zipfs: open an explicit directory");
		goto out;
	}
	check(file_get_mode(folder)==(S_IFDIR|0555)&&test_listing(folder,dir_names,1),
		"zipfs: an explicit directory has mode and entries");
	check(file_permission_cred(folder,&user_cred,PERM_WRITE|PERM_EXEC)==EROFS,
		"zipfs: a non-root caller cannot write or delete through a ZIP folder");
	if(test_url_open(&made,"zip://[/usr/lib/pkg%5B1%5D.zip]/made",FILE_READ)!=0){
		check(false,"zipfs: open a synthetic directory");
		goto out;
	}
	check(file_get_mode(made)==(S_IFDIR|0555)&&file_get_times(made,&times)==0&&
		!times.modify&&!times.access&&!times.change&&test_listing(made,made_names,1),
		"zipfs: a synthetic directory has no invented timestamp");
	if(test_url_open(&link,"zip://[/usr/lib/pkg%5B1%5D.zip]/link",FILE_PATH|FILE_NOFOLLOW)!=0){
		check(false,"zipfs: open a symlink without following it");
		goto out;
	}
	check(link->type==FILE_SYMLINK&&file_get_mode(link)==(S_IFLNK|0777)&&
		file_readlink(link,target,sizeof(target),&used)==0&&used==14&&
		!memcmp(target,"dir/nested.bin",14),"zipfs: return the symlink target");
	file_unref(link),link=NULL;
	if(test_url_open(&link,"zip://[/usr/lib/pkg%5B1%5D.zip]/long-link",
		FILE_PATH|FILE_NOFOLLOW)!=0){
		check(false,"zipfs: open a long symlink without following it");
		goto out;
	}
	check(file_readlink(link,long_result,1,&used)==0&&used==1&&
		long_result[0]=='x',
		"zipfs: read a PATH_MAX target into a short buffer");
	check(file_readlink(link,long_result,sizeof(long_result),&used)==0&&
		used==PATH_MAX-1&&
		!memcmp(long_result,long_target,PATH_MAX-1),
		"zipfs: return a complete PATH_MAX symlink target");
	file_unref(link),link=NULL;
	if(test_url_open(&link,"zip://[/usr/lib/pkg%5B1%5D.zip]/link",FILE_READ)!=0){
		check(false,"zipfs: follow a symlink inside the archive");
		goto out;
	}
	check(file_read(link,data,sizeof(data),&done)==0&&done==6&&!memcmp(data,"nested",6),
		"zipfs: a relative symlink resolves inside the archive");
	if(test_url_open(&empty,"zip://[/usr/lib/pkg%5B1%5D.zip]/empty",FILE_READ)!=0){
		check(false,"zipfs: open an empty entry");
		goto out;
	}
	check(file_read(empty,data,sizeof(data),&done)==0&&done==0,
		"zipfs: an empty entry reads at EOF");
	check(test_url_open(&bad,"zip://[/usr/lib/pkg%5B1%5D.zip]/badcrc.txt",FILE_READ)==0&&bad,
		"zipfs: open an entry with a bad CRC");
	if(bad){
		check(file_read(bad,data,8,&done)==0&&done==8,"zipfs: return bytes before CRC validation");
		check(file_read(bad,data,1,&done)==EIO,"zipfs: reject a bad CRC at EOF");
	}
	check(test_open_error("zip://[/usr/lib/pkg%5B1%5D.zip]/deflate.bin",FILE_READ,ENOTSUP),
		"zipfs: pending DEFLATE support reports ENOTSUP");
	check(test_open_error("zip://[/usr/lib/pkg%5B1%5D.zip]/secret.txt",FILE_READ,ENOKEY),
		"zipfs: encrypted entries report ENOKEY");
	check(test_open_error("zip://[/usr/lib/pkg%5B1%5D.zip]/hello.txt",FILE_WRITE,EROFS),
		"zipfs: the mounted URL is read only");
	check(test_open_error("zip://[/usr/lib/bad%20name.zip]/x",FILE_READ,EINVAL)&&
		test_open_error("zip://[/usr/lib/pkg[1.zip]/x",FILE_READ,EINVAL)&&
		test_open_error("zip://[usr/lib/pkg.zip]/x",FILE_READ,EINVAL),
		"zipfs: reject unknown escapes and unpaired brackets");
	r=test_url_open(&nested,nested_file_url,FILE_READ);
	check(r==0,"zipfs: open through a nested ZIP URL");
	if(r==0){
		check(file_read(nested,data,sizeof(data),&done)==0&&done==10&&
			!memcmp(data,"hello zip\n",10),"zipfs: read through a nested ZIP URL");
		check(nested->fs!=hello->fs,"zipfs: nested source has its own filesystem");
	}
	if(test_url_open(&nested_root,nested_url,FILE_READ)!=0){
		check(false,"zipfs: open the nested archive root");
		goto out;
	}
	check(filesystem_umount(nested_root)==0,"zipfs: unmount the nested archive URL");
	file_unref(nested_root),nested_root=NULL;
	if(nested)file_unref(nested),nested=NULL;
	check(test_drop_url("zip://[/usr/lib/wrapper%5B.zip]/")==0,
		"zipfs: release the archive used as the nested source");
	check(filesystem_umount(root)==0,"zipfs: unmount the first URL mount");
	file_unref(root),root=NULL;
	check(file_set_pos(hello,0)==0&&file_read(hello,data,10,&done)==0&&done==10,
		"zipfs: an open file keeps its filesystem alive after URL unmount");
	file_unref(hello2),hello2=NULL;
	if(test_url_open(&stale,"zip://[/usr/lib/stale.zip]/hello.txt",FILE_READ)!=0||
		test_url_open(&stale_root,"zip://[/usr/lib/stale.zip]/",FILE_READ)!=0||
		file_open(NULL,&stale_backing,"/usr/lib/stale.zip",FILE_RW)!=0){
		check(false,"zipfs: prepare the same-size mutation fixture");
		goto out;
	}
	check(file_get_times(stale_backing,&before)==0&&
		file_pwrite(stale_backing,0,inner->data,1)==0&&
		file_get_size(stale_backing,&size)==0&&size==inner->size,
		"zipfs: rewrite the backing without changing its size");
	memzero(&metadata,sizeof(metadata));
	metadata.fields=FILE_METADATA_MODIFY;
	metadata.times.modify=before.modify;
	metadata.times.modify_nsec=before.modify_nsec;
	check(file_set_metadata(stale_backing,&metadata)==0&&
		file_get_times(stale_backing,&after)==0&&
		after.modify==before.modify&&after.modify_nsec==before.modify_nsec&&
		(after.change!=before.change||after.change_nsec!=before.change_nsec),
		"zipfs: restore mtime after changing backing ctime");
	check(file_set_pos(stale,0)==ESTALE,
		"zipfs: detect a same-size rewrite that preserves mtime");
	check(filesystem_umount(stale_root)==0,"zipfs: unmount the modified archive");
	file_unref(stale_root),stale_root=NULL;
	file_unref(stale_backing),stale_backing=NULL;
	file_unref(stale),stale=NULL;
	check(test_zipfs_race(
		"zip://[/usr/lib/race.zip]/",
		"zip://[/usr/lib/race.zip]/hello.txt"
	),
		"zipfs: concurrent readers close safely while the URL unmounts");
	r=test_url_open(&hello2,"zip://[/usr/lib/pkg%5B1%5D.zip]/hello.txt",FILE_READ);
	check(r==0&&hello2->fs!=hello->fs,"zipfs: the next access mounts a fresh URL instance");
	if(r)goto out;
	if(test_url_open(&root2,root_url,FILE_READ)!=0){
		check(false,"zipfs: open the remounted archive root");
		goto out;
	}
	if(file_open(NULL,&backing,"/usr/lib/pkg[1].zip",FILE_RW)!=0){
		check(false,"zipfs: open the backing file for mutation");
		goto out;
	}
	check(file_truncate(backing,1)==0,"zipfs: alter the URL backing file");
	check(file_set_pos(hello2,0)==ESTALE,"zipfs: detect a stale open entry");
	check(file_readdir(root2,&(size_t){0},path,sizeof(path))==ESTALE,
		"zipfs: detect stale directory state");
	check(test_open_error("zip://[/usr/lib/pkg%5B1%5D.zip]/hello.txt",FILE_READ,ESTALE),
		"zipfs: refuse a fresh lookup on stale backing");
	check(test_open_error("zip://[/usr/lib/pkg%5B1%5D.zip]/hello.txt",FILE_READ,ESTALE)&&
		test_open_error("zip://[/usr/lib/pkg%5B1%5D.zip]/hello.txt",FILE_READ,ESTALE),
		"zipfs: repeated malformed input does not recreate leaked state");
out:
	if(stale_backing)file_unref(stale_backing);
	if(stale_root)filesystem_umount(stale_root);
	if(stale_root)file_unref(stale_root);
	if(stale)file_unref(stale);
	if(escaped)file_unref(escaped);
	if(recovered)file_unref(recovered);
	if(backing)file_unref(backing);
	if(nested_root){
		filesystem_umount(nested_root);
		file_unref(nested_root);
	}
	if(nested)file_unref(nested);
	if(root2)filesystem_umount(root2);
	if(root)filesystem_umount(root);
	if(bad)file_unref(bad);
	if(empty)file_unref(empty);
	if(link)file_unref(link);
	if(made)file_unref(made);
	if(folder)file_unref(folder);
	if(root2)file_unref(root2);
	if(root)file_unref(root);
	if(hello2)file_unref(hello2);
	if(hello)file_unref(hello);
	if(mountpoint){
		filesystem_umount(mountpoint);
		file_unref(mountpoint);
	}
	free(wrapper);
	free(broken);
	free(inner);
}
