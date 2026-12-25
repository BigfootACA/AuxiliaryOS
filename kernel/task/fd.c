/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Per process file descriptor table
 *
 * See include/kernel/task/fd.h for which state belongs to the description and
 * which to the descriptor. One rule runs through everything here: never call
 * file_unref() while holding the table lock. Releasing a file calls into a
 * driver and then walks up the whole path releasing parents, and a driver is
 * entitled to take locks of its own.
 *
 */

#define TAG "fd"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<fcntl.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/fs/filesystem.h>
#include <kernel/fs/record-lock.h>
#include<kernel/task/task.h>
#include<kernel/task/fd.h>

static void fd_entry_changed(fd_entry*entry){
	if(++entry->generation==0)entry->generation=1;
}

#ifdef CONFIG_SELFTEST
static void(*fd_flags_test_hook)(int fd);

void fd_flags_test_set_hook(void(*hook)(int fd)){
	fd_flags_test_hook=hook;
}
#endif
static spinlock fdtable_hook_lock = spinlock_initiator;
static fdtable_teardown_hook fdtable_hook;

int fdtable_register_teardown_hook(fdtable_teardown_hook hook)
{
	if (unlikely(!hook))
		return EINVAL;
	spinlock_lock(&fdtable_hook_lock);
	if (fdtable_hook && fdtable_hook != hook) {
		spinlock_unlock(&fdtable_hook_lock);
		return EBUSY;
	}
	fdtable_hook = hook;
	spinlock_unlock(&fdtable_hook_lock);
	return 0;
}

static void fdtable_run_hook(fd_table*t){
	fdtable_teardown_hook hook;
	spinlock_lock(&fdtable_hook_lock);
	hook=fdtable_hook;
	spinlock_unlock(&fdtable_hook_lock);
	if(hook)hook(t);
}

fd_table*fdtable_new(void){
	fd_table*t;
	if(unlikely(!(t=kvzalloc(sizeof(fd_table)))))EPRET(ENOMEM);
	t->lock=(spinlock)spinlock_initiator;
	t->refcnt=1;
	t->owners=1;
	return t;
}

fd_table*fdtable_ref(fd_table*t){
	if(unlikely(!t))return NULL;
	spinlock_lock(&t->lock);
	t->refcnt++;
	t->owners++;
	spinlock_unlock(&t->lock);
	return t;
}

static int fd_flush(file*f){
	if(!f->ops&&f->fs&&f->fs->drv&&f->fs->drv->fs_flush)return f->fs->drv->fs_flush(f);
	return 0;
}

static fd_table*fdtable_pin(fd_table*t){
	if(unlikely(!t))return NULL;
	spinlock_lock(&t->lock);
	t->refcnt++;
	spinlock_unlock(&t->lock);
	return t;
}

static void fdtable_drop(fd_table*t,bool owner){
	int i,left;
	file**dead;
	if(unlikely(!t))return;
	dead=kvzalloc(sizeof(*dead)*FD_MAX);
	if(unlikely(!dead)){
		/*
		 * Last-resort close without staging: still drop the table memory
		 * after releasing each file under the lock release window.
		 */
		spinlock_lock(&t->lock);
		if(WARN_ON(t->refcnt<=0||(owner&&t->owners<=0))){
			spinlock_unlock(&t->lock);
			return;
		}
		if(owner)t->owners--;
		left=--t->refcnt;
		spinlock_unlock(&t->lock);
		if(left!=0)return;
		for(i=0;i<FD_MAX;i++){
			file*f=t->fds[i].f;
			t->fds[i].f=NULL;
			t->fds[i].reserved=false;
			if(f){
				(void)fd_flush(f);
				file_record_close(f, t);
				file_fd_unref(f);
				file_unref(f);
			}
		}
		fdtable_run_hook(t);
		kvfree(t);
		return;
	}
	spinlock_lock(&t->lock);
	if(WARN_ON(t->refcnt<=0||(owner&&t->owners<=0))){
		spinlock_unlock(&t->lock);
		kvfree(dead);
		return;
	}
	if(owner)t->owners--;
	left=--t->refcnt;
	if(left==0){
		/*
		 * Collect the files under the lock and release them after it,
		 * because file_unref() reaches into drivers and up the path.
		 */
		for(i=0;i<FD_MAX;i++){
			dead[i]=t->fds[i].f;
			t->fds[i].f=NULL;
			t->fds[i].reserved=false;
		}
	}
	spinlock_unlock(&t->lock);
	if(left!=0){
		kvfree(dead);
		return;
	}
	fdtable_run_hook(t);
	for(i=0;i<FD_MAX;i++)if(dead[i]){
		(void)fd_flush(dead[i]);
		file_record_close(dead[i], t);
		file_fd_unref(dead[i]);
		file_unref(dead[i]);
	}
	kvfree(dead);
	kvfree(t);
}

