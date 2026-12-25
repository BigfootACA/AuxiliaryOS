#define TAG "pty"
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<poll.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<termios.h>
#include<list.h>
#include<kernel/task/context.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/task/fd.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/task/poll.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/signal.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/ns/capable.h>
#include<kernel/tty/tty.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/memory.h>
#include "pty-private.h"

static int pty_open_peer(pty_pair*p,uint64_t flags,intn_t*result){
	file*slave=NULL;
	file_flag file_flags=0;
	uint64_t allowed=O_ACCMODE|O_NOCTTY|O_NONBLOCK|O_CLOEXEC;
	char path[32];
	int fd,r;
	if(flags&~allowed)RET(EINVAL);
	switch(flags&O_ACCMODE){
		case O_RDONLY:
			file_flags=FILE_READ;
			break;
		case O_WRONLY:
			file_flags=FILE_WRITE;
			break;
		case O_RDWR:
			file_flags=FILE_RW;
			break;
		default:RET(EINVAL);
	}
	if(flags&O_NONBLOCK)file_flags|=FILE_NONBLOCK;
	if(flags&O_NOCTTY)file_flags|=FILE_NOCTTY;
	snprintf(path,sizeof(path),"/dev/pts/%u",p->index);
	/*
	 * Whoever holds the master may have its slave, as on Linux: FILE_PATH finds
	 * the node without asking its mode or, in pty_slave_open, its application.
	 * The caller's mounts may name another terminal there, so compare the device.
	 */
	if(unlikely((r=file_open(NULL,&slave,path,file_flags|FILE_PATH))!=0))return r;
	if(slave->type!=FILE_CHAR||slave->rdev!=makedev(PTY_SLAVE_MAJOR,p->index))r=EIO;
	else r=devfs_bind(slave);
	if(unlikely(r!=0)){
		file_unref(slave);
		RET(r);
	}
	slave->flags&=~FILE_PATH;
	fd=fd_install(slave,0,flags&O_CLOEXEC?FD_CLOEXEC:0);
	if(fd<0){
		file_unref(slave);
		return -fd;
	}
	*result=fd;
	return 0;
}

static int pty_validate_process_group(pid_t pgid,pid_t sid){
	task_info_snapshot info;
	int r;
	if(unlikely(pgid<=0||sid<=0))RET(EINVAL);
	/* A process-group leader carries the group ID as its PID. */
	if((r=task_info_get(pgid,&info))!=0||info.pgid!=pgid)RET(ESRCH);
	if(info.sid!=sid)RET(EPERM);
	return 0;
}

