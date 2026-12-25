/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "fs-core-selftest-private.h"
#include <kernel/task/task-api.h>
#include <kernel/task/signal.h>
#include <kernel/fs/tmpfs.h>

void test_tmpfs_wide_offset(void){
	file*mount=NULL,*fo=NULL;
	int low_read;
	size_t narrowed=0,wrote=0,read_length=99;
	unsigned char value=0;
	uint64_t wide=UINT64_C(0x100000007);
	bool ok=tmpfs_offset_to_size(UINT32_MAX,UINT32_MAX,&narrowed)==0&&
		narrowed==UINT32_MAX;
	check(ok,"wide-offset guard accepts the largest simulated 32-bit offset");
	if(ok)log_info("wide-offset: PASS guard accepts largest 32-bit offset");
	ok=tmpfs_offset_to_size(wide,UINT32_MAX,&narrowed)==EOVERFLOW;
	check(ok,
		"wide-offset guard rejects a simulated 32-bit truncating offset");
	if(ok)log_info("wide-offset: PASS guard rejects truncating offset");
	ok=tmpfs_offset_range_to_size(UINT32_MAX,1,UINT32_MAX,&narrowed)==0&&
		narrowed==UINT32_MAX;
	check(ok,
		"wide-offset range accepts the final addressable byte");
	if(ok)log_info("wide-offset: PASS range accepts final addressable byte");
	ok=tmpfs_offset_range_to_size(UINT32_MAX-1,2,UINT32_MAX,&narrowed)==0&&
		narrowed==UINT32_MAX-1;
	check(ok,
		"wide-offset range accepts the final two addressable bytes");
	if(ok)log_info("wide-offset: PASS range accepts final two addressable bytes");
	ok=tmpfs_offset_range_to_size(UINT32_MAX,2,UINT32_MAX,&narrowed)==EFBIG;
	check(ok,
		"wide-offset range rejects a simulated 32-bit crossing read");
	if(ok)log_info("wide-offset: PASS range rejects crossing read");
	ok=tmpfs_write_range_to_size(UINT32_MAX-1,1,UINT32_MAX,&narrowed)==0&&
		narrowed==UINT32_MAX-1;
	check(ok,"wide-offset write path accepts the final addressable byte");
	if(ok)log_info("wide-offset: PASS write accepts final addressable byte");
	ok=tmpfs_write_range_to_size(UINT32_MAX,1,UINT32_MAX,&narrowed)==EFBIG;
	check(ok,"wide-offset write path rejects an overflowing final offset");
	if(ok)log_info("wide-offset: PASS write rejects overflowing final offset");
	ok=tmpfs_read_range_to_size(UINT32_MAX,4,UINT32_MAX,UINT32_MAX,
		&narrowed,&read_length)==0&&read_length==0;
	check(ok,"wide-offset read path returns EOF at the final offset");
	if(ok)log_info("wide-offset: PASS read path returns EOF at final offset");
	ok=tmpfs_read_range_to_size(UINT32_MAX-1,4,UINT32_MAX,UINT32_MAX,
		&narrowed,&read_length)==0&&read_length==1;
	check(ok,"wide-offset read path clips a final one-byte short read");
	if(ok)log_info("wide-offset: PASS read path clips final one-byte short read");
	if(sizeof(size_t)>=sizeof(uint64_t))return;
	if(file_open(NULL,&mount,"/usr/lib",FILE_READ)!=0){
		check(false,"wide-offset: open a mount point");
		return;
	}
	if(filesystem_mount(mount,"tmpfs","wide-offset",NULL,NULL)!=0){
		check(false,"wide-offset: mount tmpfs");
		file_unref(mount);
		return;
	}
	if(file_open(NULL,&fo,"/usr/lib/wide",FILE_RW|FILE_CREATE)!=0){
		check(false,"wide-offset: create a file");
		goto done;
	}
	check(file_truncate(fo,wide)==0,"wide-offset: truncate beyond 4 GiB");
	check(file_get_size64(fo,&wide)==0&&wide==UINT64_C(0x100000007),
		"wide-offset: retain the 64-bit file size");
	wide=UINT64_C(0x100000007);
	check(file_set_pos(fo,wide)==0,"wide-offset: seek to the large position");
	wrote=0;
	check(file_write(fo,"x",1,&wrote)==EOVERFLOW&&!wrote,
		"wide-offset: reject write beyond the native address range");
	low_read=file_pread(fo,7,&value,1);
	check(low_read==0,"wide-offset: low-offset read remains supported");
	check(low_read==0&&value==0,
		"wide-offset: rejected write does not wrap to offset seven");
	check(file_set_pos(fo,UINT32_MAX)==0,
		"wide-offset: seek to the final native offset");
	wrote=0;
	check(file_write(fo,"x",1,&wrote)==EFBIG&&!wrote,
		"wide-offset: reject a write ending beyond the native range");
done:
	if(fo)file_unref(fo);
	check(filesystem_umount(mount)==0,"wide-offset: unmount tmpfs");
	file_unref(mount);
}