void fdtable_unref(fd_table*t){
	fdtable_drop(t,true);
}

void fdtable_close_exec(fd_table*t){
	bool closed=false;
	if(unlikely(!t))return;
	for(int i=0;i<FD_MAX;i++){
		file*dead=NULL;

		spinlock_lock(&t->lock);
		if(t->fds[i].f&&has_bit(t->fds[i].flags,FD_CLOEXEC)){
			fd_entry_changed(&t->fds[i]);
			dead=t->fds[i].f;
			t->fds[i].f=NULL;
			t->fds[i].flags=0;
			t->fds[i].dir_pos=0;
		}
		spinlock_unlock(&t->lock);
		if(!dead)continue;
		closed=true;
		(void)fd_flush(dead);
		file_record_close(dead, t);
		file_fd_unref(dead);
		file_unref(dead);
	}
	/* The table may outlive the exec, so what was kept for these descriptors goes now. */
	if(closed)fdtable_run_hook(t);
}

/*
 * fork duplicates the table but shares the descriptions. Parent and child
 * must see one position per open file, not two: a child that writes advances
 * the offset its parent will write at, which is exactly what makes shell
 * redirection work.
 */
fd_table*fdtable_clone(fd_table*src){
	int i;
	fd_table*t;
	if(unlikely(!src))return fdtable_new();
	if(unlikely(!(t=fdtable_new())))return NULL;
	spinlock_lock(&src->lock);
	for(i=0;i<FD_MAX;i++){
		if(!src->fds[i].f)continue;
		t->fds[i].f=file_ref(src->fds[i].f);
		file_fd_ref(t->fds[i].f);
		t->fds[i].flags=src->fds[i].flags;
		t->fds[i].dir_pos=src->fds[i].dir_pos;
		t->fds[i].generation=src->fds[i].generation;
	}
	spinlock_unlock(&src->lock);
	return t;
}

void fdtable_install(fd_table**table,fd_table*fresh){
	fd_table*src;
	if(unlikely(!fresh))return;
	if(unlikely(!table||!(src=*table))){
		fdtable_unref(fresh);
		return;
	}
	spinlock_lock(&src->lock);
	/* A table nobody else owns stays, and with it the record locks it holds. */
	if(src->owners==1){
		spinlock_unlock(&src->lock);
		fdtable_unref(fresh);
		return;
	}
	for(int i=0;i<FD_MAX;i++){
		if(!src->fds[i].f)continue;
		fresh->fds[i].f=file_ref(src->fds[i].f);
		file_fd_ref(fresh->fds[i].f);
		fresh->fds[i].flags=src->fds[i].flags;
		fresh->fds[i].dir_pos=src->fds[i].dir_pos;
		fresh->fds[i].generation=src->fds[i].generation;
	}
	*table=fresh;
	spinlock_unlock(&src->lock);
	fdtable_drop(src,true);
}

static fd_table*current_files(void){
	task*t=task_current();
	return t?t->files:NULL;
}

int fd_limit(void){
	task*t=task_current();
	uint64_t limit=t?t->rlimits[TASK_RLIMIT_NOFILE].cur:FD_MAX;
	return limit<FD_MAX?(int)limit:FD_MAX;
}

file*fd_get(int fd){
	file*f;
	fd_table*t;
	if(unlikely(fd<0||fd>=FD_MAX))EPRET(EBADF);
	if(unlikely(!(t=current_files())))EPRET(EBADF);
	spinlock_lock(&t->lock);
	// take the reference under the lock, or a concurrent close could free it
	f=t->fds[fd].f?file_ref(t->fds[fd].f):NULL;
	spinlock_unlock(&t->lock);
	if(unlikely(!f))EPRET(EBADF);
	return f;
}