static int pty_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result,
	bool master
){
	pty_pair*p=fo?fo->private:NULL;
	struct termios termios;
	struct winsize winsize;
	pid_t pid;
	unsigned number;
	int integer,r=0;
	size_t queued;
	bool wake_input=false,wake_output=false;
	if(unlikely(!p||!result))RET(EINVAL);
	switch(action){
		case TCGETS:
			if(unlikely(!mm))RET(EFAULT);
			spinlock_lock(&p->lock);
			termios=p->termios;
			spinlock_unlock(&p->lock);
			return mm_copy_to_user(mm,value,&termios,sizeof(termios));
		case TCSETS:case TCSETSW:case TCSETSF:
			if(unlikely(!mm)||mm_copy_from_user(
				mm,&termios,value,sizeof(termios)
			)!=0)RET(EFAULT);
			spinlock_lock(&p->lock);
			if(has_bit(termios.c_lflag,ICANON)&&
				!has_bit(p->termios.c_lflag,ICANON)&&
				p->input_count){
				pty_input_event*event=&p->input[
					(p->input_head+p->input_count-1)%PTY_INPUT_SIZE
				];
				event->push=true;
			}
			p->termios=termios;
			if(action==TCSETSF)p->input_head=p->input_count=0;
			wake_input=pty_slave_read_ready(p);
			spinlock_unlock(&p->lock);
			if(wake_input)wait_queue_wake_all(&p->input_wait);
			if(action==TCSETSF)wait_queue_wake_all(&p->input_space_wait);
			return 0;
		case TIOCGWINSZ:
			if(unlikely(!mm))RET(EFAULT);
			spinlock_lock(&p->lock);
			winsize=p->winsize;
			spinlock_unlock(&p->lock);
			return mm_copy_to_user(mm,value,&winsize,sizeof(winsize));
		case TIOCSWINSZ:
			if(unlikely(!mm)||mm_copy_from_user(
				mm,&winsize,value,sizeof(winsize)
			)!=0)RET(EFAULT);
			spinlock_lock(&p->lock);
			p->winsize=winsize;
			pid=p->foreground;
			spinlock_unlock(&p->lock);
			if(pid>0)(void)signal_send_pgrp(pid,SIGWINCH);
			return 0;
		case TIOCSCTTY:
		{
			task*current=task_current();
			if(master)RET(ENOTTY);
			if(!current||current->pid!=current->sid)RET(EPERM);
			spinlock_lock(&p->lock);
			if(p->session&&p->session!=current->sid&&
				/* usersns: global; controlling terminals are host-wide. */
				(value!=1||!ns_capable(NULL,NS_CAP_SYS_ADMIN)))r=EPERM;
			else{
				p->session=current->sid;
				p->foreground=current->pgid;
			}
			spinlock_unlock(&p->lock);
			return r;
		}
		case TIOCNOTTY:
		{
			task*current=task_current();
			pid_t foreground=0;
			if(master||!current)RET(ENOTTY);
			spinlock_lock(&p->lock);
			if(p->session!=current->sid)r=ENOTTY;
			else if(current->pid==current->sid){
				foreground=p->foreground;
				p->session=0;
				p->foreground=0;
			}
			spinlock_unlock(&p->lock);
			if(!r&&foreground>0){
				(void)signal_send_pgrp(foreground,SIGHUP);
				(void)signal_send_pgrp(foreground,SIGCONT);
			}
			return r;
		}
		case TIOCSPGRP:
		{
			task*current=task_current();
			if(unlikely(!mm)||mm_copy_from_user(mm,&pid,value,sizeof(pid))!=0)
				RET(EFAULT);
			if(pid<=0)RET(EINVAL);
			if(!current)RET(ESRCH);
			spinlock_lock(&p->lock);
			if(!p->session||p->session!=current->sid)r=ENOTTY;
			spinlock_unlock(&p->lock);
			if(r)return r;
			if((r=pty_validate_process_group(pid,current->sid))!=0)return r;
			spinlock_lock(&p->lock);
			if(!p->session||p->session!=current->sid)r=ENOTTY;
			else p->foreground=pid;
			spinlock_unlock(&p->lock);
			return r;
		}
		case TIOCGPGRP:case TIOCGSID:
		{
			task*current=task_current();
			if(unlikely(!mm))RET(EFAULT);
			spinlock_lock(&p->lock);
			if(!p->session||(!master&&(!current||p->session!=current->sid)))
				r=ENOTTY;
			else pid=action==TIOCGPGRP?p->foreground:p->session;
			spinlock_unlock(&p->lock);
			if(r)return r;
			return mm_copy_to_user(mm,value,&pid,sizeof(pid));
		}
		case TIOCGPTN:
			if(!master)RET(ENOTTY);
			if(unlikely(!mm))RET(EFAULT);
			number=p->index;
			return mm_copy_to_user(mm,value,&number,sizeof(number));
		case TIOCSPTLCK:
			if(!master)RET(ENOTTY);
			if(unlikely(!mm)||mm_copy_from_user(
				mm,&integer,value,sizeof(integer)
			)!=0)RET(EFAULT);
			spinlock_lock(&p->lock);
			p->slave_locked=integer!=0;
			spinlock_unlock(&p->lock);
			return 0;
		case TIOCGPTLCK:
			if(!master)RET(ENOTTY);
			if(unlikely(!mm))RET(EFAULT);
			spinlock_lock(&p->lock);
			integer=p->slave_locked;
			spinlock_unlock(&p->lock);
			return mm_copy_to_user(mm,value,&integer,sizeof(integer));
		case TIOCGPTPEER:
			if(!master)RET(ENOTTY);
			return pty_open_peer(p,value,result);
		case TIOCSIG:
			if(!master)RET(ENOTTY);
			/* What the line discipline raises, as Linux pty_signal(): the sender's permission is not asked. */
			if(value!=SIGINT&&value!=SIGQUIT&&value!=SIGTSTP)RET(EINVAL);
			spinlock_lock(&p->lock);
			pid=p->foreground;
			spinlock_unlock(&p->lock);
			if(pid>0)
				return signal_send_pgrp(pid,(int)value);
			return 0;
		case FIONREAD:
			if(unlikely(!mm))RET(EFAULT);
			spinlock_lock(&p->lock);
			queued=master?p->output_count:pty_input_readable(p);
			spinlock_unlock(&p->lock);
			integer=queued>INT_MAX?INT_MAX:(int)queued;
			return mm_copy_to_user(mm,value,&integer,sizeof(integer));
		case TIOCOUTQ:
			if(unlikely(!mm))RET(EFAULT);
			spinlock_lock(&p->lock);
			queued=master?p->input_count:p->output_count;
			spinlock_unlock(&p->lock);
			integer=queued>INT_MAX?INT_MAX:(int)queued;
			return mm_copy_to_user(mm,value,&integer,sizeof(integer));
		case TCFLSH:
			if(value>TCIOFLUSH)RET(EINVAL);
			spinlock_lock(&p->lock);
			if(value==TCIFLUSH||value==TCIOFLUSH){
				p->input_head=p->input_count=0;
				wake_input=true;
			}
			if(value==TCOFLUSH||value==TCIOFLUSH){
				p->output_head=p->output_count=0;
				wake_output=true;
			}
			spinlock_unlock(&p->lock);
			if(wake_input)wait_queue_wake_all(&p->input_space_wait);
			if(wake_output)wait_queue_wake_all(&p->output_space_wait);
			return 0;
		default:RET(ENOTTY);
	}
}

