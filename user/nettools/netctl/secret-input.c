/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdlib.h>
#include<string.h>
#include<termios.h>
#include<unistd.h>
#include"../nettools.h"
#include"netctl.h"

#define SECRET_TEXT_MAX 512U

static int secret_tty=-1;
static struct termios secret_saved;

static void secret_signal(int number){
	if(secret_tty>=0)tcsetattr(secret_tty,TCSAFLUSH,&secret_saved);
	_exit(128+number);
}

int netctl_read_secret(int fd,bool hex,uint8_t*out,size_t capacity,
	size_t*length){
	char text[SECRET_TEXT_MAX+2];
	struct sigaction action={.sa_handler=secret_signal};
	struct sigaction old_int,old_term,old_hup;
	struct termios hidden;
	bool restore=false,prompt=false;
	size_t used=0;
	int r=0;
	if(!out||!length||!capacity)return EINVAL;
	*length=0;
	if(fd<0){
		if((fd=open("/dev/tty",O_RDWR|O_CLOEXEC|O_NOCTTY))<0)return errno;
		if(tcgetattr(fd,&secret_saved)<0||tcgetattr(fd,&hidden)<0){
			r=errno;close(fd);return r;
		}
		hidden.c_lflag&=~ECHO;
		if(tcsetattr(fd,TCSAFLUSH,&hidden)<0){r=errno;close(fd);return r;}
		secret_tty=fd;restore=true;prompt=true;
		sigaction(SIGINT,&action,&old_int);
		sigaction(SIGTERM,&action,&old_term);
		sigaction(SIGHUP,&action,&old_hup);
		if(write(fd,"Secret: ",8)<0){r=errno;goto done;}
	}
	while(used<sizeof(text)-1){
		ssize_t got=read(fd,text+used,sizeof(text)-1-used);
		if(got<0){if(errno==EINTR)continue;r=errno;goto done;}
		if(!got)break;
		used+=(size_t)got;
		if(memchr(text+used-got,'\n',(size_t)got))break;
	}
	if(used==sizeof(text)-1&&!memchr(text,'\n',used)){r=E2BIG;goto done;}
	while(used&&(text[used-1]=='\n'||text[used-1]=='\r'))used--;
	if(!used){r=EINVAL;goto done;}
	text[used]=0;
	if(hex){
		size_t decoded=0;
		if((r=net_hex_decode(text,out,capacity,&decoded)))goto done;
		if(!decoded){r=EINVAL;goto done;}
		*length=decoded;
	}else{
		if(used>capacity){r=E2BIG;goto done;}
		memcpy(out,text,used);
		*length=used;
	}
done:
	memset(text,0,sizeof(text));
	if(restore){
		if(prompt&&write(fd,"\n",1)<0)r=r?:EIO;
		(void)tcsetattr(fd,TCSAFLUSH,&secret_saved);
		sigaction(SIGINT,&old_int,NULL);
		sigaction(SIGTERM,&old_term,NULL);
		sigaction(SIGHUP,&old_hup,NULL);
		secret_tty=-1;
		close(fd);
	}
	return r;
}
