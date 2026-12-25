/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Unix98 pseudo terminals.  /dev/ptmx allocates a pair and publishes its
 * slave as /dev/pts/N.  The slave owns the terminal line discipline while
 * the master carries the byte stream used by terminal servers and emulators.
 */

#define TAG "pty"
#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<poll.h>
#include<stdbool.h>
#include<stddef.h>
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
#include<kernel/task/restart.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/handoff.h>
#include<kernel/tty/tty.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/memory.h>
#include "pty-private.h"

spinlock pty_lock=spinlock_initiator;
list*pty_pairs=NULL;
bool pty_indices[PTY_COUNT];
bool pty_initialized=false;

void pty_pair_defaults(pty_pair*p,unsigned index){
	memzero(p,sizeof(*p));
	p->lock=(spinlock)spinlock_initiator;
	p->input_wait=(wait_queue)wait_queue_initiator("pty-input");
	p->input_space_wait=(wait_queue)wait_queue_initiator("pty-input-space");
	p->output_wait=(wait_queue)wait_queue_initiator("pty-output");
	p->output_space_wait =
		(wait_queue)wait_queue_initiator("pty-output-space");
	p->state_wait = (wait_queue)wait_queue_initiator("pty-state");
	p->output_write_lock = (mutex)mutex_initiator("pty-output-write");
	p->index = index;
	p->refs = 1;
	p->master_live = true;
	p->slave_locked = true;
	p->termios.c_iflag = ICRNL | IXON;
	p->termios.c_oflag=OPOST|ONLCR;
	p->termios.c_cflag=B38400|CS8|CREAD;
	p->termios.c_lflag=ISIG|ICANON|ECHO|ECHOE|ECHOK|IEXTEN;
	p->termios.c_cc[VINTR]=3;
	p->termios.c_cc[VQUIT]=28;
	p->termios.c_cc[VERASE]=127;
	p->termios.c_cc[VKILL]=21;
	p->termios.c_cc[VEOF]=4;
	p->termios.c_cc[VMIN]=1;
	p->termios.c_cc[VTIME]=0;
	p->termios.c_cc[VSTART]=17;
	p->termios.c_cc[VSTOP]=19;
	p->termios.c_cc[VSUSP]=26;
	p->winsize.ws_row=24;
	p->winsize.ws_col=80;
}

void pty_pair_put(pty_pair*p){
	bool release=false;
	if(unlikely(!p))return;
	spinlock_lock(&pty_lock);
	spinlock_lock(&p->lock);
	if(WARN_ON(!p->refs)){
		spinlock_unlock(&p->lock);
		spinlock_unlock(&pty_lock);
		return;
	}
	release=--p->refs==0;
	if(release)list_obj_strip(&pty_pairs,&p->node);
	spinlock_unlock(&p->lock);
	spinlock_unlock(&pty_lock);
	if(release)kvfree(p);
}

static size_t pty_input_tail(const pty_pair*p){
	return (p->input_head+p->input_count)%PTY_INPUT_SIZE;
}

static pty_input_event*pty_input_at(pty_pair*p,size_t offset){
	return &p->input[(p->input_head+offset)%PTY_INPUT_SIZE];
}

static void pty_input_pop(pty_pair*p){
	if(unlikely(!p->input_count))return;
	p->input_head=(p->input_head+1)%PTY_INPUT_SIZE;
	p->input_count--;
}

static bool pty_input_put(pty_pair*p,uint8_t value,bool eof,bool eol){
	pty_input_event*event;
	if(p->input_count>=PTY_INPUT_SIZE)return false;
	event=&p->input[pty_input_tail(p)];
	event->value=value;
	event->eof=eof;
	event->eol=eol;
	event->push=false;
	p->input_count++;
	return true;
}

bool pty_input_canonical_ready(const pty_pair*p){
	size_t i;
	for(i=0;i<p->input_count;i++){
		const pty_input_event*event=&p->input[
			(p->input_head+i)%PTY_INPUT_SIZE
		];
		if(event->eof||event->eol||event->push)return true;
	}
	return false;
}

bool pty_slave_read_ready(const pty_pair*p){
	if(!p->input_count)return !p->master_live;
	if(!has_bit(p->termios.c_lflag,ICANON))return true;
	return pty_input_canonical_ready(p)||!p->master_live;
}

size_t pty_input_readable(const pty_pair*p){
	size_t i,bytes=0;
	for(i=0;i<p->input_count;i++){
		const pty_input_event*event=&p->input[
			(p->input_head+i)%PTY_INPUT_SIZE
		];
		if(event->eof)break;
		bytes++;
		if(has_bit(p->termios.c_lflag,ICANON)&&(event->eol||event->push))break;
	}
	return bytes;
}