int pty_master_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
){
	return pty_ioctl(fo,action,value,mm,result,true);
}

int pty_slave_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
){
	return pty_ioctl(fo,action,value,mm,result,false);
}

uint32_t pty_master_poll(file*fo,poll_table*table){
	pty_pair*p=fo?fo->private:NULL;
	uint32_t mask=0;
	if(unlikely(!p))return POLLNVAL;
	poll_wait_key(fo,&p->output_wait,table,POLLIN|POLLRDNORM|POLLHUP|POLLRDHUP);
	poll_wait_key(fo,&p->input_space_wait,table,POLLOUT|POLLWRNORM|POLLERR|POLLHUP);
	poll_wait_key(fo,&p->state_wait,table,POLLIN|POLLOUT|POLLHUP|POLLRDHUP);
	spinlock_lock(&p->lock);
	if(p->output_count)mask|=POLLIN|POLLRDNORM;
	if(p->input_count<PTY_INPUT_SIZE&&(!p->slave_ever_opened||p->slave_opens))mask|=POLLOUT|POLLWRNORM;
	if(p->slave_ever_opened&&!p->slave_opens)mask|=POLLHUP|POLLRDHUP;
	spinlock_unlock(&p->lock);
	return mask;
}

uint32_t pty_slave_poll(file*fo,poll_table*table){
	pty_pair*p=fo?fo->private:NULL;
	uint32_t mask=0;
	if(unlikely(!p))return POLLNVAL;
	poll_wait_key(fo,&p->input_wait,table,POLLIN|POLLRDNORM|POLLHUP|POLLRDHUP);
	poll_wait_key(fo,&p->output_space_wait,table,POLLOUT|POLLWRNORM|POLLERR|POLLHUP);
	poll_wait_key(fo,&p->state_wait,table,POLLIN|POLLOUT|POLLHUP|POLLRDHUP);
	spinlock_lock(&p->lock);
	if(pty_slave_read_ready(p))mask|=POLLIN|POLLRDNORM;
	if(p->master_live&&p->output_count<PTY_OUTPUT_SIZE)mask|=POLLOUT|POLLWRNORM;
	if(!p->master_live)mask|=POLLHUP|POLLRDHUP;
	spinlock_unlock(&p->lock);
	return mask;
}

static int pty_slave_attach(file*fo,pty_pair*p){
	task*current=task_current();
	spinlock_lock(&p->lock);
	if(!p->master_live||p->slave_locked){
		spinlock_unlock(&p->lock);
		RET(EIO);
	}
	p->refs++;
	p->slave_opens++;
	p->slave_ever_opened=true;
	/*
	 * Linux assigns a free tty to a session leader that opens it for reading
	 * without O_NOCTTY.  telnetd relies on setsid(); open(slave) doing this;
	 * openpty and TIOCGPTPEER explicitly pass O_NOCTTY when they do not want it.
	 */
	if(!p->session&&current&&current->pid==current->sid&&has_bit(fo->flags,FILE_READ)&&!has_bit(fo->flags,FILE_NOCTTY)){
		p->session=current->sid;
		p->foreground=current->pgid;
	}
	fo->private=p;
	spinlock_unlock(&p->lock);
	wait_queue_wake_all(&p->state_wait);
	wait_queue_wake_all(&p->output_wait);
	return 0;
}

