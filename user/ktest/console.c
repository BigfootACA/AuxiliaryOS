/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What someone at the console sees: the host's name, set and told,
 * the shell's prompt as bash would write it, and more and less paging a
 * file on a terminal, driven through a PTY as a person would.
 */
#include<tests/wait.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<pty.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/ioctl.h>
#include<sys/utsname.h>
#include<sys/wait.h>
#include<termios.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check

#define TERM_SEEN 16384

// a program on a PTY: what it wrote, not yet looked for
typedef struct term{
	int master;
	pid_t pid;
	char seen[TERM_SEEN];
	size_t len;
}term;

static term terminal;

static uint64_t now_ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}

// argv on a new PTY of rows by cols that is its controlling terminal, input from it too unless in is not -1
static bool term_start_from(term*t,char*const*argv,char*const*envp,int rows,int cols,int in){
	struct winsize ws={.ws_row=(unsigned short)rows,.ws_col=(unsigned short)cols};
	int slave;
	t->len=0;
	if(openpty(&t->master,&slave,NULL,NULL,&ws))return false;
	if(!(t->pid=fork())){
		close(t->master);
		setsid();
		ioctl(slave,TIOCSCTTY,0);
		dup2(in>=0?in:slave,0);
		if(in>2)close(in);
		dup2(slave,1);
		dup2(slave,2);
		if(slave>2)close(slave);
		if(chdir("/")){}
		execve(argv[0],argv,envp);
		_exit(127);
	}
	close(slave);
	return t->pid>0;
}

static bool term_start(term*t,char*const*argv,char*const*envp,int rows,int cols){
	return term_start_from(t,argv,envp,rows,cols,-1);
}

// Consume through the expected text, or fail when the PTY closes.
static bool term_expect(term*t,const char*text,int ms){
	uint64_t end=now_ms()+(uint64_t)ms;
	test_wait wait=test_wait_begin(text,__FILE__,__LINE__);
	size_t n=strlen(text);
	for(;;){
		char*at=memmem(t->seen,t->len,text,n);
		struct pollfd p={.fd=t->master,.events=POLLIN};
		uint64_t now;
		ssize_t got;
		if(at){
			size_t used=(size_t)(at-t->seen)+n;
			memmove(t->seen,t->seen+used,t->len-used);
			t->len-=used;
			return true;
		}
		if((now=now_ms())>=end){
			printf("  waiting for console text: %s\n",text);
			end=UINT64_MAX;
		}
		test_wait_check(&wait,true,"pty=%d child=%d received_bytes=%zu",t->master,t->pid,t->len);
		int ready=poll(&p,1,100);
		if(!ready||(ready<0&&errno==EINTR))continue;
		if(ready<0)break;
		// full: the older half goes
		if(t->len==sizeof(t->seen)){
			memmove(t->seen,t->seen+sizeof(t->seen)/2,sizeof(t->seen)/2);
			t->len=sizeof(t->seen)/2;
		}
		if((got=read(t->master,t->seen+t->len,sizeof(t->seen)-t->len))<=0)break;
		t->len+=(size_t)got;
	}
	printf("  waited for \"%s\" in vain; had %zu bytes:\n  ",text,t->len);
	for(size_t i=0;i<t->len&&i<400;i++){
		unsigned char c=(unsigned char)t->seen[i];
		if(c>=32&&c<127)putchar(c);
		else printf("\\x%02x",c);
	}
	putchar('\n');
	return false;
}

static void term_send(term*t,const char*keys){
	if(write(t->master,keys,strlen(keys))<0){}
}

// Drain the PTY until the child exits; elapsed time is diagnostic.
static int term_end(term*t,int ms){
	uint64_t end=now_ms()+(uint64_t)ms;
	int status=0;
	pid_t got;
	char drain[512];
	bool hung_up=false;
	test_wait_while(!(got=test_waitpid(t->pid,&status,WNOHANG))){
		if(now_ms()>=end){
			printf("  waiting for console child %d\n",t->pid);
			end=UINT64_MAX;
		}
		struct pollfd p={.fd=t->master,.events=POLLIN};
		// it may wait to write what nobody reads; once the slave is closed, only for it to be reaped
		if(hung_up)poll(NULL,0,20);
		else if(poll(&p,1,20)>0&&read(t->master,drain,sizeof(drain))<=0)hung_up=true;
	}
	close(t->master);
	if(got!=t->pid||!WIFEXITED(status)||WEXITSTATUS(status))printf("  ended with status %#x\n",status);
	return got==t->pid&&WIFEXITED(status)?WEXITSTATUS(status):-1;
}