/*
 * A tmpfs file large enough to span several pages, filled with a pattern that
 * makes a page landing in the wrong place obvious. The node holds its data as
 * a list of pages, so everything interesting happens at the boundaries.
 */
void test_tmpfs_large(void){
	file*dir=NULL,*fo=NULL;
	size_t i,n=0,size=0,len=9*PAGE_SIZE+123;
	unsigned char*buff;
	bool ok=true;
	if(file_open(NULL,&dir,"/usr/lib",FILE_READ)!=0){
		check(false,"large: open a mount point");
		return;
	}
	if(filesystem_mount(dir,"tmpfs","big",NULL,NULL)!=0){
		check(false,"large: mount a tmpfs");
		file_unref(dir);
		return;
	}
	if(!(buff=malloc(PAGE_SIZE))){
		check(false,"large: allocate a transfer buffer");
		goto done;
	}
	if(file_open(NULL,&fo,"/usr/lib/big.bin",FILE_RW|FILE_CREATE)!=0){
		check(false,"large: create the file");
		free(buff);
		goto done;
	}
	// write it a page at a time, each page carrying its own index
	for(i=0;i*PAGE_SIZE<len;i++){
		size_t chunk=MIN(PAGE_SIZE,len-i*PAGE_SIZE);
		memset(buff,(int)(i+1),chunk);
		if(file_write(fo,buff,chunk,&n)!=0||n!=chunk)ok=false;
	}
	check(ok,"write a file across several pages");
	check(file_get_size(fo,&size)==0&&size==len,"the size covers every page");
	// and read it back the same way
	ok=true;
	check(file_set_pos(fo,0)==0,"large: seek back");
	for(i=0;i*PAGE_SIZE<len;i++){
		size_t j,chunk=MIN(PAGE_SIZE,len-i*PAGE_SIZE);
		memzero(buff,PAGE_SIZE);
		if(file_read(fo,buff,chunk,&n)!=0||n!=chunk){
			ok=false;
			break;
		}
		for(j=0;j<chunk;j++)if(buff[j]!=(unsigned char)(i+1))ok=false;
	}
	check(ok,"every page reads back what was written to it");
	/*
	 * A read that straddles a page boundary is the case a per page loop
	 * gets wrong, so ask for one explicitly.
	 */
	memzero(buff,PAGE_SIZE);
	check(file_pread(fo,PAGE_SIZE-8,buff,16)==0,"read across a page boundary");
	ok=true;
	for(i=0;i<8;i++)if(buff[i]!=1)ok=false;
	for(i=8;i<16;i++)if(buff[i]!=2)ok=false;
	check(ok,"a straddling read takes bytes from both pages");
	// the same for a write
	memset(buff,0xEE,16);
	check(file_pwrite(fo,2*PAGE_SIZE-8,buff,16)==0,"write across a page boundary");
	memzero(buff,PAGE_SIZE);
	check(file_pread(fo,2*PAGE_SIZE-8,buff,16)==0,"read the straddling write back");
	ok=true;
	for(i=0;i<16;i++)if(buff[i]!=0xEE)ok=false;
	check(ok,"a straddling write lands in both pages");
	// reading past the end returns nothing rather than stale memory
	check(file_set_pos(fo,(off_t)len)==0,"seek to the end");
	n=1;
	check(file_read(fo,buff,16,&n)==0&&n==0,"a read at the end returns no bytes");
	// truncating to zero has to release every page
	check(file_truncate(fo,0)==0,"truncate the whole file away");
	check(file_get_size(fo,&size)==0&&size==0,"the file is empty again");
	free(buff);
	if(file_remove(fo)!=0)check(false,"large: remove the file");
	file_unref(fo);
	done:
	check(filesystem_umount(dir)==0,"large: unmount");
	file_unref(dir);
}