static size_t pty_output_tail(const pty_pair*p){
	return (p->output_head+p->output_count)%PTY_OUTPUT_SIZE;
}

static bool pty_output_put(pty_pair*p,uint8_t value){
	if(p->output_count>=PTY_OUTPUT_SIZE)return false;
	p->output[pty_output_tail(p)]=value;
	p->output_count++;
	return true;
}

static void pty_output_echo(pty_pair*p,uint8_t value){
	if(value=='\n'&&has_bit(p->termios.c_oflag,OPOST)&&has_bit(p->termios.c_oflag,ONLCR)){
		if(PTY_OUTPUT_SIZE-p->output_count<2)return;
		pty_output_put(p,'\r');
	}
	(void)pty_output_put(p,value);
}

static void pty_echo_erase(pty_pair*p){
	if(PTY_OUTPUT_SIZE-p->output_count<3)return;
	pty_output_put(p,'\b');
	pty_output_put(p,' ');
	pty_output_put(p,'\b');
}

static bool pty_input_erase(pty_pair*p){
	pty_input_event*last;
	if(!p->input_count)return false;
	last=pty_input_at(p,p->input_count-1);
	if(last->eol||last->eof||last->push)return false;
	p->input_count--;
	return true;
}

/* Return false only when this byte needs an input slot and none is free. */
static bool pty_receive_char_locked(
	pty_pair*p,uint8_t value,pid_t*signal_group,int*signal_number,
	bool*input_changed,bool*output_changed
){
	tcflag_t iflag=p->termios.c_iflag,lflag=p->termios.c_lflag;
	bool canonical=has_bit(lflag,ICANON),echo=has_bit(lflag,ECHO);
	if(value=='\r'){
		if(has_bit(iflag,IGNCR))return true;
		if(has_bit(iflag,ICRNL))value='\n';
	}else if(value=='\n'&&has_bit(iflag,INLCR))value='\r';
	if(has_bit(lflag,ISIG)&&(
		value==p->termios.c_cc[VINTR]||value==p->termios.c_cc[VQUIT]||
		value==p->termios.c_cc[VSUSP]
	)){
		*signal_number=value==p->termios.c_cc[VINTR]?SIGINT:
			(value==p->termios.c_cc[VQUIT]?SIGQUIT:SIGTSTP);
		*signal_group=p->foreground;
		p->input_head=p->input_count=0;
		*input_changed=true;
		if(echo){
			if(PTY_OUTPUT_SIZE-p->output_count>=4){
				pty_output_put(p,'^');
				pty_output_put(p,(uint8_t)(value+'@'));
				pty_output_echo(p,'\n');
				*output_changed=true;
			}
		}
		return true;
	}
	if(canonical&&(value==p->termios.c_cc[VERASE]||value==8)){
		if(pty_input_erase(p)){
			*input_changed=true;
			if(echo&&has_bit(lflag,ECHOE)){
				pty_echo_erase(p);
				*output_changed=true;
			}
		}
		return true;
	}
	if(canonical&&value==p->termios.c_cc[VKILL]){
		bool erased=false;
		while(pty_input_erase(p)){
			erased=true;
			if(echo&&has_bit(lflag,ECHOE))pty_echo_erase(p);
		}
		if(erased){
			*input_changed=true;
			*output_changed|=echo;
		}
		if(echo&&has_bit(lflag,ECHOK)){
			pty_output_echo(p,'\n');
			*output_changed=true;
		}
		return true;
	}
	if(canonical&&value==p->termios.c_cc[VEOF]){
		if(p->input_count>=PTY_INPUT_SIZE&&!pty_input_canonical_ready(p))
			p->input_count--;
		if(!pty_input_put(p,0,true,false))return false;
		*input_changed=true;
		return true;
	}
	if(canonical&&p->input_count>=PTY_INPUT_SIZE-1&&
		!pty_input_canonical_ready(p)){
		if(value=='\n'){
			if(p->input_count>=PTY_INPUT_SIZE)p->input_count--;
		}else{
			if(echo){
				pty_output_echo(p,value);
				*output_changed=true;
			}
			return true;
		}
	}
	if(!pty_input_put(p,value,false,canonical&&value=='\n'))return false;
	*input_changed=true;
	if(echo){
		pty_output_echo(p,value);
		*output_changed=true;
	}
	return true;
}

int pty_stream_pos(file*fo,off_t pos){
	(void)fo;
	(void)pos;
	RET(ESPIPE);
}

int pty_stream_get_pos(file*fo,off_t*pos){
	(void)fo;
	if(pos)*pos=0;
	RET(ESPIPE);
}

