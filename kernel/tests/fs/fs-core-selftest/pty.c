#include<defines.h>
#include<errno.h>
#include<poll.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tty/tty.h>
#include "../../../tty/pty/pty-private.h"

int pty_selftest(void){
	file*master=NULL,*slave=NULL,*probe=NULL,*pts=NULL;
	pty_pair*p;
	char path[32],buffer[64];
	size_t done=0;
	int failed=0,r;
	#define check(_ok) do{ \
		if(!(_ok))failed++; \
	}while(0)
	r=file_open(NULL,&pts,"/dev/pts",FILE_READ);
	check(r==0&&pts&&pts->type==FILE_FOLDER);
	if(pts)file_unref(pts);
	pts=NULL;
	r=file_open(NULL,&probe,"/dev/pts/ptmx",FILE_PATH);
	check(r==0&&probe&&probe->type==FILE_CHAR&&probe->rdev==makedev(PTY_MASTER_MAJOR,PTY_MASTER_MINOR));
	if(probe)file_unref(probe);
	probe=NULL;
	r=file_open(NULL,&master,"/dev/ptmx",FILE_RW);
	check(r==0&&master);
	if(!master)return EIO;
	p=master->private;
	check(p!=NULL);
	if(!p){
		file_unref(master);
		return EIO;
	}
	spinlock_lock(&p->lock);
	p->slave_locked=false;
	snprintf(path,sizeof(path),"/dev/pts/%u",p->index);
	spinlock_unlock(&p->lock);
	r=file_open(NULL,&slave,path,FILE_RW);
	check(r==0&&slave);
	if(slave){
		check(file_write(master,"hello\n",6,&done)==0&&done==6);
		memzero(buffer,sizeof(buffer));
		done=0;
		check(file_read(slave,buffer,sizeof(buffer),&done)==0&&done==6&&!memcmp(buffer,"hello\n",6));
		check(file_write(slave,"world\n",6,&done)==0&&done==6);
		memzero(buffer,sizeof(buffer));
		done=0;
		check(file_read(master,buffer,sizeof(buffer),&done)==0&&done==14&&!memcmp(buffer,"hello\r\nworld\r\n",14));
	}
	file_unref(master);
	master=NULL;
	if(slave){
		check((file_poll(slave,NULL)&POLLHUP)!=0);
		check(file_write(slave,"x",1,&done)==EIO);
		file_unref(slave);
		slave=NULL;
	}
	check(file_open(NULL,&probe,path,FILE_PATH)==ENOENT);
	if(probe)file_unref(probe);
	check(pty_open_pair(&master, &slave, true) == 0 && master && slave);
	if (master && slave) {
		static const uint8_t raw[] = { 0, 10, 3, 13, 255 };

		check(file_write(master, raw, sizeof(raw), &done) == 0 && done == sizeof(raw));
		check(file_read(slave, buffer, sizeof(buffer), &done) == 0 &&
		      done == sizeof(raw) && !memcmp(buffer, raw, sizeof(raw)));
		check(file_read(master, buffer, sizeof(buffer), &done) == EAGAIN);
		check(pty_set_window(master, 40, 120) == 0 &&
		      pty_set_window(master, 65536, 120) == EINVAL &&
		      pty_bind_session(slave, 0, 0) == EINVAL);
		file_unref(master);
		file_unref(slave);
	}
	#undef check
	return failed?EIO:0;
}