// many entries in one directory, and paths nested more deeply than one level
void test_tmpfs_many(void){
	file*dir=NULL,*fo=NULL,*cur=NULL;
	char name[FILE_NAME_MAX],path[256];
	size_t i,n=0,found=0;
	bool ok=true;
	if(file_open(NULL,&dir,"/usr/lib",FILE_READ)!=0){
		check(false,"many: open a mount point");
		return;
	}
	if(filesystem_mount(dir,"tmpfs","many",NULL,NULL)!=0){
		check(false,"many: mount a tmpfs");
		file_unref(dir);
		return;
	}
	// a directory with more entries than a single readdir batch
	for(i=0;i<32;i++){
		snprintf(path,sizeof(path),"/usr/lib/f%"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_RW|FILE_CREATE)!=0){
			ok=false;
			break;
		}
		if(file_write(fo,&i,sizeof(i),&n)!=0||n!=sizeof(i))ok=false;
		file_unref(fo),fo=NULL;
	}
	check(ok,"create many files in one directory");
	if(file_open(NULL,&cur,"/usr/lib",FILE_READ)==0){
		size_t pos=0;
		for(i=0;i<64;i++){
			if(file_readdir(cur,&pos,name,sizeof(name))!=0)break;
			found++;
		}
		file_unref(cur),cur=NULL;
	}
	check(found==32,"readdir lists every one of them");
	// each has to still hold its own value, so no two share a node
	ok=true;
	for(i=0;i<32;i++){
		size_t v=~(size_t)0;
		snprintf(path,sizeof(path),"/usr/lib/f%"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_READ)!=0){
			ok=false;
			break;
		}
		if(file_read(fo,&v,sizeof(v),&n)!=0||n!=sizeof(v)||v!=i)ok=false;
		file_unref(fo),fo=NULL;
	}
	check(ok,"every file kept its own contents");
	// four levels of nesting, created one at a time
	ok=true;
	for(i=1;i<=4;i++){
		size_t j;
		path[0]=0;
		strncat(path,"/usr/lib",sizeof(path)-1);
		for(j=0;j<i;j++)strncat(path,"/d",sizeof(path)-strlen(path)-1);
		if(file_open(NULL,&cur,path,FILE_READ|FILE_CREATE|FILE_DIR)!=0){
			ok=false;
			break;
		}
		file_unref(cur),cur=NULL;
	}
	check(ok,"create a deeply nested path one level at a time");
	check(
		file_open(NULL,&fo,"/usr/lib/d/d/d/d/leaf",FILE_RW|FILE_CREATE)==0,
		"create a file at the bottom of it"
	);
	if(fo){
		check(file_write(fo,"leaf",4,&n)==0&&n==4,"write to the deep file");
		file_unref(fo),fo=NULL;
	}
	// and resolving the same path again has to find it
	check(file_open(NULL,&fo,"/usr/lib/d/d/d/d/leaf",FILE_READ)==0,"resolve the deep path again");
	if(fo)file_unref(fo),fo=NULL;
	check(file_open(NULL,&fo,"/usr/lib/d/d/d/nosuch/leaf",FILE_READ)!=0,"a wrong deep path is not found");
	if(fo)file_unref(fo),fo=NULL;
	check(filesystem_umount(dir)==0,"many: unmount");
	file_unref(dir);
}

