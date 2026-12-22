/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"sshd.h"
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<pty.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/auxmac.h>
#include<sys/ioctl.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

typedef struct channel{
	bool used,pty,started,eof,eof_applied,reaped,closed;
	uint32_t remote,window,packet,receive;
	int input,output,error,slave,status;
	pid_t child;
	sshbuf pending;
	sshbuf outgoing[2];
	sshgroup group;
	char term[64],env[16][256];
	unsigned env_count;
}channel;

static void cleanup(channel*h){
	ssh_group_stop(&h->group);
	if(h->child>0&&!h->reaped){
		kill(h->child,SIGKILL);
		while(waitpid(h->child,NULL,0)<0&&errno==EINTR);
	}
	if(h->input>=0&&h->input!=h->output)close(h->input);
	if(h->output>=0)close(h->output);
	if(h->error>=0)close(h->error);
	if(h->slave>=0)close(h->slave);
	ssh_group_free(&h->group);
	ssh_free(&h->pending);ssh_free(&h->outgoing[0]);ssh_free(&h->outgoing[1]);memset(h,0,sizeof(*h));
	h->input=h->output=h->error=h->slave=-1;
}

static int nonblock(int fd){
	int flags=fcntl(fd,F_GETFL);
	return flags<0?-1:fcntl(fd,F_SETFL,flags|O_NONBLOCK);
}

static int simple(sshconn*c,unsigned type,uint32_t remote){
	sshbuf b={0};ssh_u8(&b,type);ssh_u32(&b,remote);
	int r=ssh_send(c,&b);ssh_free(&b);return r;
}

static int resize(channel*h,sshbuf*b){
	uint32_t cols=ssh_get32(b),rows=ssh_get32(b),x=ssh_get32(b),y=ssh_get32(b);
	if(b->bad||cols>65535||rows>65535||x>65535||y>65535)return -1;
	struct winsize w={.ws_col=cols,.ws_row=rows,.ws_xpixel=x,.ws_ypixel=y};
	return ioctl(h->output,TIOCSWINSZ,&w);
}

static int modes(channel*h,sshbuf b){
	struct termios t;
	if(tcgetattr(h->slave,&t)<0)return -1;
	while(b.pos<b.len){
		unsigned code=ssh_get8(&b);
		if(!code||code>=160)break;
		uint32_t value=ssh_get32(&b);
		if(b.bad)return -1;
		int cc=-1;
		tcflag_t*word=NULL,flag=0;
		switch(code){
		case 1:cc=VINTR;break;
		case 2:cc=VQUIT;break;
		case 3:cc=VERASE;break;
		case 4:cc=VKILL;break;
		case 5:cc=VEOF;break;
		case 8:cc=VSTART;break;
		case 9:cc=VSTOP;break;
		case 10:cc=VSUSP;break;
		case 34:word=&t.c_iflag;flag=INLCR;break;
		case 35:word=&t.c_iflag;flag=IGNCR;break;
		case 36:word=&t.c_iflag;flag=ICRNL;break;
		case 38:word=&t.c_iflag;flag=IXON;break;
		case 40:word=&t.c_iflag;flag=IXOFF;break;
		case 50:word=&t.c_lflag;flag=ISIG;break;
		case 51:word=&t.c_lflag;flag=ICANON;break;
		case 53:word=&t.c_lflag;flag=ECHO;break;
		case 54:word=&t.c_lflag;flag=ECHOE;break;
		case 55:word=&t.c_lflag;flag=ECHOK;break;
		case 56:word=&t.c_lflag;flag=ECHONL;break;
		case 70:word=&t.c_oflag;flag=OPOST;break;
		case 72:word=&t.c_oflag;flag=ONLCR;break;
		}
		if(cc>=0)t.c_cc[cc]=value;
		if(word){if(value)*word|=flag;else *word&=~flag;}
	}
	return tcsetattr(h->slave,TCSANOW,&t);
}