int pty_stream_get_size(file*fo,size_t*size){
	(void)fo;
	if(unlikely(!size))RET(EINVAL);
	*size=0;
	return 0;
}

int pty_master_read(
	file*fo,void*buffer,size_t length,size_t*reads,off_t*pos
){
	pty_pair*p=fo?fo->private:NULL;
	uint8_t*out=buffer;
	size_t count=0;
	bool nonblock=fo&&has_bit(fo->flags,FILE_NONBLOCK);
	(void)pos;
	if(unlikely(!p||!reads||(!buffer&&length)))RET(EINVAL);
	*reads=0;
	if(!length)return 0;
	spinlock_lock(&p->lock);
	while(!p->output_count){
		int r;
		if(p->slave_ever_opened&&!p->slave_opens){
			spinlock_unlock(&p->lock);
			return 0;
		}
		if(nonblock){
			spinlock_unlock(&p->lock);
			RET(EAGAIN);
		}
		if((r=sched_handoff_wait(&p->output_wait,&p->lock,NULL,0))!=0){
			spinlock_unlock(&p->lock);
			if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
			return r;
		}
	}
	while(count<length&&p->output_count){
		out[count++]=p->output[p->output_head];
		p->output_head=(p->output_head+1)%PTY_OUTPUT_SIZE;
		p->output_count--;
	}
	spinlock_unlock(&p->lock);
	if(count)wait_queue_wake_all(&p->output_space_wait);
	*reads=count;
	return 0;
}

int pty_master_write(
	file*fo,const void*buffer,size_t length,size_t*writes,off_t*pos
){
	pty_pair*p=fo?fo->private:NULL;
	const uint8_t*input=buffer;
	size_t count=0;
	bool nonblock=fo&&has_bit(fo->flags,FILE_NONBLOCK);
	(void)pos;
	if(unlikely(!p||!writes||(!buffer&&length)))RET(EINVAL);
	*writes=0;
	if(!length)return 0;
	while(count<length){
		pid_t signal_group=0;
		int signal_number=0,r;
		bool input_changed=false,output_changed=false;
		spinlock_lock(&p->lock);
		if(p->slave_ever_opened&&!p->slave_opens){
			spinlock_unlock(&p->lock);
			if(count)break;
			RET(EIO);
		}
		while(!pty_receive_char_locked(
			p,input[count],&signal_group,&signal_number,
			&input_changed,&output_changed
		)){
			if(nonblock){
				spinlock_unlock(&p->lock);
				if(count)goto done;
				RET(EAGAIN);
			}
			if((r=sched_handoff_wait(
				&p->input_space_wait,&p->lock,NULL,0
			))!=0){
				spinlock_unlock(&p->lock);
				if(count)goto done;
				if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
				return r;
			}
			if(p->slave_ever_opened&&!p->slave_opens){
				spinlock_unlock(&p->lock);
				if(count)goto done;
				RET(EIO);
			}
		}
		spinlock_unlock(&p->lock);
		count++;
		if(input_changed)wait_queue_wake_all(&p->input_wait);
		if(input_changed)wait_queue_wake_all(&p->input_space_wait);
		if(output_changed)wait_queue_wake_all(&p->output_wait);
		if(signal_number&&signal_group>0)
			(void)signal_send_pgrp(signal_group,signal_number);
	}
done:
	*writes=count;
	return 0;
}

int pty_slave_read(
	file*fo,void*buffer,size_t length,size_t*reads,off_t*pos
){
	pty_pair*p=fo?fo->private:NULL;
	uint8_t*out=buffer;
	size_t count=0;
	bool nonblock=fo&&has_bit(fo->flags,FILE_NONBLOCK);
	pid_t session,foreground;
	int error;
	(void)pos;
	if(unlikely(!p||!reads||(!buffer&&length)))RET(EINVAL);
	*reads=0;
	if(!length)return 0;
	spinlock_lock(&p->lock);
	session=p->session,foreground=p->foreground;
	spinlock_unlock(&p->lock);
	if((error=tty_job_control(session,foreground,SIGTTIN)))RET(error);
	spinlock_lock(&p->lock);
	if(!has_bit(p->termios.c_lflag,ICANON)&&p->termios.c_cc[VMIN]==0&&p->termios.c_cc[VTIME]==0&&!p->input_count){
		spinlock_unlock(&p->lock);
		return 0;
	}
	while(!pty_slave_read_ready(p)){
		int r;
		if(nonblock){
			spinlock_unlock(&p->lock);
			RET(EAGAIN);
		}
		if((r=sched_handoff_wait(&p->input_wait,&p->lock,NULL,0))!=0){
			spinlock_unlock(&p->lock);
			if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
			return r;
		}
	}
	while(count<length&&p->input_count){
		pty_input_event*event=pty_input_at(p,0);
		bool stop=event->eof||
			(has_bit(p->termios.c_lflag,ICANON)&&(event->eol||event->push));
		if(!event->eof)out[count++]=event->value;
		pty_input_pop(p);
		if(stop)break;
	}
	spinlock_unlock(&p->lock);
	wait_queue_wake_all(&p->input_space_wait);
	*reads=count;
	return 0;
}