/*
 * The node's owner is a user, and the session's applications share one: by
 * name, another of them gets no terminal its mode would let it write to or
 * change. An inherited or passed descriptor, and /dev/tty, are not asked; nor
 * is pty_open_peer, the one opener that comes here with FILE_PATH.
 */
static int pty_slave_open(file*fo,void*data){
	pty_pair*p=data;
	if(unlikely(!fo||!p))RET(EINVAL);
	if(!has_bit(fo->flags,FILE_PATH)&&!task_app_owner_admits(&p->owner)&&!task_capable(task_current(),NS_CAP_DAC_OVERRIDE))RET(EACCES);
	return pty_slave_attach(fo,p);
}

static int pty_slave_close(file*fo){
	pty_pair*p=fo?fo->private:NULL;
	bool last=false;
	if(unlikely(!p))return 0;
	spinlock_lock(&p->lock);
	if(WARN_ON(!p->slave_opens)){
		spinlock_unlock(&p->lock);
		return 0;
	}
	last=--p->slave_opens==0;
	spinlock_unlock(&p->lock);
	if(last){
		wait_queue_wake_all(&p->output_wait);
		wait_queue_wake_all(&p->input_space_wait);
		wait_queue_wake_all(&p->state_wait);
	}
	pty_pair_put(p);
	return 0;
}

static const file_operations pty_slave_ops = {
	.open = pty_slave_open,
	.close = pty_slave_close,
	.read = pty_slave_read,
	.write = pty_slave_write,
	.write_user = pty_slave_write_user,
	.ioctl = pty_slave_ioctl,
	.poll = pty_slave_poll,
	.set_pos = pty_stream_pos,
	.get_pos = pty_stream_get_pos,
	.get_size = pty_stream_get_size,
};

bool pty_is_slave(const file*fo){
	return fo&&fo->ops==&pty_slave_ops;
}

static int pty_pair_publish(pty_pair*p){
	char name[32];
	int r;
	task*caller=task_current();
	snprintf(name,sizeof(name),"pts/%u",p->index);
	spinlock_lock(&p->lock);
	p->refs++;
	p->node_registered=true;
	spinlock_unlock(&p->lock);
	r=devfs_register_owned(
		name,FILE_CHAR,makedev(PTY_SLAVE_MAJOR,p->index),
		S_IRUSR|S_IWUSR|S_IWGRP,&pty_slave_ops,p,
		caller?caller->euid:0,caller?caller->egid:0
	);
	if(unlikely(r!=0)){
		spinlock_lock(&p->lock);
		p->node_registered=false;
		spinlock_unlock(&p->lock);
		pty_pair_put(p);
	}
	return r;
}

int pty_open_controlling(file*fo,pid_t sid){
	pty_pair*p=NULL;
	int r;
	if(unlikely(!fo))RET(EINVAL);
	if(sid<=0)return ENXIO;
	spinlock_lock(&pty_lock);
	for(list*l=list_first(pty_pairs);l&&!p;l=list_next(l)){
		pty_pair*at=container_of(l,pty_pair,node);
		spinlock_lock(&at->lock);
		// held while it is opened, as the list's lock is let go first
		if(at->session==sid&&at->master_live){
			at->refs++;
			p=at;
		}
		spinlock_unlock(&at->lock);
	}
	spinlock_unlock(&pty_lock);
	if(!p)return ENXIO;
	fo->ops=&pty_slave_ops;
	fo->private=NULL;
	r=pty_slave_attach(fo,p);
	pty_pair_put(p);
	return r;
}

static pty_pair*pty_pair_allocate(void){
	pty_pair*p;
	unsigned index;
	int r;
	if(unlikely(!(p=kvzalloc(sizeof(*p)))))return NULL;
	spinlock_lock(&pty_lock);
	for(index=0;index<PTY_COUNT;index++)if(!pty_indices[index])break;
	if(index>=PTY_COUNT){
		spinlock_unlock(&pty_lock);
		kvfree(p);
		errno=ENOSPC;
		return NULL;
	}
	pty_indices[index]=true;
	pty_pair_defaults(p,index);
	task_app_owner_current(&p->owner);
	list_obj_add(&pty_pairs,&p->node);
	spinlock_unlock(&pty_lock);
	if(unlikely((r=pty_pair_publish(p))!=0)){
		spinlock_lock(&pty_lock);
		pty_indices[index]=false;
		list_obj_strip(&pty_pairs,&p->node);
		spinlock_unlock(&pty_lock);
		kvfree(p);
		errno=r;
		return NULL;
	}
	return p;
}

