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
#include<kernel/log.h>
#include<kernel/spinlock.h>
#include<kernel/context.h>
#include<kernel/task.h>
#include<kernel/filesystem.h>
#include<kernel/vma.h>
#include<kernel/signal.h>
#include<kernel/devtmpfs.h>
#include<kernel/driver.h>
#include<kernel/driver/serial.h>
#include<kernel/tty.h>
#include<kernel/poll.h>

typedef struct tty_port{
	list node;
	device*backend;
	struct termios termios;
	struct winsize winsize;
	spinlock lock;
	wait_queue wait;
	pid_t session;
	pid_t foreground;
	char input[1024];
	size_t input_len;
	size_t input_pos;
	bool input_ready;
	bool receiver_started;
}tty_port;

static bool initialized=false;
static list*tty_ports=NULL;
static spinlock tty_ports_lock=spinlock_initiator;

static void tty_port_init(tty_port*port,device*backend){
	memzero(port,sizeof(*port));
	port->backend=backend;
	port->lock=(spinlock)spinlock_initiator;
	port->wait=(wait_queue)wait_queue_initiator("tty-input");
	port->termios.c_iflag=ICRNL|IXON;
	port->termios.c_oflag=OPOST|ONLCR;
	port->termios.c_cflag=CS8|CREAD|HUPCL|CLOCAL;
	port->termios.c_lflag=ISIG|ICANON|ECHO|ECHOE|ECHOK|IEXTEN;
	port->termios.c_cc[VINTR]=3;
	port->termios.c_cc[VQUIT]=28;
	port->termios.c_cc[VERASE]=127;
	port->termios.c_cc[VKILL]=21;
	port->termios.c_cc[VEOF]=4;
	port->termios.c_cc[VSTART]=17;
	port->termios.c_cc[VSTOP]=19;
	port->termios.c_cc[VSUSP]=26;
	port->winsize.ws_row=24;
	port->winsize.ws_col=80;
}

static void tty_echo_control(tty_port*port,uint8_t ch){
	serial_call_putc(port->backend,false,'^');
	serial_call_putc(port->backend,false,(uint8_t)(ch+'@'));
	serial_call_putc(port->backend,false,'\r');
	serial_call_putc(port->backend,false,'\n');
}

static void tty_receive_char(tty_port*port,uint8_t ch){
	pid_t pgid=0;int sig=0;size_t erased=0;
	bool echo=false,echo_char=false,ready=false;
	spinlock_lock(&port->lock);
	tcflag_t lflag=port->termios.c_lflag,iflag=port->termios.c_iflag;
	if(ch=='\r'&&(iflag&ICRNL))ch='\n';
	if((lflag&ISIG)&&(ch==port->termios.c_cc[VINTR]||
	   ch==port->termios.c_cc[VQUIT]||ch==port->termios.c_cc[VSUSP])){
		sig=ch==port->termios.c_cc[VINTR]?SIGINT:
			(ch==port->termios.c_cc[VQUIT]?SIGQUIT:SIGTSTP);
		pgid=port->foreground;port->input_len=port->input_pos=0;
		port->input_ready=false;echo=has_bit(lflag,ECHO);
	}else if(has_bit(lflag,ICANON)&&(ch==port->termios.c_cc[VERASE]||ch==8)){
		if(port->input_len>0)port->input_len--,erased=has_bit(lflag,ECHOE)?1:0;
	}else if(has_bit(lflag,ICANON)&&ch==port->termios.c_cc[VKILL]){
		erased=has_bit(lflag,ECHOK)?port->input_len:0;port->input_len=0;
	}else if(has_bit(lflag,ICANON)&&ch==port->termios.c_cc[VEOF]){
		port->input_ready=true;
	}else{
		if(port->input_len==sizeof(port->input)&&port->input_pos>0){
			memmove(port->input,port->input+port->input_pos,port->input_len-port->input_pos);
			port->input_len-=port->input_pos;port->input_pos=0;
		}
		if(port->input_len<sizeof(port->input)){
			port->input[port->input_len++]=(char)ch;echo_char=has_bit(lflag,ECHO);
		}
		if(!has_bit(lflag,ICANON)||ch=='\n'||port->input_len==sizeof(port->input))
			port->input_ready=true;
	}
	ready=port->input_ready;
	spinlock_unlock(&port->lock);
	if(ready)wait_queue_wake(&port->wait);
	if(sig){if(echo)tty_echo_control(port,ch);if(pgid>0)signal_send_pgrp(pgid,sig);return;}
	while(erased--){serial_call_putc(port->backend,false,'\b');serial_call_putc(port->backend,false,' ');serial_call_putc(port->backend,false,'\b');}
	if(echo_char){if(ch=='\n')serial_call_putc(port->backend,false,'\r');serial_call_putc(port->backend,false,ch);}
}

