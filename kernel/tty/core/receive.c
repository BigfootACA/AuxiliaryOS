/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"tty-private.h"
#include<errno.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/task/signal.h>
#include<kernel/task/handoff.h>
#include<kernel/tty/serial.h>

void tty_port_init(tty_port*port,device*backend){
	memzero(port,sizeof(*port));
	port->backend=backend;
	port->lock=(spinlock)spinlock_initiator;
	port->wait=(wait_queue)wait_queue_initiator("tty-input");
	port->receiver_wait=(wait_queue)wait_queue_initiator("tty-receiver");
	port->idle_wait=(wait_queue)wait_queue_initiator("tty-idle");
	spinlock_lock(&backend->lock);
	strlcpy(port->backend_name,backend->id,sizeof(port->backend_name));
	strlcpy(port->driver_name,backend->driver->id,sizeof(port->driver_name));
	port->input_capable=((serial_driver*)backend->driver)->getc||((serial_driver*)backend->driver)->read;
	port->output_capable=((serial_driver*)backend->driver)->putc||((serial_driver*)backend->driver)->write;
	spinlock_unlock(&backend->lock);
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

void tty_input_reset(tty_port*port){
	port->input_len=port->input_pos=port->canonical_start=0;
	port->line_head=port->line_count=0;
	port->input_ready=false;
}

static void tty_complete_line(tty_port*port){
	if(port->line_count<ARRAY_SIZE(port->lines)){
		port->lines[(port->line_head+port->line_count)%ARRAY_SIZE(port->lines)]=(uint16_t)port->input_len;
		port->line_count++;
		port->canonical_start=port->input_len;
	}
	port->input_ready=port->line_count!=0;
}

void tty_rebuild_lines(tty_port*port){
	port->line_head=port->line_count=0;
	port->canonical_start=port->input_pos;
	if(!has_bit(port->termios.c_lflag,ICANON)){
		port->input_ready=port->input_len>port->input_pos;
		return;
	}
	for(size_t index=port->input_pos;index<port->input_len;index++)if(port->input[index]=='\n'){
		port->lines[port->line_count++]=(uint16_t)(index+1);
		port->canonical_start=index+1;
	}
	if(port->input_len==sizeof(port->input)&&port->canonical_start<port->input_len)tty_complete_line(port);
	port->input_ready=port->line_count!=0;
}

static void tty_echo_byte(tty_port*port,uint8_t byte){
	device*backend;
	if(tty_backend_enter(port,&backend))return;
	(void)serial_call_putc(backend,false,byte);
	tty_backend_exit(port);
}

static void tty_echo_control(tty_port*port,uint8_t ch){
	tty_echo_byte(port,'^');
	tty_echo_byte(port,(uint8_t)(ch+'@'));
	tty_echo_byte(port,'\r');
	tty_echo_byte(port,'\n');
}

static void tty_receive_char(tty_port*port,uint8_t ch){
	pid_t pgid=0;
	int sig=0;
	size_t erased=0;
	bool echo=false,echo_char=false,ready=false,stored=false;
	tcflag_t lflag,iflag;
	spinlock_lock(&port->lock);
	if(port->disconnected){
		spinlock_unlock(&port->lock);
		return;
	}
	tty_rx_publish_locked(port,ch);
	lflag=port->termios.c_lflag;
	iflag=port->termios.c_iflag;
	if(ch=='\r'&&(iflag&ICRNL))ch='\n';
	if((lflag&ISIG)&&(ch==port->termios.c_cc[VINTR]||
		ch==port->termios.c_cc[VQUIT]||ch==port->termios.c_cc[VSUSP])){
		sig=ch==port->termios.c_cc[VINTR]?SIGINT:(ch==port->termios.c_cc[VQUIT]?SIGQUIT:SIGTSTP);
		pgid=port->foreground;
		tty_input_reset(port);
		echo=has_bit(lflag,ECHO);
	}else if(has_bit(lflag,ICANON)&&(ch==port->termios.c_cc[VERASE]||ch==8)){
		if(port->input_len>port->canonical_start){
			port->input_len--;
			erased=has_bit(lflag,ECHOE)?1:0;
		}
	}else if(has_bit(lflag,ICANON)&&ch==port->termios.c_cc[VKILL]){
		erased=has_bit(lflag,ECHOK)?port->input_len-port->canonical_start:0;
		port->input_len=port->canonical_start;
	}else if(has_bit(lflag,ICANON)&&ch==port->termios.c_cc[VEOF]){
		tty_complete_line(port);
	}else{
		if(port->input_len==sizeof(port->input)&&port->input_pos>0){
			size_t consumed=port->input_pos;
			memmove(port->input,port->input+port->input_pos,port->input_len-port->input_pos);
			port->input_len-=port->input_pos;
			port->canonical_start-=MIN(port->canonical_start,consumed);
			for(unsigned index=0;index<port->line_count;index++)
				port->lines[(port->line_head+index)%ARRAY_SIZE(port->lines)]-=(uint16_t)consumed;
			port->input_pos=0;
		}
		if(port->input_len<sizeof(port->input)){
			port->input[port->input_len++]=(char)ch;
			echo_char=has_bit(lflag,ECHO);
			stored=true;
		}
		if(!has_bit(lflag,ICANON))port->input_ready=port->input_len>port->input_pos;
		else if((stored&&ch=='\n')||(port->input_len==sizeof(port->input)&&port->canonical_start<port->input_len))
			tty_complete_line(port);
	}
	ready=port->input_ready;
	spinlock_unlock(&port->lock);
	if(ready)wait_queue_wake(&port->wait);
	if(sig){
		if(echo)tty_echo_control(port,ch);
		if(pgid>0)signal_send_pgrp(pgid,sig);
		return;
	}
	while(erased--){
		tty_echo_byte(port,'\b');
		tty_echo_byte(port,' ');
		tty_echo_byte(port,'\b');
	}
	if(echo_char){
		if(ch=='\n')tty_echo_byte(port,'\r');
		tty_echo_byte(port,ch);
	}
}

static int tty_receiver(void*arg){
	tty_port*port=arg;
	bool changed=false;
	for(;;){
		uint8_t ch;
		device*backend;
		int r;
		spinlock_lock(&port->lock);
		while(has_bit(port->termios.c_lflag,ICANON)&&port->input_ready&&!port->subscriber_count&&!port->disconnected)
			if((r=sched_handoff_wait(&port->receiver_wait,&port->lock,NULL,0)))break;
		if(port->disconnected){
			spinlock_unlock(&port->lock);
			break;
		}
		spinlock_unlock(&port->lock);
		sched_handoff_checkpoint();
		if(tty_backend_enter(port,&backend))break;
		r=serial_call_getc(backend,true,&ch);
		tty_backend_exit(port);
		if(r==1)tty_receive_char(port,ch);
		else if(r==-ENODEV||r==-ESRCH)break;
		else{
			if(r==-EAGAIN){
				if(tty_backend_enter(port,&backend))break;
				r=serial_call_rx_event_wait(backend,false);
				tty_backend_exit(port);
				if(r==ENODEV||r==ESRCH)break;
				if(!r)continue;
			}
			task_msleep(1);
		}
	}
	spinlock_lock(&port->lock);
	if(!port->disconnected){
		port->disconnected=true;
		tty_rx_disconnect_locked(port);
		changed=true;
	}
	port->receiver_started=false;
	spinlock_unlock(&port->lock);
	if(changed)tty_inventory_port_changed(port);
	wait_queue_wake_all(&port->wait);
	wait_queue_wake_all(&port->receiver_wait);
	wait_queue_wake_all(&port->idle_wait);
	tty_port_put(port);
	return 0;
}

int tty_start_receiver(tty_port*port){
	int r;
	task*t;
	spinlock_lock(&port->lock);
	while(port->receiver_starting&&!port->disconnected){
		if((r=wait_queue_wait_guarded(&port->idle_wait,&port->lock))){
			spinlock_unlock(&port->lock);
			return r;
		}
	}
	if(port->disconnected){
		spinlock_unlock(&port->lock);
		RET(ENODEV);
	}
	if(!port->input_capable){
		spinlock_unlock(&port->lock);
		RET(ENOTSUP);
	}
	if(port->receiver_started){
		spinlock_unlock(&port->lock);
		return 0;
	}
	port->receiver_starting=true;
	port->references++;
	spinlock_unlock(&port->lock);
	if(unlikely(!(t=task_create_kernel("tty-rx",tty_receiver,port))))goto fail;
	spinlock_lock(&port->lock);
	if(port->disconnected){
		spinlock_unlock(&port->lock);
		task_free(t);
		r=ENODEV;
		goto fail_error;
	}
	port->receiver_started=true;
	spinlock_unlock(&port->lock);
	t->ppid=t->pgid=t->sid=0;
	if(unlikely((r=task_start(t))!=0)){
		task_free(t);
		goto fail_error;
	}
	spinlock_lock(&port->lock);
	port->receiver_starting=false;
	spinlock_unlock(&port->lock);
	wait_queue_wake_all(&port->idle_wait);
	return 0;
fail:
	r=errno?:ENOMEM;
fail_error:
	spinlock_lock(&port->lock);
	port->receiver_started=false;
	port->receiver_starting=false;
	spinlock_unlock(&port->lock);
	wait_queue_wake_all(&port->idle_wait);
	tty_port_put(port);
	RET(r);
}