static int pty_slave_write_locked(file *fo, const void *buffer, size_t length,
				  size_t *writes)
{
	pty_pair *p = fo ? fo->private : NULL;
	const uint8_t *input = buffer;
	size_t count = 0;
	bool nonblock = fo && has_bit(fo->flags, FILE_NONBLOCK);
	pid_t session, foreground;
	int r = 0;

	if (unlikely(!p || !writes || (!buffer && length)))
		RET(EINVAL);
	*writes = 0;
	if (!length)
		return 0;
	spinlock_lock(&p->lock);
	session = p->session;
	foreground = has_bit(p->termios.c_lflag, TOSTOP) ? p->foreground : 0;
	spinlock_unlock(&p->lock);
	if ((r = tty_job_control(session, foreground, SIGTTOU)))
		RET(r);
	while (count < length) {
		size_t produced = 0;
		spinlock_lock(&p->lock);
		if (!p->master_live) {
			spinlock_unlock(&p->lock);
			if (!count)
				r = EIO;
			break;
		}
		while (count < length) {
			size_t free = PTY_OUTPUT_SIZE - p->output_count;
			size_t need =
				input[count] == '\n' &&
						has_bit(p->termios.c_oflag,
							OPOST) &&
						has_bit(p->termios.c_oflag,
							ONLCR) ?
					2 :
					1;

			if (free < need) {
				if (nonblock) {
					r = EAGAIN;
					break;
				}
				r = sched_handoff_wait(&p->output_space_wait,
						       &p->lock, NULL, 0);
				if (r)
					break;
				if (!p->master_live) {
					r = EIO;
					break;
				}
				continue;
			}
			if (need == 2)
				pty_output_put(p, '\r');
			pty_output_put(p, input[count++]);
			produced += need;
		}
		spinlock_unlock(&p->lock);
		if (produced)
			wait_queue_wake_all(&p->output_wait);
		if (r)
			break;
	}
	*writes = count;
	if (count && r)
		r = 0;
	if (r == EINTR)
		syscall_restart_mark(SYSCALL_RESTART_SYS);
	return r;
}

int pty_slave_write(file *fo, const void *buffer, size_t length, size_t *writes,
		    off_t *pos)
{
	pty_pair *p = fo ? fo->private : NULL;
	int r;
	(void)pos;
	if (unlikely(!p))
		RET(EINVAL);
	if (writes)
		*writes = 0;
	if (has_bit(fo->flags, FILE_NONBLOCK)) {
		r = mutex_trylock(&p->output_write_lock);
		if (r)
			RET(EAGAIN);
	} else {
		r = mutex_lock(&p->output_write_lock);
		if (r == EINTR)
			syscall_restart_mark(SYSCALL_RESTART_SYS);
		if (r)
			return r;
	}
	r = pty_slave_write_locked(fo, buffer, length, writes);
	mutex_unlock(&p->output_write_lock);
	return r;
}

int pty_slave_write_user(file *fo, mm_struct *mm, uintn_t buffer, size_t length,
			 size_t *writes)
{
	pty_pair *p = fo ? fo->private : NULL;
	uint8_t chunk[512];
	size_t done = 0;
	int r = 0;

	if (unlikely(!p || !mm || !writes))
		RET(EINVAL);
	*writes = 0;
	if (!length)
		return 0;
	if (buffer > UINTN_MAX - length)
		RET(EFAULT);
	if (has_bit(fo->flags, FILE_NONBLOCK)) {
		r = mutex_trylock(&p->output_write_lock);
		if (r)
			RET(EAGAIN);
	} else {
		r = mutex_lock(&p->output_write_lock);
		if (r == EINTR)
			syscall_restart_mark(SYSCALL_RESTART_SYS);
		if (r)
			return r;
	}
	while (done < length) {
		size_t want = MIN(length - done, sizeof(chunk)), put = 0;

		if (buffer > UINTN_MAX - done) {
			r = EFAULT;
			break;
		}
		if (mm_copy_from_user(mm, chunk, buffer + done, want) != 0) {
			r = EFAULT;
			break;
		}
		r = pty_slave_write_locked(fo, chunk, want, &put);
		done += put;
		if (r || put < want)
			break;
	}
	mutex_unlock(&p->output_write_lock);
	*writes = done;
	if (done && r)
		r = 0;
	return r;
}
