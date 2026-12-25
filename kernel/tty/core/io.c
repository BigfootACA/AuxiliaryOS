/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux compatible TTY character devices
 *
 */

#define TAG "tty"
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<termios.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task-api.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/signal.h>
#include<kernel/task/restart.h>
#include<kernel/task/handoff.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/core/driver.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/tty.h>
#include<kernel/task/poll.h>
#include"tty-private.h"

// the serial port that is the controlling terminal of session sid, referenced; NULL for none, *hung when it hung up
static tty_port*controlling_port(pid_t sid,bool*hung){
	tty_port*port=NULL;
	*hung=false;
	if(sid<=0)return NULL;
	spinlock_lock(&tty_ports_lock);
	for(list*entry=list_first(tty_ports);entry&&!port;entry=list_next(entry)){
		tty_port*at=container_of(entry,tty_port,node);
		spinlock_lock(&at->lock);
		if(at->session==sid&&!at->removing){
			if(at->disconnected)*hung=true;
			else{
				at->references++;
				port=at;
			}
		}
		spinlock_unlock(&at->lock);
	}
	spinlock_unlock(&tty_ports_lock);
	return port;
}

static int tty_open(file*fo,void*data){
	tty_endpoint*endpoint=data;
	tty_port*port=endpoint?endpoint->port:NULL,*own=NULL;
	device*backend;
	int r;
	if(unlikely(!fo||!port))RET(EINVAL);
	/*
	 * /dev/tty is the opener's controlling terminal, a serial port or a
	 * PTY, as on Linux, and one that hung up is EIO, as there. Root with
	 * none gets the console, as it always did here, which it may open
	 * anyway; anyone else is refused with ENXIO, as by Linux, rather than
	 * given a console it could set raw or read from.
	 */
	if(!strcmp(endpoint->name,"tty")){
		task*cur=task_current();
		pid_t sid=cur?cur->sid:0;
		bool hung;
		own=controlling_port(sid,&hung);
		if(hung)RET(EIO);
		if(!own&&(r=pty_open_controlling(fo,sid))!=ENXIO)return r;
		if (!own && cur && cur->mm && !task_capable(cur, NS_CAP_SYS_ADMIN))
			RET(ENXIO);
		if(own)port=own;
	}
	if(!own)tty_port_ref(port);
	if((r=tty_backend_enter(port,&backend)))goto fail;
	tty_backend_exit(port);
	if(port->input_capable&&(r=tty_start_receiver(port)))goto fail;
	fo->private=port;
	return 0;
fail:
	tty_port_put(port);
	return r;
}

static int tty_close(file*fo){
	tty_port*port=fo?fo->private:NULL;
	if(fo)fo->private=NULL;
	if(port)tty_port_put(port);
	return 0;
}

static int tty_read(file*fo,void*buff,size_t len,size_t*reads,off_t*pos){
	size_t done=0;
	uint8_t*dst=buff;
	tty_port*port=fo?fo->private:NULL;
	bool nonblock=fo&&has_bit(fo->flags,FILE_NONBLOCK);
	bool resume_receiver=false;
	pid_t session,foreground;
	int error;
	(void)pos;
	if(unlikely(!fo||!buff||!reads||!port))RET(EINVAL);
	*reads=0;
	/* An output-only console (a screen) blocks like a Linux tty that never gets input. */
	if(port->input_capable&&unlikely(tty_start_receiver(port)!=0))RET(errno?:EIO);
	spinlock_lock(&port->lock);
	session=port->session,foreground=port->foreground;
	spinlock_unlock(&port->lock);
	if((error=tty_job_control(session,foreground,SIGTTIN)))RET(error);
	spinlock_lock(&port->lock);
	while(!port->input_ready){
		int r;
		if(port->disconnected||!port->backend){
			spinlock_unlock(&port->lock);
			RET(ENODEV);
		}
		if(nonblock){
			spinlock_unlock(&port->lock);
			RET(EAGAIN);
		}
		if((r=sched_handoff_wait(&port->wait,&port->lock,NULL,0))!=0){
			spinlock_unlock(&port->lock);
			if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
			return r;
		}
	}
	done=MIN(len,port->input_len-port->input_pos);
	if(has_bit(port->termios.c_lflag,ICANON)&&port->line_count){
		size_t boundary=port->lines[port->line_head];
		done=MIN(done,boundary-port->input_pos);
	}
	memcpy(dst,port->input+port->input_pos,done);
	port->input_pos+=done;
	if(has_bit(port->termios.c_lflag,ICANON)&&port->line_count&&port->input_pos==port->lines[port->line_head]){
		port->line_head=(port->line_head+1)%ARRAY_SIZE(port->lines);
		port->line_count--;
		resume_receiver=true;
	}
	if(port->input_pos>=port->input_len&&!port->line_count){
		tty_input_reset(port);
		resume_receiver=true;
	}else port->input_ready=has_bit(port->termios.c_lflag,ICANON)?port->line_count!=0:port->input_len>port->input_pos;
	spinlock_unlock(&port->lock);
	if(resume_receiver)wait_queue_wake(&port->receiver_wait);
	*reads=done;
	return 0;
}