/*
 * A directory big enough that tmpfs switches it from a linear scan to a name
 * hash, and big enough that a readdir restarting from the head every call
 * would be visibly quadratic. Both of those thresholds are internal to the
 * driver, so this drives it from the outside and checks the behaviour is
 * unchanged: every name still resolves, the listing is complete and holds no
 * duplicates, and removal takes entries back out of the hash as well as the
 * list.
 */
void test_tmpfs_large_dir(void){
	file*dir=NULL,*fo=NULL,*cur=NULL;
	char name[FILE_NAME_MAX],path[256];
	size_t i,found=0;
	bool ok=true,dup=false;
	// one bit per entry, to catch a listing that repeats or skips one
	uint64_t seen=0;
	if(file_open(NULL,&dir,"/usr/lib",FILE_READ)!=0){
		check(false,"large dir: open a mount point");
		return;
	}
	if(filesystem_mount(dir,"tmpfs","bigdir",NULL,NULL)!=0){
		check(false,"large dir: mount a tmpfs");
		file_unref(dir);
		return;
	}
	// past the point where the driver builds a hash, and past one growth
	for(i=0;i<64;i++){
		snprintf(path,sizeof(path),"/usr/lib/e%02"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_RW|FILE_CREATE)!=0){
			ok=false;
			break;
		}
		file_unref(fo),fo=NULL;
	}
	check(ok,"create enough entries to need a hash");
	// every one of them still resolves by name
	ok=true;
	for(i=0;i<64;i++){
		snprintf(path,sizeof(path),"/usr/lib/e%02"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_READ)!=0){
			ok=false;
			break;
		}
		file_unref(fo),fo=NULL;
	}
	check(ok,"every name resolves through the hash");
	check(file_open(NULL,&fo,"/usr/lib/e99",FILE_READ)!=0,"a name that is not there is not found");
	if(fo)file_unref(fo),fo=NULL;
	// the listing has to be complete and free of repeats
	if(file_open(NULL,&cur,"/usr/lib",FILE_READ)==0){
		size_t pos=0;
		for(i=0;i<256;i++){
			unsigned idx;
			if(file_readdir(cur,&pos,name,sizeof(name))!=0)break;
			found++;
			if(name[0]!='e')continue;
			idx=(unsigned)((name[1]-'0')*10+(name[2]-'0'));
			if(idx>=64)continue;
			if(seen&(UL(1)<<idx))dup=true;
			seen|=UL(1)<<idx;
		}
		file_unref(cur),cur=NULL;
	}
	check(found==64,"the listing holds every entry exactly once");
	check(!dup,"and repeats none of them");
	check(seen==UINT64_MAX,"and covers the whole range of names");
	/*
	 * Removing has to take an entry out of the hash as well as the list,
	 * or a stale chain entry would keep answering lookups for a node that
	 * has gone.
	 */
	for(i=0;i<32;i++){
		snprintf(path,sizeof(path),"/usr/lib/e%02"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_RW)!=0)continue;
		file_remove(fo);
		file_unref(fo),fo=NULL;
	}
	ok=true;
	for(i=0;i<32;i++){
		snprintf(path,sizeof(path),"/usr/lib/e%02"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_READ)==0){
			ok=false;
			file_unref(fo),fo=NULL;
		}
	}
	check(ok,"a removed entry stops being found");
	ok=true;
	for(i=32;i<64;i++){
		snprintf(path,sizeof(path),"/usr/lib/e%02"FMT_S,i);
		if(file_open(NULL,&fo,path,FILE_READ)!=0){
			ok=false;
			break;
		}
		file_unref(fo),fo=NULL;
	}
	check(ok,"the survivors are all still there");
	// and the listing agrees
	found=0;
	if(file_open(NULL,&cur,"/usr/lib",FILE_READ)==0){
		size_t pos=0;
		for(i=0;i<256;i++){
			if(file_readdir(cur,&pos,name,sizeof(name))!=0)break;
			found++;
		}
		file_unref(cur),cur=NULL;
	}
	check(found==32,"the listing shrank with the directory");
	check(filesystem_umount(dir)==0,"large dir: unmount");
	file_unref(dir);
}

