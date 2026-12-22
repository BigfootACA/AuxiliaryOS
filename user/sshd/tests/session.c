/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdio.h>
#include<arpa/inet.h>
#include<errno.h>
#include<fcntl.h>
#include<net/if.h>
#include<poll.h>
#include<signal.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<termios.h>
#include<unistd.h>
#include<sys/resource.h>
#include<sys/stat.h>
#include<sys/socket.h>
#include<sys/wait.h>

static int marker=-1;
static int desktop_scope_ready=-1;

/* The managerless fixture has one QEMU user-network interface. */
static int setup_fixture_link(void){
	struct ifreq req={.ifr_name="eth0"};
	struct sockaddr_in addr={.sin_family=AF_INET};
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	if(fd<0)return 1;
	addr.sin_addr.s_addr=htonl(0x0a00020f);
	memcpy(&req.ifr_addr,&addr,sizeof(addr));
	int rc=ioctl(fd,SIOCSIFADDR,&req);
	addr.sin_addr.s_addr=htonl(0xffffff00);
	memcpy(&req.ifr_netmask,&addr,sizeof(addr));
	if(!rc)rc=ioctl(fd,SIOCSIFNETMASK,&req);
	if(!rc)rc=ioctl(fd,SIOCGIFFLAGS,&req);
	if(!rc){
		req.ifr_flags|=IFF_UP;
		rc=ioctl(fd,SIOCSIFFLAGS,&req);
	}
	if(rc<0)perror("SSH fixture link");
	close(fd);
	return rc<0;
}

static void hup(int number){
	(void)number;
	if(marker>=0)(void)write(marker,"HUP\n",4);
}

static int desktop_scope_child_in_scope(void){
	char text[1024];
	int fd=open("/proc/self/cgroup",O_RDONLY|O_CLOEXEC);
	ssize_t length;
	if(fd<0)return 1;
	length=read(fd,text,sizeof(text)-1U);
	close(fd);
	if(length<=0)return 1;
	text[length]=0;
	return strstr(text,"::/system/desktop-session/0/apps/")?0:1;
}

static void desktop_scope_fixture_start(void)__attribute__((constructor));

static void desktop_scope_fixture_start(void){
	char command[128];
	char*display;
	int fd,ready[2];
	ssize_t length;
	pid_t child;
	if((fd=open("/proc/self/cmdline",O_RDONLY|O_CLOEXEC))<0)return;
	length=read(fd,command,sizeof(command)-1U);
	close(fd);
	if(length<=0)return;
	command[length]=0;
	display=command+strnlen(command,(size_t)length)+1U;
	if(display>=command+length||strcmp(display,"--display"))return;
	if(getenv("ESYSMGR_BUS_FD")){
		fputs("desktop-app-scope: the application was given the session's bus\n",stderr);
		return;
	}
	if(pipe(ready)<0)return;
	if((child=fork())<0){
		close(ready[0]);
		close(ready[1]);
		return;
	}
	if(!child){
		close(ready[0]);
		if(desktop_scope_child_in_scope()){
			(void)write(ready[1],"e",1);
			_exit(1);
		}
		if(setsid()<0)_exit(1);
		fd=open("/tmp/desktop-app-scope-pids",O_WRONLY|O_CREAT|O_APPEND,0600);
		if(fd<0)_exit(1);
		length=snprintf(command,sizeof(command),"%d\n",(int)getpid());
		if(length<0||(size_t)length>=sizeof(command)||
			write(fd,command,(size_t)length)!=length){
			close(fd);
			_exit(1);
		}
		close(fd);
		if(write(ready[1],"r",1)!=1)_exit(1);
		close(ready[1]);
		for(;;)pause();
	}
	close(ready[1]);
	desktop_scope_ready=ready[0];
}

static int desktop_scope_fixture(void){
	char signal;
	if(desktop_scope_ready<0)return 1;
	if(poll(&(struct pollfd){.fd=desktop_scope_ready,.events=POLLIN},1,5000)!=1||
		read(desktop_scope_ready,&signal,1)!=1||signal!='r'){
		close(desktop_scope_ready);
		return 1;
	}
	close(desktop_scope_ready);
	/* Only its launcher may signal an application, so the test asks this one to end itself. */
	while(access("/tmp/desktop-app-scope-exit",F_OK)<0)
		(void)usleep(20000);
	raise(SIGKILL);
	return 1;
}