file*fd_get_inflight(int fd){
	file*f;
	fd_table*t;
	if(unlikely(fd<0||fd>=FD_MAX))EPRET(EBADF);
	if(unlikely(!(t=current_files())))EPRET(EBADF);
	spinlock_lock(&t->lock);
	if((f=t->fds[fd].f)!=NULL){
		file_ref(f);
		file_fd_ref(f);
	}
	spinlock_unlock(&t->lock);
	if(unlikely(!f))EPRET(EBADF);
	return f;
}

int fd_snapshot_get(int fd,struct fd_snapshot*out){
	task*current=task_current();
	fd_table*table;
	file*f;
	if(!out||fd<0||fd>=FD_MAX)RET(EBADF);
	memzero(out,sizeof(*out));
	if(!current||!(table=fdtable_pin(current->files)))RET(EBADF);
	spinlock_lock(&table->lock);
	fd_entry*entry=&table->fds[fd];
	f=entry->f?file_ref(entry->f):NULL;
	if(f){
		out->table=table;
		out->file=f;
		out->flags=entry->flags;
		out->dir_pos=entry->dir_pos;
		out->generation=entry->generation;
		out->fd=fd;
	}
	spinlock_unlock(&table->lock);
	if(!f){
		fdtable_drop(table,false);
		RET(EBADF);
	}
	return 0;
}

int fd_snapshot_set_dir_pos(struct fd_snapshot*snapshot,size_t dir_pos){
	fd_entry*entry;
	if(!snapshot||!snapshot->table||!snapshot->file)RET(EINVAL);
	spinlock_lock(&snapshot->table->lock);
	entry=&snapshot->table->fds[snapshot->fd];
	if(entry->f!=snapshot->file||entry->generation!=snapshot->generation){
		spinlock_unlock(&snapshot->table->lock);
		RET(ESTALE);
	}
	entry->dir_pos=dir_pos;
	snapshot->dir_pos=dir_pos;
	spinlock_unlock(&snapshot->table->lock);
	return 0;
}

void fd_snapshot_put(struct fd_snapshot*snapshot){
	if(!snapshot)return;
	if(snapshot->file)file_unref(snapshot->file);
	if(snapshot->table)fdtable_drop(snapshot->table,false);
	memzero(snapshot,sizeof(*snapshot));
}

int fd_get_flags(int fd,uint32_t*flags){
	fd_table*t;
	if(unlikely(!flags||fd<0||fd>=FD_MAX))RET(EBADF);
	if(unlikely(!(t=current_files())))RET(EBADF);
	spinlock_lock(&t->lock);
	if(unlikely(!t->fds[fd].f)){
		spinlock_unlock(&t->lock);
		RET(EBADF);
	}
	*flags=t->fds[fd].flags;
	spinlock_unlock(&t->lock);
#ifdef CONFIG_SELFTEST
	if(fd_flags_test_hook)fd_flags_test_hook(fd);
#endif
	return 0;
}

int fd_update_flags(int fd,uint32_t clear,uint32_t set){
	fd_table*t;
	if(unlikely(fd<0||fd>=FD_MAX))RET(EBADF);
	if(unlikely(!(t=current_files())))RET(EBADF);
	spinlock_lock(&t->lock);
	if(unlikely(!t->fds[fd].f)){
		spinlock_unlock(&t->lock);
		RET(EBADF);
	}
	t->fds[fd].flags=(t->fds[fd].flags&~clear)|set;
	spinlock_unlock(&t->lock);
#ifdef CONFIG_SELFTEST
	if(fd_flags_test_hook)fd_flags_test_hook(fd);
#endif
	return 0;
}

int fd_dir_pos_set(int fd,file*expected,size_t pos){
	fd_table*t;
	if(unlikely(fd<0||fd>=FD_MAX))RET(EBADF);
	if(unlikely(!(t=current_files())))RET(EBADF);
	spinlock_lock(&t->lock);
	if(!expected||t->fds[fd].f!=expected){
		spinlock_unlock(&t->lock);
		RET(EBADF);
	}
	t->fds[fd].dir_pos=pos;
	spinlock_unlock(&t->lock);
	return 0;
}