void test_tmpfs_rename_cycle(void){
	file*dir=NULL,*outer=NULL,*inner=NULL,*source=NULL;
	if(file_open(NULL,&dir,"/usr/lib",FILE_READ)!=0){
		check(false,"cycle: open a mount point");
		return;
	}
	if(filesystem_mount(dir,"tmpfs","cycle",NULL,NULL)!=0){
		check(false,"cycle: mount tmpfs");
		file_unref(dir);
		return;
	}
	if(file_open(NULL,&outer,"/usr/lib/outer",FILE_READ|FILE_CREATE|FILE_DIR)!=0||
		file_open(NULL,&inner,"/usr/lib/outer/inner",FILE_READ|FILE_CREATE|FILE_DIR)!=0||
		file_open(NULL,&source,"/usr/lib/outer",FILE_READ|FILE_PATH)!=0){
		check(false,"cycle: create the directory chain");
		goto done;
	}
	check(file_rename(source,inner,"moved")==EINVAL,
		"tmpfs refuses to rename a directory into its descendant");
	file_unref(source),source=NULL;
	check(file_open(NULL,&source,"/usr/lib/outer",FILE_READ|FILE_DIR)==0,
		"the directory remains reachable after a refused rename");
done:
	if(source)file_unref(source);
	if(inner)file_unref(inner);
	if(outer)file_unref(outer);
	check(filesystem_umount(dir)==0,"cycle: unmount tmpfs");
	file_unref(dir);
}

typedef struct tmpfs_remove_case{
	file*fo;
	volatile bool*go;
	int result;
}tmpfs_remove_case;

static int tmpfs_remove_worker(void*arg){
	tmpfs_remove_case*test=arg;
	while(!__atomic_load_n(test->go,__ATOMIC_ACQUIRE))task_yield();
	test->result=file_remove(test->fo);
	file_unref(test->fo),test->fo=NULL;
	return test->result;
}

