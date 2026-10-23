/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "fs-core-selftest-private.h"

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
		for(i=0;i<64;i++){
			if(file_readdir(cur,i,name,sizeof(name))!=0)break;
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
		for(i=0;i<256;i++){
			unsigned idx;
			if(file_readdir(cur,i,name,sizeof(name))!=0)break;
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
		for(i=0;i<256;i++){
			if(file_readdir(cur,i,name,sizeof(name))!=0)break;
			found++;
		}
		file_unref(cur),cur=NULL;
	}
	check(found==32,"the listing shrank with the directory");
	check(filesystem_umount(dir)==0,"large dir: unmount");
	file_unref(dir);
}