static int tty_write(
	file*fo,const void*buff,size_t len,size_t*writes,off_t*pos
){
	ssize_t r;
	device*backend;
	int error;
	uint32_t flags=0;
	tcflag_t oflag;
	pid_t session,foreground;
	tty_port*port=fo?fo->private:NULL;
	bool nonblock=fo&&has_bit(fo->flags,FILE_NONBLOCK);
	(void)pos;
	if(unlikely(!fo||!buff||!writes||!port))RET(EINVAL);
	*writes=0;
	if(len==0)return 0;
	spinlock_lock(&port->lock);
	if(port->disconnected||!port->backend){
		spinlock_unlock(&port->lock);
		RET(ENODEV);
	}
	oflag=port->termios.c_oflag;
	session=port->session;
	foreground=has_bit(port->termios.c_lflag,TOSTOP)?port->foreground:0;
	spinlock_unlock(&port->lock);
	if((error=tty_job_control(session,foreground,SIGTTOU)))RET(error);
	if((oflag&OPOST)&&(oflag&ONLCR))flags|=SERIAL_WRITE_ONLCR;
	if((error=tty_backend_enter(port,&backend)))return error;
	r=serial_call_write_flags(
		backend,nonblock,(uint8_t*)buff,len,flags
	);
	tty_backend_exit(port);
	if(unlikely(r<0))RET(-r);
	*writes=(size_t)r;
	return 0;
}

