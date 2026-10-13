#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include "pty-private.h"
#include<kernel/fs/devtmpfs.h>
#include<kernel/tty/tty.h>

void pty_release_session(pid_t sid){
	list*at;
	if(unlikely(sid<=0))return;
	spinlock_lock(&pty_lock);
	if((at=list_first(pty_pairs)))do{
		container_val(p,at,pty_pair,node);
		spinlock_lock(&p->lock);
		if(p->session==sid){
			p->session=0;
			p->foreground=0;
		}
		spinlock_unlock(&p->lock);
	}while((at=list_next(at)));
	spinlock_unlock(&pty_lock);
}

int pty_init(void){
	int r;
	mode_t mode=S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP|S_IROTH|S_IWOTH;
	bool master_registered=false;
	spinlock_lock(&pty_lock);
	if(pty_initialized){
		spinlock_unlock(&pty_lock);
		return 0;
	}
	pty_initialized=true;
	spinlock_unlock(&pty_lock);
	r=devfs_register(
		"ptmx",FILE_CHAR,makedev(PTY_MASTER_MAJOR,PTY_MASTER_MINOR),
		mode,&pty_master_ops,NULL
	);
	if(r==0){
		master_registered=true;
		r=devfs_register(
			"pts/ptmx",FILE_CHAR,
			makedev(PTY_MASTER_MAJOR,PTY_MASTER_MINOR),
			mode,&pty_master_ops,NULL
		);
	}
	if(unlikely(r!=0)){
		if(master_registered)(void)devfs_unregister(
			"ptmx",FILE_CHAR,makedev(PTY_MASTER_MAJOR,PTY_MASTER_MINOR)
		);
		spinlock_lock(&pty_lock);
		pty_initialized=false;
		spinlock_unlock(&pty_lock);
		return r;
	}
	return 0;
}

static void pty_constructor(void){
	int r=pty_init();
	PANIC_IF(r!=0,"initialize Unix98 PTYs failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(pty_constructor);