// /bin/sh -c script: its exit status
static int sh_c(const char*script){
	char*argv[]={"/bin/sh","-c",(char*)script,NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	int status=0;
	pid_t pid=fork();
	if(!pid){
		execve(argv[0],argv,envp);
		_exit(127);
	}
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static int stranger_names_host(void){
	char name[65];
	if(setuid(1003))return 1;
	if(sethostname("stolen",6)==0||errno!=EPERM)return 2;
	if(gethostname(name,sizeof(name))||!strcmp(name,"stolen"))return 3;
	return 0;
}

static void test_hostname(void){
	static const char script[]=
		"rm -rf /tmp/kh; mkdir -p /tmp/kh || exit 1; "
		"hostname ktest-host.example.org || exit 2; "
		"hostname > /tmp/kh/full; grep -x ktest-host.example.org /tmp/kh/full >/dev/null || exit 3; "
		"hostname -s > /tmp/kh/short; grep -x ktest-host /tmp/kh/short >/dev/null || exit 4; "
		"hostname -d > /tmp/kh/domain; grep -x example.org /tmp/kh/domain >/dev/null || exit 5; "
		"uname -n > /tmp/kh/uname; grep -x ktest-host.example.org /tmp/kh/uname >/dev/null || exit 6; "
		"printf '# a comment\\n\\n  from-file  \\n' > /tmp/kh/hostname; hostname -F /tmp/kh/hostname || exit 7; "
		"hostname > /tmp/kh/file; grep -x from-file /tmp/kh/file >/dev/null || exit 8; "
		"hostname 'bad name' 2>/dev/null && exit 9; :";
	char name[65],small[4],long_name[70];
	int status=0,r;
	pid_t pid;
	check(!gethostname(name,sizeof(name))&&name[0],"the host has a name");
	r=sh_c(script);
	if(r)printf("  hostname script exit %d\n",r);
	check(!r,"hostname sets it, from a file too, and tells it whole, short and its domain, as uname does");
	memset(long_name,'a',sizeof(long_name));
	check(sethostname(long_name,65)<0&&errno==EINVAL,"a name longer than 64 is not taken");
	check(gethostname(small,sizeof(small))<0&&errno==ENAMETOOLONG&&!strcmp(small,"fro"),
		"a buffer too small for it gets what fits and ENAMETOOLONG");
	pid=fork();
	if(!pid)_exit(stranger_names_host());
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&!WEXITSTATUS(status),"nobody but root names the host");
	check(!setdomainname("ktest.domain",12),"root sets the NIS domain");
	{
		struct utsname uts;
		check(!uname(&uts)&&!strcmp(uts.domainname,"ktest.domain"),"and uname tells it");
	}
	(void)sethostname(name,strlen(name));
}

static void test_prompt(void){
	char*argv[]={"/bin/sh",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/root","TERM=linux",NULL};
	term*t=&terminal;
	char saved[65];
	bool ok;
	(void)gethostname(saved,sizeof(saved));
	(void)sethostname("ktest-host.example.org",22);
	if(!term_start(t,argv,envp,24,80)){
		check(false,"a shell on a PTY");
		(void)sethostname(saved,strlen(saved));
		return;
	}
	check(term_expect(t,"ktest-host: / # ",3000),"the prompt is the host's short name, the directory and #");
	term_send(t,"cd /tmp\n");
	check(term_expect(t,"ktest-host: /tmp # ",3000),"and follows the directory");
	term_send(t,"PS1='\\u@\\H \\W \\$ '\n");
	check(term_expect(t,"root@ktest-host.example.org tmp # ",3000),"\\u, \\H and \\W as bash has them");
	term_send(t,"mkdir -p /root/a/b/c; cd /root/a/b/c; PROMPT_DIRTRIM=2; PS1='[\\w] $? ${HOME}> '\n");
	check(term_expect(t,"[~/.../b/c] 0 /root> ",3000),"\\w with ~ for HOME, cut to PROMPT_DIRTRIM, and $ expanded");
	term_send(t,"false; PS1='\\101\\[\\]\\x $? \\j \\s> '\n");
	ok=term_expect(t,"A\\x 0 0 sh> ",3000);
	check(ok,"octal, \\[ \\] taking nothing, an unknown escape as it is, \\j and \\s");
	term_send(t,"false\n");
	check(term_expect(t,"A\\x 1 0 sh> ",3000),"$? as it is after each command");
	term_send(t,"PS1='open ${ end> '\n");
	check(term_expect(t,"open ${ end> ",3000),"a ${ never closed is shown as it is, nothing read past the end");
	term_send(t,"exit 0\n");
	check(term_end(t,3000)==0,"and the shell ends");
	(void)sethostname(saved,strlen(saved));
}

static void pipe_lines(int fd,int from,int to){
	char line[32];
	for(int i=from;i<=to;i++){
		int n=snprintf(line,sizeof(line),"piped %d\n",i);
		if(write(fd,line,(size_t)n)<0){}
	}
}

// less F on a file something adds to, as a log is: what is added shows, until ^C
static void test_pager_follow(void){
	char*less[]={"/bin/less","/tmp/kpage/log",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	term*t=&terminal;
	int fd=open("/tmp/kpage/log",O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
	if(fd<0){
		check(false,"a log to follow");
		return;
	}
	pipe_lines(fd,1,3);
	if(!term_start(t,less,envp,10,80)){
		check(false,"less on a PTY");
		close(fd);
		return;
	}
	check(term_expect(t,"piped 3",3000),"less shows a log");
	term_send(t,"F");
	check(term_expect(t,"Waiting for data",3000),"F waits at its end");
	pipe_lines(fd,4,5);
	check(term_expect(t,"piped 5",4000),"and shows what is added to it");
	// a key pressed meanwhile is kept for after, and ^C after it still heard
	term_send(t,"j");
	term_send(t,"\003");
	check(term_expect(t,"(END)",3000),"until ^C, at its end, a key before it kept");
	term_send(t,"q");
	check(term_end(t,3000)==0,"q quits");
	close(fd);
}

/*
 * A pipe that has not ended, as tail -f gives one: what came is shown at
 * once, as on Linux, less saying it waits for the rest and more just
 * waiting, rather than nothing until the pipe ends.
 */
static void test_pager_pipe(void){
	char*less[]={"/bin/less",NULL},*more[]={"/bin/more",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	term*t=&terminal;
	int fds[2];
	// not inherited: the pager would hold its own pipe open, and never see it end
	if(pipe2(fds,O_CLOEXEC)){
		check(false,"a pipe to page");
		return;
	}
	pipe_lines(fds[1],1,2);
	if(!term_start_from(t,less,envp,10,80,fds[0])){
		check(false,"less on a PTY reading a pipe");
		close(fds[0]);
		close(fds[1]);
		return;
	}
	close(fds[0]);
	check(term_expect(t,"piped 2",3000)&&term_expect(t,"Waiting for data",3000),
		"less shows what a pipe still open brought, and says it waits for more");
	term_send(t,"\030");
	check(term_expect(t,":",3000),"^X gives up waiting");
	pipe_lines(fds[1],3,30);
	term_send(t," ");
	check(term_expect(t,"piped 11",3000),"what came since is read as it is needed");
	term_send(t,"G");
	check(term_expect(t,"Waiting for data",3000),"G waits for the end while the pipe is open");
	close(fds[1]);
	check(term_expect(t,"piped 30",3000)&&term_expect(t,"(END)",3000),"and is there once it ends");
	term_send(t,"q");
	check(term_end(t,3000)==0,"q quits");
	if(pipe2(fds,O_CLOEXEC)){
		check(false,"a pipe to page");
		return;
	}
	pipe_lines(fds[1],1,2);
	if(!term_start_from(t,more,envp,10,80,fds[0])){
		check(false,"more on a PTY reading a pipe");
		close(fds[0]);
		close(fds[1]);
		return;
	}
	close(fds[0]);
	check(term_expect(t,"piped 2",3000),"more writes out what a pipe still open brought");
	// half a line, then its rest: written out once whole, not cut where the first write ended
	if(write(fds[1],"half ",5)<0){}
	if(write(fds[1],"and whole\n",10)<0){}
	check(term_expect(t,"half and whole",3000),"and a line that came in two writes as one");
	pipe_lines(fds[1],3,20);
	// nine rows a screen: the two lines, the one in two writes, and piped 3 to 8
	check(term_expect(t,"piped 8",3000)&&term_expect(t,"--More--",3000),"and the rest as it comes, a screen at a time");
	term_send(t,"q");
	check(term_end(t,3000)==0,"q quits while the pipe is still open");
	close(fds[1]);
	test_pager_follow();
}

static void test_pagers(void){
	char*less[]={"/bin/less","/tmp/kpage/lines",NULL};
	char*less_n[]={"/bin/less","-N","-S","/tmp/kpage/lines",NULL};
	char*more[]={"/bin/more","/tmp/kpage/lines",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	term*t=&terminal;
	int r;
	r=sh_c("rm -rf /tmp/kpage; mkdir -p /tmp/kpage || exit 1; "
		"seq -f 'line %g' 1 100 > /tmp/kpage/lines || exit 2; "
		"more /tmp/kpage/lines | wc -l > /tmp/kpage/count || exit 3; grep -x 100 /tmp/kpage/count >/dev/null || exit 4; "
		"less /tmp/kpage/lines /tmp/kpage/lines | wc -l > /tmp/kpage/count || exit 5; grep -x 200 /tmp/kpage/count >/dev/null || exit 6; "
		"seq 3 | less | wc -l > /tmp/kpage/count || exit 7; grep -x 3 /tmp/kpage/count >/dev/null || exit 8; :");
	if(r)printf("  pager script exit %d\n",r);
	check(!r,"more and less copy through what is not a terminal, every file and a pipe");
	if(!term_start(t,more,envp,10,80)){
		check(false,"more on a PTY");
		return;
	}
	// in bytes, as Linux's more: line 10 starts 63 bytes into the 792
	check(term_expect(t,"line 9",3000)&&term_expect(t,"--More--(7%)",3000),"more shows a screen and how far through it is");
	term_send(t," ");
	check(term_expect(t,"line 18",3000)&&term_expect(t,"--More--",3000),"a space the next screen");
	term_send(t,"\n");
	check(term_expect(t,"line 19",3000),"Enter the next line");
	term_send(t,"/line 7[0-9]\n");
	check(term_expect(t,"...skipping",3000)&&term_expect(t,"line 70",3000),"a search skips on to what matches");
	term_send(t,"q");
	check(term_end(t,3000)==0,"q quits");
	if(!term_start(t,less,envp,10,80)){
		check(false,"less on a PTY");
		return;
	}
	check(term_expect(t,"line 9",3000)&&term_expect(t,"/tmp/kpage/lines",3000),"less shows a screen and the file's name");
	term_send(t,"G");
	check(term_expect(t,"line 100",3000)&&term_expect(t,"(END)",3000),"G the end of it");
	term_send(t,"g");
	check(term_expect(t,"line 1\033",3000),"g the start again");
	term_send(t,"/line 5[0-9]\n");
	check(term_expect(t,"\033[7mline 50\033[27m",3000),"a search goes to the match and marks it");
	term_send(t,"n");
	check(term_expect(t,"\033[7mline 51\033[27m",3000),"n the next");
	term_send(t,"?line 2[0-9]\n");
	check(term_expect(t,"\033[7mline 29\033[27m",3000),"? searches back");
	term_send(t,"\033[B");
	check(term_expect(t,":",3000),"an arrow key moves it on");
	term_send(t,"q");
	check(term_end(t,3000)==0,"q quits");
	if(!term_start(t,less_n,envp,10,80)){
		check(false,"less -N on a PTY");
		return;
	}
	check(term_expect(t,"      1 line 1",3000),"less -N numbers the lines");
	term_send(t,"q");
	check(term_end(t,3000)==0,"and quits");
	test_pager_pipe();
}

/*
 * /dev/tty for a user's session with no terminal: ENXIO, as on Linux, not
 * the console, which it could set raw or read from.
 */
static void test_no_terminal(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		int fd;
		if(setsid()<0||setuid(1003))_exit(2);
		fd=open("/dev/tty",O_RDWR|O_CLOEXEC);
		_exit(fd<0&&errno==ENXIO?0:3);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"a user's session with no terminal is not given the console for /dev/tty");
}

void test_console(void){
	printf("ktest: console\n");
	test_hostname();
	test_prompt();
	test_pagers();
	test_no_terminal();
}