int fd_install(file*f,int from,uint32_t flags){
	int i,limit=fd_limit();
	fd_table*t;
	if(unlikely(!f))return -EINVAL;
	if(unlikely(from<0))return -EINVAL;
	if(unlikely(!(t=current_files())))return -EBADF;
	spinlock_lock(&t->lock);
	for(i=from;i<limit;i++)
		if(!t->fds[i].f&&!t->fds[i].reserved)break;
	if(unlikely(i>=limit)){
		spinlock_unlock(&t->lock);
		return -EMFILE;
	}
	// the caller's reference becomes the slot's
	t->fds[i].f=f;
	fd_entry_changed(&t->fds[i]);
	file_fd_ref(f);
	t->fds[i].flags=flags;
	t->fds[i].dir_pos=0;
	spinlock_unlock(&t->lock);
	return i;
}

int fd_reserve(int from){
	int i,limit=fd_limit();
	fd_table*t;
	if(unlikely(from<0))return -EINVAL;
	if(unlikely(!(t=current_files())))return -EBADF;
	spinlock_lock(&t->lock);
	for(i=from;i<limit;i++)
		if(!t->fds[i].f&&!t->fds[i].reserved)break;
	if(unlikely(i>=limit)){
		spinlock_unlock(&t->lock);
		return -EMFILE;
	}
	t->fds[i].reserved=true;
	fd_entry_changed(&t->fds[i]);
	t->fds[i].flags=0;
	t->fds[i].dir_pos=0;
	spinlock_unlock(&t->lock);
	return i;
}

int fd_install_reserved(int fd,file*f,uint32_t flags){
	fd_table*t;
	if(unlikely(!f))return -EINVAL;
	if(unlikely(fd<0||fd>=FD_MAX))return -EBADF;
	if(unlikely(!(t=current_files())))return -EBADF;
	spinlock_lock(&t->lock);
	if(unlikely(!t->fds[fd].reserved||t->fds[fd].f)){
		spinlock_unlock(&t->lock);
		return -EBUSY;
	}
	t->fds[fd].f=f;
	fd_entry_changed(&t->fds[fd]);
	t->fds[fd].reserved=false;
	file_fd_ref(f);
	t->fds[fd].flags=flags;
	t->fds[fd].dir_pos=0;
	spinlock_unlock(&t->lock);
	return fd;
}

int fd_install_reserved_pair(
	int first_fd,file*first,uint32_t first_flags,
	int second_fd,file*second,uint32_t second_flags
){
	fd_table*t;
	if(unlikely(!first||!second||first_fd==second_fd))return -EINVAL;
	if(unlikely(first_fd<0||first_fd>=FD_MAX||second_fd<0||second_fd>=FD_MAX))return -EBADF;
	if(unlikely(!(t=current_files())))return -EBADF;
	spinlock_lock(&t->lock);
	if(unlikely(!t->fds[first_fd].reserved||t->fds[first_fd].f||!t->fds[second_fd].reserved||t->fds[second_fd].f)){
		spinlock_unlock(&t->lock);
		return -EBUSY;
	}
	t->fds[first_fd].f=first;
	fd_entry_changed(&t->fds[first_fd]);
	t->fds[first_fd].reserved=false;
	file_fd_ref(first);
	t->fds[first_fd].flags=first_flags;
	t->fds[first_fd].dir_pos=0;
	t->fds[second_fd].f=second;
	fd_entry_changed(&t->fds[second_fd]);
	t->fds[second_fd].reserved=false;
	file_fd_ref(second);
	t->fds[second_fd].flags=second_flags;
	t->fds[second_fd].dir_pos=0;
	spinlock_unlock(&t->lock);
	return 0;
}

int fd_install_reserved_array(const int *fds, file **files, size_t count,
			      uint32_t flags)
{
	fd_table *t;

	if (unlikely(!fds || !files || !count))
		return -EINVAL;
	t = current_files();
	if (unlikely(!t))
		return -EBADF;
	spinlock_lock(&t->lock);
	for (size_t i = 0; i < count; i++) {
		if (unlikely(!files[i] || fds[i] < 0 || fds[i] >= FD_MAX ||
			     !t->fds[fds[i]].reserved || t->fds[fds[i]].f)) {
			spinlock_unlock(&t->lock);
			return -EBUSY;
		}
		for (size_t j = 0; j < i; j++)
			if (unlikely(fds[j] == fds[i])) {
				spinlock_unlock(&t->lock);
				return -EINVAL;
			}
	}
	for (size_t i = 0; i < count; i++) {
		t->fds[fds[i]].f = files[i];
		t->fds[fds[i]].reserved = false;
		file_fd_ref(files[i]);
		t->fds[fds[i]].flags = flags;
		t->fds[fds[i]].dir_pos = 0;
	}
	spinlock_unlock(&t->lock);
	return 0;
}