static int pty_master_open(file*fo,void*data){
	pty_pair*p;
	(void)data;
	if(unlikely(!fo))RET(EINVAL);
	if(unlikely(!(p=pty_pair_allocate())))RET(errno?:ENOMEM);
	fo->private=p;
	return 0;
}

static int pty_master_close(file*fo){
	pty_pair*p=fo?fo->private:NULL;
	pid_t foreground=0;
	bool registered=false;
	char name[32];
	int r;
	if(unlikely(!p))return 0;
	spinlock_lock(&p->lock);
	if(p->master_live){
		p->master_live=false;
		foreground=p->foreground;
		p->session=0;
		p->foreground=0;
		registered=p->node_registered;
	}
	spinlock_unlock(&p->lock);
	wait_queue_wake_all(&p->input_wait);
	wait_queue_wake_all(&p->output_space_wait);
	wait_queue_wake_all(&p->state_wait);
	if(foreground>0){
		(void)signal_send_pgrp(foreground,SIGHUP);
		(void)signal_send_pgrp(foreground,SIGCONT);
	}
	if(registered){
		snprintf(name,sizeof(name),"pts/%u",p->index);
		for(unsigned attempt=0;;attempt++){
			r=devfs_unregister(
				name,FILE_CHAR,makedev(PTY_SLAVE_MAJOR,p->index)
			);
			if(r!=EBUSY||attempt>=15)break;
			task_yield();
		}
		if(r==0){
			spinlock_lock(&pty_lock);
			pty_indices[p->index]=false;
			spinlock_lock(&p->lock);
			p->node_registered=false;
			spinlock_unlock(&p->lock);
			spinlock_unlock(&pty_lock);
			pty_pair_put(p);
		}else if(r!=EBUSY)
			log_warn("remove /dev/%s failed: %s",name,strerror(r));
	}
	pty_pair_put(p);
	return 0;
}

const file_operations pty_master_ops={
	.open=pty_master_open,
	.close=pty_master_close,
	.read=pty_master_read,
	.write=pty_master_write,
	.ioctl=pty_master_ioctl,
	.poll=pty_master_poll,
	.set_pos=pty_stream_pos,
	.get_pos=pty_stream_get_pos,
	.get_size=pty_stream_get_size,
};

int pty_open_pair(file **master, file **slave, bool raw)
{
	file *m = NULL, *s = NULL;
	pty_pair *p;
	char path[32];
	int r;

	if (!master || !slave)
		return EINVAL;
	*master = *slave = NULL;
	r = file_open(NULL, &m, "/dev/ptmx", FILE_RW | FILE_NONBLOCK | FILE_NOCTTY);
	if (r)
		return r;
	p = m->private;
	spinlock_lock(&p->lock);
	p->slave_locked = false;
	if (raw) {
		p->termios.c_iflag = 0;
		p->termios.c_oflag = 0;
		p->termios.c_lflag = 0;
	}
	snprintf(path, sizeof(path), "/dev/pts/%u", p->index);
	spinlock_unlock(&p->lock);
	r = file_open(NULL, &s, path, FILE_RW | FILE_NOCTTY);
	if (r) {
		file_unref(m);
		return r;
	}
	*master = m;
	*slave = s;
	return 0;
}

int pty_bind_session(file *slave, pid_t session, pid_t group)
{
	pty_pair *p;
	int r = 0;

	if (!slave || slave->ops != &pty_slave_ops || session <= 0 || group <= 0)
		return EINVAL;
	p = slave->private;
	spinlock_lock(&p->lock);
	if (p->session && p->session != session)
		r = EBUSY;
	else {
		p->session = session;
		p->foreground = group;
	}
	spinlock_unlock(&p->lock);
	return r;
}

int pty_set_window(file *master, unsigned int rows, unsigned int columns)
{
	pty_pair *p;
	pid_t group;

	if (!master || master->ops != &pty_master_ops || rows > UINT16_MAX ||
	    columns > UINT16_MAX)
		return EINVAL;
	p = master->private;
	spinlock_lock(&p->lock);
	p->winsize.ws_row = rows;
	p->winsize.ws_col = columns;
	group = p->foreground;
	spinlock_unlock(&p->lock);
	if (group > 0)
		(void)signal_send_pgrp(group, SIGWINCH);
	return 0;
}