static int tty_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
){
	tty_port*port=fo?fo->private:NULL;
	struct termios termios;
	struct winsize winsize;
	size_t queued;
	int integer;
	pid_t pgrp;
	if(unlikely(!port||!mm||!result))RET(EINVAL);
	switch(action){
		case TCGETS:
			spinlock_lock(&port->lock);
			termios=port->termios;
			spinlock_unlock(&port->lock);
			return mm_copy_to_user(mm,value,&termios,sizeof(termios));
		case TCSETS:case TCSETSW:case TCSETSF:
			if(mm_copy_from_user(mm,&termios,value,sizeof(termios))!=0)RET(EFAULT);
			spinlock_lock(&port->lock);
			integer=!!has_bit(port->termios.c_lflag,ICANON);
			port->termios=termios;
			if(action==TCSETSF)tty_input_reset(port);
			else if(integer!=!!has_bit(termios.c_lflag,ICANON))tty_rebuild_lines(port);
			spinlock_unlock(&port->lock);
			wait_queue_wake_all(&port->receiver_wait);
			wait_queue_wake_all(&port->wait);
			return 0;
		case TIOCGWINSZ:
			spinlock_lock(&port->lock);
			winsize=port->winsize;
			spinlock_unlock(&port->lock);
			return mm_copy_to_user(mm,value,&winsize,sizeof(winsize));
		case TIOCSWINSZ:
			if(mm_copy_from_user(mm,&winsize,value,sizeof(winsize))!=0)RET(EFAULT);
			spinlock_lock(&port->lock);
			port->winsize=winsize;
			pgrp=port->foreground;
			spinlock_unlock(&port->lock);
			if(pgrp>0)(void)signal_send_pgrp(pgrp,SIGWINCH);
			return 0;
		case TIOCSCTTY:
		{
			task*current=task_current();
			if(!current||current->pid!=current->sid)RET(EPERM);
			spinlock_lock(&port->lock);
			/*
			 * A live controlling session may only be stolen by the explicit
			 * TIOCSCTTY(1) form. tty_release_session() clears the association
			 * when its leader exits, which is what permits init to start a new
			 * getty after the previous login session ends.
			 */
			if(port->session&&port->session!=current->sid&&
				/* usersns: global; controlling terminals are host-wide. */
				(value!=1||!ns_capable(NULL,NS_CAP_SYS_ADMIN))){
				spinlock_unlock(&port->lock);
				RET(EPERM);
			}
			port->session=current->sid;
			port->foreground=current->pgid;
			spinlock_unlock(&port->lock);
			return 0;
		}
		case TIOCSPGRP:
		{
			task*current=task_current();
			task_info_snapshot info;
			if(mm_copy_from_user(mm,&pgrp,value,sizeof(pgrp))!=0)RET(EFAULT);
			if(pgrp<=0)RET(EINVAL);
			if(!current)RET(ESRCH);
			spinlock_lock(&port->lock);
			integer=!port->session||port->session!=current->sid;
			spinlock_unlock(&port->lock);
			/* A tty without this session as its controlling terminal has no job. */
			if(integer)RET(ENOTTY);
			if(task_info_get(pgrp,&info)!=0||info.pgid!=pgrp)RET(ESRCH);
			if(info.sid!=current->sid)RET(EPERM);
			spinlock_lock(&port->lock);
			if(!port->session||port->session!=current->sid)integer=ENOTTY;
			else port->foreground=pgrp;
			spinlock_unlock(&port->lock);
			return integer;
		}
		case TIOCGPGRP:
		{
			task*current=task_current();
			integer=0;
			spinlock_lock(&port->lock);
			if(!port->session||!current||port->session!=current->sid)
				integer=ENOTTY;
			else pgrp=port->foreground;
			spinlock_unlock(&port->lock);
			if(integer)RET(integer);
			return mm_copy_to_user(mm,value,&pgrp,sizeof(pgrp));
		}
		case FIONREAD:
			spinlock_lock(&port->lock);
			queued=port->input_len-port->input_pos;
			spinlock_unlock(&port->lock);
			integer=queued>INT_MAX?INT_MAX:(int)queued;
			return mm_copy_to_user(mm,value,&integer,sizeof(integer));
		case TIOCOUTQ:
			integer=0;
			return mm_copy_to_user(mm,value,&integer,sizeof(integer));
		case TCFLSH:
			if(value>TCIOFLUSH)RET(EINVAL);
			if(value==TCIFLUSH||value==TCIOFLUSH){
				spinlock_lock(&port->lock);
				tty_input_reset(port);
				spinlock_unlock(&port->lock);
				wait_queue_wake(&port->receiver_wait);
			}
			return 0;
		default:RET(ENOTTY);
	}
}

static int tty_set_pos(file*fo,off_t pos){
	(void)fo;
	(void)pos;
	RET(ESPIPE);
}

static int tty_get_pos(file*fo,off_t*pos){
	(void)fo;
	if(pos)*pos=0;
	RET(ESPIPE);
}

static int tty_get_size(file*fo,size_t*size){
	(void)fo;
	if(unlikely(!size))RET(EINVAL);
	*size=0;
	return 0;
}

static uint32_t tty_poll(file*fo,poll_table*table){
	tty_port*port=fo?fo->private:NULL;
	uint32_t mask=POLLOUT|POLLWRNORM;
	if(unlikely(!port))return POLLNVAL;
	poll_wait_key(
		fo,&port->wait,table,
		POLLIN|POLLRDNORM|POLLERR|POLLHUP
	);
	spinlock_lock(&port->lock);
	if(port->disconnected||!port->backend)mask=POLLERR|POLLHUP;
	else if(port->input_ready)mask|=POLLIN|POLLRDNORM;
	spinlock_unlock(&port->lock);
	return mask;
}

const file_operations tty_ops={
	.open=tty_open,
	.close=tty_close,
	.read=tty_read,
	.write=tty_write,
	.ioctl=tty_ioctl,
	.poll=tty_poll,
	.set_pos=tty_set_pos,
	.get_pos=tty_get_pos,
	.get_size=tty_get_size,
};

void tty_release_session(pid_t sid){
	list*l;
	if(unlikely(sid<=0))return;
	spinlock_lock(&tty_ports_lock);
	if((l=list_first(tty_ports)))do{
		container_val(port,l,tty_port,node);
		spinlock_lock(&port->lock);
		if(port->session==sid){
			port->session=0;
			port->foreground=0;
			/* Input typed for the old session must not reach the next login. */
			tty_input_reset(port);
		}
		spinlock_unlock(&port->lock);
		wait_queue_wake_all(&port->receiver_wait);
	}while((l=list_next(l)));
	spinlock_unlock(&tty_ports_lock);
	pty_release_session(sid);
}