static int tty_receiver(void*arg){
	tty_port*port=arg;
	for(;;){
		uint8_t ch;int r;
		spinlock_lock(&port->lock);
		while(has_bit(port->termios.c_lflag,ICANON)&&port->input_ready)
			if((r=wait_queue_wait_guarded(
				&port->wait,&port->lock
			))!=0)break;
		spinlock_unlock(&port->lock);
		r=serial_call_getc(port->backend,true,&ch);
		if(r==1)tty_receive_char(port,ch);
		else if(r!=-EAGAIN||serial_call_rx_event_wait(
			port->backend,false
		)!=0)task_msleep(1);
	}
	return 0;
}

static int tty_start_receiver(tty_port*port){
	int r;task*t;
	spinlock_lock(&port->lock);
	if(port->receiver_started){spinlock_unlock(&port->lock);return 0;}
	port->receiver_started=true;
	spinlock_unlock(&port->lock);
	if(unlikely(!(t=task_create_kernel("tty-rx",tty_receiver,port))))goto fail;
	/* The permanent kernel receiver is not a waitable child of its opener. */
	t->ppid=t->pgid=t->sid=0;
	if(unlikely((r=task_start(t))!=0)){task_free(t);goto fail_error;}
	return 0;
	fail:
	r=errno?:ENOMEM;
	fail_error:
	spinlock_lock(&port->lock);port->receiver_started=false;spinlock_unlock(&port->lock);
	RET(r);
}

static int tty_open(file*fo,void*data){
	tty_port*port=data;
	if(unlikely(!fo||!port))RET(EINVAL);
	fo->private=port;
	if(unlikely(!port->backend))RET(ENODEV);
	return 0;
}

static int tty_read(file*fo,void*buff,size_t len,size_t*reads){
	size_t done=0;
	uint8_t*dst=buff;
	tty_port*port=fo?fo->private:NULL;
	bool nonblock=fo&&has_bit(fo->flags,FILE_NONBLOCK);
	task*cur=task_current();
	if(unlikely(!fo||!buff||!reads||!port||!port->backend))RET(EINVAL);
	*reads=0;
	if(unlikely(tty_start_receiver(port)!=0))RET(errno?:EIO);
	spinlock_lock(&port->lock);
	if(port->foreground&&cur&&cur->pgid!=port->foreground){
		pid_t pgid=cur->pgid;
		spinlock_unlock(&port->lock);
		signal_send_pgrp(pgid,SIGTTIN);
		RET(EINTR);
	}
	while(!port->input_ready){
		int r;
		if(nonblock){spinlock_unlock(&port->lock);RET(EAGAIN);}
		if((r=wait_queue_wait_guarded(&port->wait,&port->lock))!=0){
			spinlock_unlock(&port->lock);return r;
		}
	}
	done=MIN(len,port->input_len-port->input_pos);
	memcpy(dst,port->input+port->input_pos,done);
	port->input_pos+=done;
	if(port->input_pos>=port->input_len){
		port->input_len=port->input_pos=0;
		port->input_ready=false;
	}
	spinlock_unlock(&port->lock);
	wait_queue_wake(&port->wait);
	*reads=done;
	return 0;
}

static int tty_write(file*fo,const void*buff,size_t len,size_t*writes){
	ssize_t r;
	uint32_t flags=0;
	tcflag_t oflag;
	tty_port*port=fo?fo->private:NULL;
	bool nonblock=fo&&has_bit(fo->flags,FILE_NONBLOCK);
	if(unlikely(!fo||!buff||!writes||!port||!port->backend))RET(EINVAL);
	*writes=0;
	if(len==0)return 0;
	spinlock_lock(&port->lock);
	oflag=port->termios.c_oflag;
	spinlock_unlock(&port->lock);
	if((oflag&OPOST)&&(oflag&ONLCR))flags|=SERIAL_WRITE_ONLCR;
	r=serial_call_write_flags(
		port->backend,nonblock,(uint8_t*)buff,len,flags
	);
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
			port->termios=termios;
			spinlock_unlock(&port->lock);
			return 0;
		case TIOCGWINSZ:
			spinlock_lock(&port->lock);
			winsize=port->winsize;
			spinlock_unlock(&port->lock);
			return mm_copy_to_user(mm,value,&winsize,sizeof(winsize));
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
			if(port->session&&port->session!=current->sid&&value!=1){
				spinlock_unlock(&port->lock);
				RET(EPERM);
			}
			port->session=current->sid;
			port->foreground=current->pgid;
			spinlock_unlock(&port->lock);
			return 0;
		}
		case TIOCSPGRP:
			if(mm_copy_from_user(mm,&pgrp,value,sizeof(pgrp))!=0)RET(EFAULT);
			if(pgrp<=0)RET(EINVAL);
			spinlock_lock(&port->lock);
			port->foreground=pgrp;
			spinlock_unlock(&port->lock);
			return 0;
		case TIOCGPGRP:
			spinlock_lock(&port->lock);
			pgrp=port->foreground;
			spinlock_unlock(&port->lock);
			return mm_copy_to_user(mm,value,&pgrp,sizeof(pgrp));
		default:RET(ENOTTY);
	}
}