void test_tmpfs_remove_race(void){
	file*mount=NULL;
	task*threads[8]={0};
	bool mounted=false;
	if(file_open(NULL,&mount,"/usr/lib",FILE_READ)!=0){
		check(false,"remove race: open a mount point");
		return;
	}
	if(filesystem_mount(mount,"tmpfs","remove-race",NULL,NULL)!=0){
		check(false,"remove race: mount tmpfs");
		file_unref(mount);
		return;
	}
	mounted=true;
	bool valid=true;
	for(unsigned round=0;round<256&&valid;round++){
		char path[64];
		file*handles[8]={0};
		volatile bool go=false;
		tmpfs_remove_case cases[8]={0};
		int results[8]={0};
		bool started[8]={false,false,false,false,false,false,false,false};
		snprintf(path,sizeof(path),"/usr/lib/file-%u",round);
		if(file_open(NULL,&handles[0],path,FILE_READ|FILE_CREATE)!=0){
			valid=false;
		}else for(unsigned i=1;i<8;i++)
			if(file_open(NULL,&handles[i],path,FILE_READ)!=0){
				valid=false;
				break;
			}
		if(valid)for(unsigned i=0;i<8;i++){
			cases[i].fo=handles[i],handles[i]=NULL,cases[i].go=&go;
			threads[i]=task_create_kernel_ex("tmpfs-remove-race",
				tmpfs_remove_worker,&cases[i],TASK_PRIORITY_DEFAULT,false);
			if(!threads[i]||!(threads[i]->signals=signal_state_new())){
				valid=false;
				break;
			}
			if(task_start(threads[i])!=0){
				task_free(threads[i]),threads[i]=NULL;
				valid=false;
				break;
			}
			started[i]=true;
		}
		__atomic_store_n(&go,true,__ATOMIC_RELEASE);
		unsigned removed=0,gone=0;
		for(unsigned i=0;i<8;i++){
			if(threads[i]&&started[i]){
				if(task_join(threads[i],&results[i])!=0)valid=false;
				threads[i]=NULL;
			}else if(threads[i])task_free(threads[i]),threads[i]=NULL;
			if(cases[i].fo)file_unref(cases[i].fo),cases[i].fo=NULL;
			if(handles[i])file_unref(handles[i]),handles[i]=NULL;
			if(results[i]==0)removed++;
			else if(results[i]==ENOENT)gone++;
			else valid=false;
		}
		if(removed!=1||gone!=7)valid=false;
	}
	check(valid,"concurrent unlink of one tmpfs file cannot dereference a detached parent");
	check(mounted&&filesystem_umount(mount)==0,"remove race: unmount tmpfs");
	file_unref(mount);
}

void test_tmpfs_size_limit(void){
	file*mount=NULL,*fo=NULL;
	size_t wrote=0,size=0;
	bool mounted=false;
	if(file_open(NULL,&mount,"/usr/lib",FILE_READ)!=0){
		check(false,"size limit: open a mount point");
		return;
	}
	check(filesystem_mount_ex(mount,"tmpfs","unsupported",NULL,0,
		"mode=0755",NULL)==EOPNOTSUPP,
		"size limit: preserve unsupported option errors");
	if(filesystem_mount_ex(mount,"tmpfs","limited",NULL,0,"size=8",NULL)!=0){
		check(false,"size limit: mount tmpfs with an 8-byte cap");
		file_unref(mount);
		return;
	}
	mounted=true;
	if(file_open(NULL,&fo,"/usr/lib/file",FILE_RW|FILE_CREATE)!=0){
		check(false,"size limit: create a file");
		goto done;
	}
	check(file_write(fo,"12345678",8,&wrote)==0&&wrote==8,
		"size limit: write up to the cap");
	wrote=99;
	check(file_write(fo,"x",1,&wrote)==ENOSPC&&!wrote,
		"size limit: reject growth past the cap");
	check(file_get_size(fo,&size)==0&&size==8,"size limit: rejected write leaves size unchanged");
	check(file_truncate(fo,9)==ENOSPC,"size limit: reject an oversized truncate");
done:
	if(fo)file_unref(fo);
	if(mounted)check(filesystem_umount(mount)==0,"size limit: unmount tmpfs");
	file_unref(mount);
}