void fd_unreserve(int fd){
	fd_table*t;
	if(fd<0||fd>=FD_MAX||(t=current_files())==NULL)return;
	spinlock_lock(&t->lock);
	if(!t->fds[fd].f&&t->fds[fd].reserved){
		fd_entry_changed(&t->fds[fd]);
		t->fds[fd].reserved=false;
		t->fds[fd].flags=0;
		t->fds[fd].dir_pos=0;
	}
	spinlock_unlock(&t->lock);
}

int fd_install_at(int fd,file*f,uint32_t flags){
	fd_table*t;
	file*old;
	if(unlikely(!f))return -EINVAL;
	if(unlikely(fd<0||fd>=FD_MAX))return -EBADF;
	if(unlikely(!(t=current_files())))return -EBADF;
	spinlock_lock(&t->lock);
	if(unlikely(t->fds[fd].reserved)){
		spinlock_unlock(&t->lock);
		return -EBUSY;
	}
	old=t->fds[fd].f;
	t->fds[fd].f=f;
	fd_entry_changed(&t->fds[fd]);
	file_fd_ref(f);
	t->fds[fd].flags=flags;
	t->fds[fd].dir_pos=0;
	spinlock_unlock(&t->lock);
	// outside the lock, see the note at the top
	if(old){
		(void)fd_flush(old);
		file_record_close(old, t);
		file_fd_unref(old);
		file_unref(old);
	}
	return fd;
}

int fd_close(int fd){
	fd_table*t;
	file*f;
	int r=0,cr;
	if(unlikely(fd<0||fd>=FD_MAX))RET(EBADF);
	if(unlikely(!(t=current_files())))RET(EBADF);
	spinlock_lock(&t->lock);
	f=t->fds[fd].f;
	if(unlikely(!f)){
		spinlock_unlock(&t->lock);
		RET(EBADF);
	}
	t->fds[fd].f=NULL;
	fd_entry_changed(&t->fds[fd]);
	t->fds[fd].flags=0;
	t->fds[fd].dir_pos=0;
	spinlock_unlock(&t->lock);
	r=fd_flush(f);
	file_record_close(f, t);
	file_fd_unref(f);
	cr=file_unref_close(f);
	if(!r)r=cr;
	else if(cr)log_error("fd %d: close error after flush failure: %s",
		fd,strerror(cr));
	return r;
}

int fd_close_exact(int fd,file*expected){
	fd_table*t;
	file*f;
	int r,cr;
	if(unlikely(!expected))RET(EINVAL);
	if(unlikely(fd<0||fd>=FD_MAX))RET(EBADF);
	if(unlikely(!(t=current_files())))RET(EBADF);
	spinlock_lock(&t->lock);
	f=t->fds[fd].f;
	if(unlikely(!f)){
		spinlock_unlock(&t->lock);
		RET(EBADF);
	}
	if(unlikely(f!=expected)){
		spinlock_unlock(&t->lock);
		RET(ESTALE);
	}
	t->fds[fd].f=NULL;
	fd_entry_changed(&t->fds[fd]);
	t->fds[fd].flags=0;
	t->fds[fd].dir_pos=0;
	spinlock_unlock(&t->lock);
	r=fd_flush(f);
	file_record_close(f, t);
	file_fd_unref(f);
	cr=file_unref_close(f);
	if(!r)r=cr;
	else if(cr)log_error("fd %d: close error after flush failure: %s",
		fd,strerror(cr));
	return r;
}

size_t fd_count(void){
	int i;
	size_t n=0;
	fd_table*t;
	if(unlikely(!(t=current_files())))return 0;
	spinlock_lock(&t->lock);
	for(i=0;i<FD_MAX;i++)if(t->fds[i].f)n++;
	spinlock_unlock(&t->lock);
	return n;
}