static int spawn(sshconn*c,channel*h,const char*command,bool sftp){
	int input[2]={-1,-1},output[2]={-1,-1},error[2]={-1,-1};
	int ready[2]={-1,-1};
	int root=-1;
	pid_t child=-1;
	if(ssh_group_create(&h->group,c->user.uid))goto fail;
	if(!h->pty&&(pipe2(input,O_CLOEXEC)<0||pipe2(output,O_CLOEXEC)<0||pipe2(error,O_CLOEXEC)<0))goto fail;
	if(pipe2(ready,O_CLOEXEC)<0)goto fail;
	if(sftp&&c->config->chroot[0]&&
		(root=open(c->config->chroot,O_PATH|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)goto fail;
	child=fork();
	if(child<0)goto fail;
	if(!child){
		if(prctl(PR_SET_PDEATHSIG,(uintn_t)SIGKILL,0UL,0UL,0UL)<0||getppid()==1)_exit(126);
		signal(SIGPIPE,SIG_DFL);signal(SIGTERM,SIG_DFL);signal(SIGINT,SIG_DFL);
		if(ssh_group_join(&h->group)||setrlimit(RLIMIT_CORE,&c->config->limits[0])<0||
			setrlimit(RLIMIT_NOFILE,&c->config->limits[1])<0)_exit(126);
		umask(0022);
		if(h->pty){if(login_tty(h->slave)<0)_exit(126);}
		else if(setsid()<0||dup2(input[0],0)<0||dup2(output[1],1)<0||dup2(error[1],2)<0)_exit(126);
		close(ready[0]);
		if(ssh_io(ready[1],"R",1,true))_exit(126);
		close(ready[1]);
		for(int fd=3;fd<1024;fd++)if(fd!=root)close(fd);
		/* setgroups ends the service role and its admin grant, so the session's role comes first; sftp never execs, so it is none now */
		if(aux_exec_role_for_user(sftp?1U:(unsigned)c->user.uid)<0)_exit(126);
		if(setgroups(c->user.group_count,c->user.groups)<0||
			setresgid(c->user.gid,c->user.gid,c->user.gid)<0||
			setresuid(c->user.uid,c->user.uid,c->user.uid)<0||chdir(c->user.home)<0)_exit(126);
		if(prctl(PR_SET_PDEATHSIG,(uintn_t)SIGKILL,0UL,0UL,0UL)<0||getppid()==1)_exit(126);
		ssh_keys_free(c->keys);explicit_bzero(c->session,sizeof(c->session));
		explicit_bzero(&c->in,sizeof(c->in));explicit_bzero(&c->out,sizeof(c->out));
		if(aux_session_dumpable(sftp?1U:(unsigned)c->user.uid,!sftp)<0)_exit(126);
		if(clearenv()<0||setenv("PATH","/usr/bin:/bin",1)<0||setenv("HOME",c->user.home,1)<0||
			setenv("USER",c->user.name,1)<0||setenv("LOGNAME",c->user.name,1)<0||
			setenv("SHELL",c->user.shell,1)<0||setenv("TERM",h->term[0]?h->term:"xterm",1)<0)_exit(126);
		for(unsigned i=0;i<h->env_count;i++){
			char*equal=strchr(h->env[i],'=');
			*equal=0;
			if(setenv(h->env[i],equal+1,1)<0)_exit(126);
		}
		char context[AUXMAC_CONTEXT_MAX];
		if(auxmac_get_context(context,sizeof(context)))_exit(126);
		if(!strcmp(context,"system_u:system_r:sshd_t:s0")&&
			auxmac_set_context(LSM_ATTR_CURRENT,"system_u:system_r:user_t:s0"))_exit(126);
		if(sftp)_exit(ssh_sftp(root));
		if(command){char*args[]={c->user.shell,"-c",(char*)command,NULL};execv(args[0],args);}
		else{
			char login[258];
			const char*base=strrchr(c->user.shell,'/');
			snprintf(login,sizeof(login),"-%s",base?base+1:c->user.shell);
			char*args[]={login,NULL};execv(c->user.shell,args);
		}
		_exit(127);
	}
	close(ready[1]);ready[1]=-1;
	if(root>=0){close(root);root=-1;}
	struct pollfd wait={.fd=ready[0],.events=POLLIN};
	uint8_t byte;
	int available;
	do available=poll(&wait,1,5000);while(available<0&&errno==EINTR);
	if(available<=0||ssh_io(ready[0],&byte,1,false)||byte!='R')goto fail;
	close(ready[0]);ready[0]=-1;
	h->child=child;h->started=true;
	h->group.pgid=child;
	if(h->pty){close(h->slave);h->slave=-1;h->input=h->output;}
	else{
		close(input[0]);close(output[1]);close(error[1]);
		h->input=input[1];h->output=output[0];h->error=error[0];
	}
	if(nonblock(h->input)<0||nonblock(h->output)<0||(h->error>=0&&nonblock(h->error)<0))return -1;
	return 0;
fail:
	ssh_group_stop(&h->group);
	if(child>0){
		kill(child,SIGKILL);
		while(waitpid(child,NULL,0)<0&&errno==EINTR);
	}
	ssh_group_free(&h->group);
	for(unsigned i=0;i<2;i++){
		if(input[i]>=0)close(input[i]);
		if(output[i]>=0)close(output[i]);
		if(error[i]>=0)close(error[i]);
		if(ready[i]>=0)close(ready[i]);
	}
	if(root>=0)close(root);
	return -1;
}

static const struct{const char*name;int number;}signals[]={
		{"ABRT",SIGABRT},{"ALRM",SIGALRM},{"FPE",SIGFPE},{"ILL",SIGILL},{"SEGV",SIGSEGV},
		{"HUP",SIGHUP},{"INT",SIGINT},{"QUIT",SIGQUIT},{"KILL",SIGKILL},
		{"TERM",SIGTERM},{"USR1",SIGUSR1},{"USR2",SIGUSR2},{"PIPE",SIGPIPE},
};

static int signal_number(sshbuf name){
	for(unsigned i=0;i<sizeof(signals)/sizeof(*signals);i++)if(ssh_equal(name,signals[i].name))return signals[i].number;
	return 0;
}

static const char*signal_name(int number){
	for(unsigned i=0;i<sizeof(signals)/sizeof(*signals);i++)if(number==signals[i].number)return signals[i].name;
	return "UNKNOWN";
}

static int request(sshconn*c,channel*h,sshbuf*b){
	sshbuf name=ssh_getstring(b);
	unsigned reply=ssh_get8(b);
	int r=-1;
	if(ssh_equal(name,"pty-req")&&!h->started&&!h->pty){
		sshbuf term=ssh_getstring(b);
		if(!ssh_copy(term,h->term,sizeof(h->term))||
			strspn(h->term,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.+-")!=strlen(h->term))return -1;
		if(openpty(&h->output,&h->slave,NULL,NULL,NULL)==0){
			fcntl(h->output,F_SETFD,FD_CLOEXEC);fcntl(h->slave,F_SETFD,FD_CLOEXEC);
			r=resize(h,b);
			sshbuf tty=ssh_getstring(b);
			if(!ssh_done(b)||tty.bad||modes(h,tty)<0)r=-1;
			if(r){close(h->output);close(h->slave);h->output=h->slave=-1;}
			else h->pty=true;
		}
	}else if(ssh_equal(name,"env")&&!h->started){
		char key[64],value[180];
		sshbuf keybuf=ssh_getstring(b),val=ssh_getstring(b);
		if(ssh_copy(keybuf,key,sizeof(key))&&ssh_copy(val,value,sizeof(value))&&ssh_done(b)&&
			(!strcmp(key,"LANG")||!strncmp(key,"LC_",3))&&
			strspn(key,"ABCDEFGHIJKLMNOPQRSTUVWXYZ_")==strlen(key)&&h->env_count<16){
			snprintf(h->env[h->env_count++],256,"%s=%s",key,value);r=0;
		}
	}else if(ssh_equal(name,"window-change")&&h->pty){
		r=resize(h,b);if(!ssh_done(b))return -1;
	}else if(ssh_equal(name,"signal")&&h->started){
		int number=signal_number(ssh_getstring(b));
		if(!ssh_done(b))return -1;
		if(number&&!h->reaped)r=ssh_group_signal(&h->group,number);
	}else if(!h->started&&(ssh_equal(name,"shell")||ssh_equal(name,"exec")||ssh_equal(name,"subsystem"))){
		char*command=NULL;
		bool subsystem=ssh_equal(name,"subsystem"),allowed=true;
		if(!ssh_equal(name,"shell")){
			sshbuf text=ssh_getstring(b);
			if(text.bad||text.len>32768||memchr(text.d,0,text.len))return -1;
			if(subsystem)allowed=ssh_equal(text,"sftp")&&!h->pty;
			else{
				command=malloc(text.len+1);
				if(!command)return -1;
				memcpy(command,text.d,text.len);command[text.len]=0;
			}
		}
		if(ssh_done(b)&&allowed)r=spawn(c,h,command,subsystem);
		free(command);
	}
	if(b->bad)return -1;
	return reply?simple(c,r?100:99,h->remote):0;
}

static int dispatch(sshconn*c,channel*channels,sshbuf*b){
	unsigned type=ssh_get8(b);
	if(type==1)return -1;
	if(type==50)return 0;
	if(type==2||type==4)return 0;
	if(type==80){
		ssh_getstring(b);unsigned want=ssh_get8(b);
		if(b->bad)return -1;
		if(want){sshbuf reply={0};ssh_u8(&reply,82);int r=ssh_send(c,&reply);ssh_free(&reply);return r;}
		return 0;
	}
	if(type==90){
		sshbuf kind=ssh_getstring(b);
		uint32_t remote=ssh_get32(b),window=ssh_get32(b),max=ssh_get32(b);
		if(b->bad)return -1;
		unsigned index;
		for(index=0;index<SSH_CHANNELS;index++)
			if(channels[index].used&&channels[index].remote==remote)return -1;
		for(index=0;index<SSH_CHANNELS;index++)if(!channels[index].used)break;
		sshbuf reply={0};
		if(index==SSH_CHANNELS||!ssh_equal(kind,"session")||!ssh_done(b)||!max){
			ssh_u8(&reply,92);ssh_u32(&reply,remote);ssh_u32(&reply,1);
			ssh_text(&reply,"Channel unavailable");ssh_text(&reply,"");
		}else{
			channel*h=&channels[index];h->used=true;h->remote=remote;h->window=window;
			h->packet=max>32768?32768:max;h->receive=SSH_WINDOW;
			ssh_u8(&reply,91);ssh_u32(&reply,remote);ssh_u32(&reply,index);
			ssh_u32(&reply,SSH_WINDOW);ssh_u32(&reply,32768);
		}
		int r=ssh_send(c,&reply);ssh_free(&reply);return r;
	}
	if(type<93||type>100)return -1;
	uint32_t index=ssh_get32(b);
	if(b->bad||index>=SSH_CHANNELS||!channels[index].used)return -1;
	channel*h=&channels[index];
	if(type==97){
		if(!ssh_done(b))return -1;
		int r=h->closed?0:simple(c,97,h->remote);
		cleanup(h);return r;
	}
	if(h->closed)return type==93||type==94||type==96||type==98?0:-1;
	if(type==93){
		uint32_t amount=ssh_get32(b);
		if(!ssh_done(b)||UINT32_MAX-h->window<amount)return -1;
		h->window+=amount;return 0;
	}
	if(type==94){
		sshbuf data=ssh_getstring(b);
		if(!ssh_done(b)||h->eof||!h->started||data.len>h->receive||data.len>32768)return -1;
		h->receive-=data.len;
		if(h->input<0)return 0;
		ssh_put(&h->pending,data.d,data.len);return h->pending.bad?-1:0;
	}
	if(type==96){if(!ssh_done(b))return -1;h->eof=true;return 0;}
	if(type==98)return request(c,h,b);
	return -1;
}

static int input(sshconn*c,channel*h){
	sshbuf*b=&h->pending;
	if(b->len){
		ssize_t n=write(h->input,b->d,b->len);
		if(n<0){
			if(errno==EAGAIN||errno==EINTR)return 0;
			if(errno!=EPIPE)return -1;
			close(h->input);h->input=-1;ssh_reset(b);return 0;
		}
		if(n){
			memmove(b->d,b->d+n,b->len-n);b->len-=n;h->receive+=n;
			sshbuf reply={0};ssh_u8(&reply,93);ssh_u32(&reply,h->remote);ssh_u32(&reply,n);
			int r=ssh_send(c,&reply);ssh_free(&reply);if(r)return -1;
		}
	}
	if(!b->len&&h->eof&&!h->eof_applied){
		if(!h->pty){close(h->input);h->input=-1;}
		h->eof_applied=true;
	}
	return 0;
}

static int output(sshconn*c,channel*h,bool error){
	int*fd=error?&h->error:&h->output;
	sshbuf*pending=&h->outgoing[error?1:0];
	if(!pending->len&&*fd>=0){
		uint8_t data[2048];
		ssize_t n=read(*fd,data,sizeof(data));
		if(n<=0){
			if(n<0&&(errno==EAGAIN||errno==EINTR))return 0;
			if(h->input==*fd)h->input=-1;
			close(*fd);*fd=-1;
		}else ssh_put(pending,data,n);
		if(pending->bad)return -1;
	}
	size_t size=h->packet;
	if(size>h->window)size=h->window;
	if(size>pending->len)size=pending->len;
	if(!size)return 0;
	sshbuf b={0};ssh_u8(&b,error?95:94);ssh_u32(&b,h->remote);
	if(error)ssh_u32(&b,1);
	ssh_string(&b,pending->d,size);int r=ssh_send(c,&b);ssh_free(&b);
	memmove(pending->d,pending->d+size,pending->len-size);pending->len-=size;h->window-=size;
	return r;
}

int ssh_channels(sshconn*c){
	channel*channels=calloc(SSH_CHANNELS,sizeof(*channels));
	sshbuf packet={0};
	int r=-1;
	if(!channels)return -1;
	if(prctl(PR_SET_CHILD_SUBREAPER,1UL,0UL,0UL,0UL)<0){free(channels);return -1;}
	for(unsigned i=0;i<SSH_CHANNELS;i++)channels[i].input=channels[i].output=channels[i].error=channels[i].slave=-1;
	for(;;){
		struct pollfd fds[1+SSH_CHANNELS*3]={{.fd=c->fd,.events=POLLIN}};
		unsigned count=1;
		for(unsigned i=0;i<SSH_CHANNELS;i++){
			channel*h=&channels[i];
			if(!h->used||!h->started||h->closed)continue;
			if(h->input>=0&&(h->pending.len||(h->eof&&!h->eof_applied)))
				fds[count++]=(struct pollfd){.fd=h->input,.events=POLLOUT};
			if(h->output>=0&&!h->outgoing[0].len)fds[count++]=(struct pollfd){.fd=h->output,.events=POLLIN};
			if(h->error>=0&&!h->outgoing[1].len)fds[count++]=(struct pollfd){.fd=h->error,.events=POLLIN};
		}
		if(poll(fds,count,c->queued.len?0:100)<0&&errno!=EINTR)break;
		if(fds[0].revents||c->queued.len){
			if(ssh_next(c,&packet))break;
			if(packet.len&&packet.d[0]==20){if(ssh_kex(c,&packet))break;}
			else{sshbuf view=ssh_view(packet.d,packet.len);if(dispatch(c,channels,&view))break;}
		}
		if(c->out.bytes>c->config->rekey||c->in.bytes>c->config->rekey||
			c->out.seq>UINT32_MAX-4096||c->in.seq>UINT32_MAX-4096){if(ssh_kex(c,NULL))break;}
		bool failed=false;
		pid_t child;int status;
		siginfo_t info;
		while(!waitid(P_ALL,0,&info,WEXITED|WNOHANG|WNOWAIT)&&info.si_pid>0){
			channel*owner=NULL;
			for(unsigned i=0;i<SSH_CHANNELS;i++){
				channel*h=&channels[i];
				if(h->used&&!h->reaped&&h->child==info.si_pid){owner=h;break;}
			}
			if(owner){
				/* Pin the leader's id while stopping its group. */
				ssh_group_stop(&owner->group);owner->group.pgid=0;
			}
			do child=waitpid(info.si_pid,&status,0);while(child<0&&errno==EINTR);
			if(owner&&child==info.si_pid)
				owner->status=status,owner->reaped=true,owner->child=0;
		}
		for(unsigned i=0;i<SSH_CHANNELS;i++){
			channel*h=&channels[i];
			if(!h->used||!h->started||h->closed)continue;
			for(unsigned p=1;p<count;p++)if(fds[p].revents){
				int fd=fds[p].fd;
				if(fd==h->input&&fd!=h->output&&(fds[p].revents&(POLLERR|POLLHUP))){
					close(h->input);h->input=-1;ssh_reset(&h->pending);
				}
				if(fd==h->input&&(fds[p].revents&POLLOUT)&&input(c,h))failed=true;
			}
			if(output(c,h,false)||output(c,h,true))failed=true;
			if(h->reaped&&h->output<0&&h->error<0&&!h->outgoing[0].len&&!h->outgoing[1].len){
				sshbuf b={0};ssh_u8(&b,98);ssh_u32(&b,h->remote);
				if(WIFEXITED(h->status)){
					ssh_text(&b,"exit-status");ssh_u8(&b,0);ssh_u32(&b,WEXITSTATUS(h->status));
				}else{
					ssh_text(&b,"exit-signal");ssh_u8(&b,0);ssh_text(&b,signal_name(WTERMSIG(h->status)));
					ssh_u8(&b,0);ssh_text(&b,"");ssh_text(&b,"");
				}
				if(ssh_send(c,&b)||simple(c,96,h->remote)||simple(c,97,h->remote))failed=true;
				ssh_free(&b);h->closed=true;
				if(h->input>=0){close(h->input);h->input=-1;}
			}
		}
		if(failed)break;
	}
	for(unsigned i=0;i<SSH_CHANNELS;i++)cleanup(&channels[i]);
	while(waitpid(-1,NULL,0)>0||errno==EINTR);
	for(unsigned i=0;i<SSH_CHANNELS;i++)ssh_group_free(&channels[i].group);
	free(channels);ssh_free(&packet);return r;
}