int main(int argc,char**argv){
	if(argc==3&&!strcmp(argv[1],"--display"))
		return desktop_scope_fixture();
	if(argc==2&&!strcmp(argv[1],"setup-fixture-link"))return setup_fixture_link();
	if(argc==2&&!strcmp(argv[1],"flood")){
		struct sockaddr_in peer={.sin_family=AF_INET,.sin_port=htons(22),.sin_addr.s_addr=htonl(0x7f000001)};
		int sockets[3];char banner[256];
		for(unsigned i=0;i<3;i++){
			if((sockets[i]=socket(AF_INET,SOCK_STREAM,0))<0||connect(sockets[i],(void*)&peer,sizeof(peer))<0||
				recv(sockets[i],banner,sizeof(banner),0)<=0)return 1;
		}
		puts("READY");fflush(stdout);sleep(12);
		for(unsigned i=0;i<3;i++)close(sockets[i]);
		return 0;
	}
	if(argc==2&&!strcmp(argv[1],"defaults")){
		struct rlimit core,files;
		if(getrlimit(RLIMIT_CORE,&core)||getrlimit(RLIMIT_NOFILE,&files))return 1;
		mode_t mask=umask(022);
		printf("%03o %llu %llu\n",mask,(unsigned long long)core.rlim_cur,(unsigned long long)files.rlim_cur);
		return 0;
	}
	if(argc==2&&!strcmp(argv[1],"drain")){
		char data[2048];unsigned long long total=0;
		ssize_t n;
		while((n=read(0,data,sizeof(data)))>0)total+=n;
		printf("%llu\n",total);return n<0?1:0;
	}
	if(argc==3&&(!strcmp(argv[1],"hold")||!strcmp(argv[1],"tree")||
		!strcmp(argv[1],"tree-exit"))){
		marker=open(argv[2],O_WRONLY|O_CREAT|O_APPEND,0600);
		if(marker<0||signal(SIGHUP,hup)==SIG_ERR)return 1;
		/* Leave a group member alive when its leader exits. */
		if(!strcmp(argv[1],"tree-exit")){
			pid_t child=fork();
			if(child<0)return 1;
			if(child){sleep(1);return 0;}
		}
		if(!strcmp(argv[1],"hold")){printf("%d\n",getpid());fflush(stdout);}
		else{
			pid_t top=getpid(),middle=fork();
			if(middle<0)return 1;
			if(!middle){
				if(setsid()<0)return 1;
				middle=getpid();
				pid_t leaf=fork();
				if(leaf<0)return 1;
				if(!leaf){printf("%d %d %d\n",top,middle,getpid());fflush(stdout);}
				close(0);close(1);close(2);
			}
		}
		for(;;)pause();
	}
	if(argc==3&&!strcmp(argv[1],"pty")){
		struct termios t;
		if(tcgetattr(0,&t)<0)return 1;
		t.c_lflag&=~ECHO;
		if(!strcmp(argv[2],"raw")){t.c_lflag&=~ICANON;t.c_cc[VMIN]=0;t.c_cc[VTIME]=1;}
		else t.c_cc[VEOF]=26;
		if(tcsetattr(0,TCSANOW,&t)<0)return 1;
		puts("READY");fflush(stdout);
		struct pollfd p={.fd=0,.events=POLLIN};
		int ready=poll(&p,1,400);
		char data[32];ssize_t n=ready>0?read(0,data,sizeof(data)):0;
		printf("INPUT %d\n",(int)n);return n?1:0;
	}
	if(argc==2&&!strcmp(argv[1],"credentials")){
		char path[512];gid_t groups[32];int count=getgroups(32,groups);
		if(!getcwd(path,sizeof(path)))return 1;
		printf("%u %u %u %u %d",getuid(),geteuid(),getgid(),getegid(),count);
		for(int i=0;i<count;i++)printf(" %u",groups[i]);
		printf("\n%s\n",path);
		return 0;
	}
	if(argc!=1)return 2;
	struct winsize size;
	if(ioctl(STDIN_FILENO,TIOCGWINSZ,&size)<0)return 1;
	printf("%u %u\n",size.ws_row,size.ws_col);
	return 0;
}