/*
 * The console.
 *
 * A process needs somewhere for descriptors 0, 1 and 2 to point when it has
 * no parent to inherit them from. Rather than special casing those numbers
 * in read() and write(), which is what this kernel used to do, they get real
 * handles onto a pseudo filesystem whose write goes to the kernel log.
 *
 * The filesystem is anonymous: it is never mounted anywhere and no path
 * resolves to it. Only fd_open_std() and, later, a pipe can produce one.
 */

static filesystem*console_fs=NULL;

static int console_read(
	file*fo,void*buff,size_t to_read,size_t*reads,off_t*pos
){
	(void)fo;(void)buff;(void)to_read;(void)pos;
	// there is no input source yet, so the console is always at end of file
	if(reads)*reads=0;
	return 0;
}

static int console_write(
	file*fo,const void*buff,size_t to_write,size_t*writes,off_t*pos
){
	/*
	 * 256 bytes at a time so the buffer stays well inside the 4 KiB stack
	 * budget the build enforces.
	 */
	char line[256];
	size_t i,done=0,chunk;
	const char*src=buff;
	log_level level=has_bit(fo->flags,FILE_EXEC)?LOG_ERROR:LOG_INFO;
	(void)pos;
	while(done<to_write){
		chunk=MIN(to_write-done,sizeof(line)-1);
		memcpy(line,src+done,chunk);
		/*
		 * The logger takes a C string, so an embedded NUL would
		 * silently swallow the rest of the buffer. Replace them rather
		 * than reporting bytes as written that never appeared.
		 */
		for(i=0;i<chunk;i++)if(line[i]==0)line[i]='.';
		line[chunk]=0;
		// strip one trailing newline, the logger adds its own
		if(chunk>0&&line[chunk-1]=='\n')line[chunk-1]=0;
		log_printf(level,"%s",line);
		done+=chunk;
	}
	if(writes)*writes=done;
	return 0;
}

// a console has no length and no position to seek to
static int console_set_pos(file*fo,off_t pos){
	(void)fo;(void)pos;
	RET(ESPIPE);
}

static int console_get_pos(file*fo,off_t*pos){
	(void)fo;
	if(pos)*pos=0;
	RET(ESPIPE);
}

static int console_close(file*fo){
	(void)fo;
	return 0;
}

static fs_driver console_driver={
	.name      = "console",
	.fs_read   = console_read,
	.fs_write  = console_write,
	.fs_set_pos = console_set_pos,
	.fs_get_pos = console_get_pos,
	.fs_close  = console_close,
};

void console_file_init(void){
	if(unlikely(console_fs))return;
	if(unlikely(!(console_fs=filesystem_new()))){
		log_error("cannot create the console filesystem: %s",strerr);
		return;
	}
	console_fs->drv=&console_driver;
	strlcpy(console_fs->name,"console",sizeof(console_fs->name));
}

/*
 * FILE_EXEC has no meaning for a console and is used here to mark the error
 * stream, so that a write to descriptor 2 comes out of the log at error
 * level the way it always has.
 */
static file*console_open(file_flag flag){
	file*f;
	if(unlikely(!console_fs))EPRET(ENODEV);
	if(unlikely(!(f=file_new())))return NULL;
	strlcpy(f->name,"console",sizeof(f->name));
	f->type=FILE_NORMAL;
	f->mode=S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP|S_IROTH|S_IWOTH;
	f->flags=flag;
	f->fs=filesystem_ref(console_fs);
	return f;
}

int fd_open_std(void){
	int i,r;
	file*f;
	static const file_flag flags[3]={
		FILE_READ,
		FILE_WRITE,
		// the error stream, see console_open
		FILE_WRITE|FILE_EXEC,
	};
	for(i=0;i<3;i++){
		f=NULL;
		/* Use the devtmpfs console, retaining the early pseudo console as fallback. */
		if(file_open_retry(NULL,&f,"/dev/console",i==0?FILE_READ:FILE_WRITE)!=0){
			if(unlikely(!(f=console_open(flags[i]))))RET(errno?:ENOMEM);
		}
		if(unlikely((r=fd_install_at(i,f,0))<0)){
			file_unref(f);
			RET(-r);
		}
	}
	return 0;
}