static int tty_set_pos(file*fo,off_t pos){
	(void)fo;(void)pos;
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
	if(unlikely(!port||!port->backend))return POLLNVAL;
	poll_wait(fo,&port->wait,table);
	spinlock_lock(&port->lock);
	if(port->input_ready)mask|=POLLIN|POLLRDNORM;
	spinlock_unlock(&port->lock);
	return mask;
}

static const file_operations tty_ops={
	.open=tty_open,
	.read=tty_read,
	.write=tty_write,
	.ioctl=tty_ioctl,
	.poll=tty_poll,
	.set_pos=tty_set_pos,
	.get_pos=tty_get_pos,
	.get_size=tty_get_size,
};

static bool serial_output(device*dev){
	serial_driver*drv;
	if(!dev||!dev->driver||dev->status!=DEVICE_STARTED)return false;
	if(dev->driver->type!=DRIVER_SERIAL)return false;
	drv=(serial_driver*)dev->driver;
	return drv->putc||drv->write;
}

typedef struct tty_class{
	const char*name_prefix;
	unsigned major;
	unsigned minor;
	unsigned next_index;
	unsigned count;
}tty_class;

static int tty_register(const char*name,unsigned major_no,unsigned minor_no,device*backend){
	int r;
	tty_port*port;
	mode_t mode=S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP;
	if(unlikely(!(port=zalloc(sizeof(*port)))))RET(ENOMEM);
	tty_port_init(port,backend);
	r=devfs_register(
		name,FILE_CHAR,makedev(major_no,minor_no),mode,
		&tty_ops,port
	);
	if(unlikely(r!=0))free(port);
	else{
		spinlock_lock(&tty_ports_lock);
		list_obj_add(&tty_ports,&port->node);
		spinlock_unlock(&tty_ports_lock);
	}
	return r;
}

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
			port->input_len=port->input_pos=0;
			port->input_ready=false;
		}
		spinlock_unlock(&port->lock);
	}while((l=list_next(l)));
	spinlock_unlock(&tty_ports_lock);
}

static tty_class*tty_find_class(
	tty_class*classes,size_t count,const serial_tty*meta
){
	size_t i;
	for(i=0;i<count;i++)if(
		classes[i].major==meta->major&&
		classes[i].minor==meta->minor&&
		!strcmp(classes[i].name_prefix,meta->name_prefix)
	)return &classes[i];
	return NULL;
}

static int tty_register_backend(
	device*backend,tty_class*classes,size_t*class_count,size_t class_max,
	unsigned*registered
){
	int r;
	unsigned i,index;
	char name[32];
	tty_class*class;
	const serial_tty*meta;
	serial_driver*driver=(serial_driver*)backend->driver;
	meta=&driver->tty;
	if(!meta->name_prefix||!meta->name_prefix[0]||meta->count==0)return 0;
	class=tty_find_class(classes,*class_count,meta);
	if(!class){
		if(unlikely(*class_count>=class_max))RET(ENOSPC);
		class=&classes[(*class_count)++];
		class->name_prefix=meta->name_prefix;
		class->major=meta->major;
		class->minor=meta->minor;
		class->next_index=meta->index;
		class->count=0;
	}
	for(i=0;i<meta->count;i++){
		index=class->next_index++;
		snprintf(name,sizeof(name),"%s%u",meta->name_prefix,index);
		if(unlikely((r=tty_register(
			name,meta->major,meta->minor+class->count,backend
		))!=0))RET(r);
		class->count++;
		(*registered)++;
	}
	return 0;
}

int tty_init(void){
	int r;
	unsigned registered=0;
	list_ext*l;
	tty_class classes[16];
	size_t class_count=0;
	device*first=NULL,*physical=NULL,*boot=NULL,*console;
	if(initialized)return 0;
	memzero(classes,sizeof(classes));
	if((l=list_first_ext(drv_devices)))do{
		LIST_DATA_DECLARE(dev,l,device*);
		if(!serial_output(dev))continue;
		if(!first)first=dev;
		if(!physical&&dev->features.console)physical=dev;
		if(!boot&&dev->features.console&&dev->features.early)boot=dev;
		if(unlikely((r=tty_register_backend(
			dev,classes,&class_count,ARRAYLEN(classes),&registered
		))!=0))RET(r);
	}while((l=list_next_ext(l)));
	console=boot?:physical?:first;
	if(unlikely(!console))RET(ENODEV);
	if(unlikely((r=tty_register("console",5,1,console))!=0))RET(r);
	initialized=true;
	log_info(
		"registered %u tty devices, /dev/console uses %s",
		registered,console->id
	);
	return 0;
}