void test_tmpfs_unlink_cases(void){
	file*mount=NULL,*a=NULL,*b=NULL,*stale=NULL,*mover=NULL,*moved=NULL;
	bool mounted=false;
	if(file_open(NULL,&mount,"/usr/lib",FILE_READ)!=0){
		check(false,"unlink cases: open a mount point");
		return;
	}
	if(filesystem_mount(mount,"tmpfs","unlink-cases",NULL,NULL)!=0){
		check(false,"unlink cases: mount tmpfs");
		file_unref(mount);
		return;
	}
	mounted=true;
	if(file_open(NULL,&a,"/usr/lib/a",FILE_READ|FILE_CREATE|FILE_DIR)!=0||
		file_open(NULL,&b,"/usr/lib/b",FILE_READ|FILE_CREATE|FILE_DIR)!=0||
		file_open(NULL,&stale,"/usr/lib/a/victim",FILE_READ|FILE_CREATE)!=0||
		file_open(NULL,&mover,"/usr/lib/a/victim",FILE_PATH)!=0){
		check(false,"unlink cases: create the cross-directory fixture");
		goto done;
	}
	check(file_rename(mover,b,"victim")==0,
		"unlink cases: move the victim after opening a stale handle");
	check(file_remove(stale)!=0,
		"unlink cases: stale handle cannot remove a renamed entry");
	if(file_open(NULL,&moved,"/usr/lib/b/victim",FILE_PATH)==0){
		check(file_remove(moved)==0,
			"unlink cases: the moved entry remains removable by its new path");
		file_unref(moved),moved=NULL;
	}else check(false,"unlink cases: resolve the moved entry");
done:
	if(moved)file_unref(moved);
	if(mover)file_unref(mover);
	if(stale)file_unref(stale);
	if(b)file_unref(b);
	if(a)file_unref(a);
	if(mounted)check(filesystem_umount(mount)==0,
		"unlink cases: unmount tmpfs");
	mounted=false;
	file_unref(mount);
}

void test_tmpfs_accounting(void){
	file*mount=NULL,*a=NULL,*b=NULL,*stale=NULL,*mover=NULL,*root=NULL;
	bool mounted=false;
	size_t wrote=0;
	if(file_open(NULL,&mount,"/usr/lib",FILE_READ)!=0||
		filesystem_mount_ex(mount,"tmpfs","accounting",NULL,0,"size=8",NULL)!=0){
		check(false,"unlink accounting: mount an 8-byte tmpfs");
		if(mount)file_unref(mount);
		return;
	}
	mounted=true;
	if(file_open(NULL,&a,"/usr/lib/a",FILE_RW|FILE_CREATE)!=0||
		file_write(a,"12345678",8,&wrote)!=0||wrote!=8){
		check(false,"unlink accounting: fill the first file");
		goto done;
	}
	check(file_remove(a)==0,"unlink accounting: unlink an open file");
	if(file_open(NULL,&b,"/usr/lib/b",FILE_RW|FILE_CREATE)!=0){
		check(false,"unlink accounting: create the second file");
		goto done;
	}
	wrote=0;
	check(file_write(b,"x",1,&wrote)==ENOSPC&&!wrote,
		"unlink accounting: an open unlinked file keeps its charge");
	check(file_truncate(a,0)==0,"unlink accounting: truncate the unlinked file");
	wrote=0;
	check(file_write(b,"x",1,&wrote)==0&&wrote==1,
		"unlink accounting: truncation releases only the old inode charge");
	if(b)file_truncate(b,0);
	wrote=0;
	if(file_open(NULL,&root,"/usr/lib",FILE_READ|FILE_DIR)!=0||
		file_open(NULL,&stale,"/usr/lib/old",FILE_RW|FILE_CREATE)!=0||
		file_write(stale,"12345678",8,&wrote)!=0||wrote!=8||
		file_open(NULL,&mover,"/usr/lib/new",FILE_RW|FILE_CREATE)!=0){
		check(false,"unlink accounting: create the rename-overwrite fixture");
		goto done;
	}
	check(file_rename(mover,root,"old")==0,
		"unlink accounting: rename over a charged inode");
	wrote=0;
	check(file_write(mover,"x",1,&wrote)==ENOSPC&&!wrote,
		"rename accounting: the replaced inode keeps its charge");
	check(file_truncate(stale,0)==0,"rename accounting: truncate the replaced inode");
	wrote=0;
	check(file_write(mover,"x",1,&wrote)==0&&wrote==1,
		"rename accounting: releasing the replaced inode charge permits growth");
done:
	if(root)file_unref(root);
	if(mover)file_unref(mover);
	if(stale)file_unref(stale);
	if(b)file_unref(b);
	if(a)file_unref(a);
	if(mounted)check(filesystem_umount(mount)==0,
		"unlink accounting: unmount tmpfs");
	file_unref(mount);
}
