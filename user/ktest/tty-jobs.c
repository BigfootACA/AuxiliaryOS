/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* What a terminal does to a process that uses it from the background. */
#include<errno.h>
#include<fcntl.h>
#include<pty.h>
#include<signal.h>
#include<stdbool.h>
#include<string.h>
#include<termios.h>
#include<unistd.h>
#include<sys/ioctl.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);

// what a job answers: the error it got, and whether its handler ran
#define HANDLED 128
#define NO_ANSWER 255
#define LINE "line\n"

enum job_signal{
	JOB_HANDLES,
	JOB_IGNORES,
	JOB_BLOCKS,
};

typedef struct tty_job{
	int fd;
	bool writes;
	enum job_signal signal;
	// its parent, which the group had outside of it, has gone
	bool orphan;
	// it is in a session of its own, which has no terminal
	bool session;
}tty_job;

static volatile sig_atomic_t handled;

static void job_handler(int sig){
	(void)sig;
	handled=1;
}

static int job_use(const tty_job*job){
	int sig=job->writes?SIGTTOU:SIGTTIN;
	char data[sizeof(LINE)];
	sigset_t set;
	ssize_t n;
	handled=0;
	signal(sig,job->signal==JOB_IGNORES?SIG_IGN:job_handler);
	sigemptyset(&set);
	sigaddset(&set,sig);
	sigprocmask(job->signal==JOB_BLOCKS?SIG_BLOCK:SIG_UNBLOCK,&set,NULL);
	errno=0;
	n=job->writes?write(job->fd,LINE,strlen(LINE)):read(job->fd,data,sizeof(data));
	if(n>=0)return n==(ssize_t)strlen(LINE)?handled*HANDLED:NO_ANSWER;
	return errno+handled*HANDLED;
}

// a job in a group of its own, whose parent is the leader of the session
static int job_run(const tty_job*job){
	int answer[2],gone[2];
	unsigned char result=NO_ANSWER;
	pid_t child;
	if(pipe(answer))return NO_ANSWER;
	if(pipe(gone)){
		close(answer[0]),close(answer[1]);
		return NO_ANSWER;
	}
	if(!(child=fork())){
		char byte;
		if(job->session?setsid()<0:setpgid(0,0))_exit(1);
		if(job->orphan){
			pid_t parent=getpid();
			if((child=fork()))_exit(child<0);
			close(gone[1]);
			// the end of the pipe comes before the parent is no longer the parent
			(void)read(gone[0],&byte,1);
			while(getppid()==parent)usleep(1000);
		}
		result=(unsigned char)job_use(job);
		_exit(write(answer[1],&result,1)!=1);
	}
	close(answer[1]),close(gone[0]),close(gone[1]);
	if(child>0&&read(answer[0],&result,1)!=1)result=NO_ANSWER;
	close(answer[0]);
	if(child>0)while(waitpid(child,NULL,0)<0&&errno==EINTR);
	return result;
}

static bool job_answers(tty_job job,int expected){
	return job_run(&job)==expected;
}

// a job that has no handler stops, and its parent is told by which signal
static bool job_stops(int fd){
	int status=0;
	bool stopped;
	pid_t child=fork();
	if(!child){
		char data[sizeof(LINE)];
		signal(SIGTTIN,SIG_DFL);
		if(setpgid(0,0))_exit(1);
		_exit(read(fd,data,sizeof(data))<0);
	}
	stopped=child>0&&waitpid(child,&status,WUNTRACED)==child&&WIFSTOPPED(status)&&WSTOPSIG(status)==SIGTTIN;
	if(child>0&&(stopped||(!WIFEXITED(status)&&!WIFSIGNALED(status)))){
		kill(child,SIGKILL);
		waitpid(child,NULL,0);
	}
	return stopped;
}

// one that stopped for it goes on once it is continued in the foreground
static bool job_resumes(int fd,int master,bool writes){
	int status=0;
	bool good;
	pid_t child=fork();
	signal(SIGTTOU,SIG_IGN);
	if(!child){
		char data[sizeof(LINE)];
		signal(writes?SIGTTOU:SIGTTIN,SIG_DFL);
		if(setpgid(0,0))_exit(1);
		_exit((writes?write(fd,LINE,strlen(LINE)):read(fd,data,sizeof(data)))!=(ssize_t)strlen(LINE));
	}
	good=child>0&&waitpid(child,&status,WUNTRACED)==child&&WIFSTOPPED(status)&&!tcsetpgrp(fd,child)&&
		(writes||write(master,LINE,strlen(LINE))==(ssize_t)strlen(LINE))&&!kill(child,SIGCONT)&&
		waitpid(child,&status,0)==child;
	if(child>0&&!good){
		kill(child,SIGKILL);
		waitpid(child,NULL,0);
	}
	return !tcsetpgrp(fd,getpgrp())&&good&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static unsigned jobs_read(int slave,int master){
	unsigned bad=0;
	if(!job_answers((tty_job){.fd=slave},EINTR+HANDLED))bad|=1U<<0;
	if(!job_answers((tty_job){.fd=slave,.signal=JOB_IGNORES},EIO))bad|=1U<<1;
	if(!job_answers((tty_job){.fd=slave,.signal=JOB_BLOCKS},EIO))bad|=1U<<2;
	if(!job_answers((tty_job){.fd=slave,.orphan=true},EIO))bad|=1U<<3;
	if(!job_stops(slave))bad|=1U<<4;
	// it is not the terminal of another session, whose processes are in no background of it
	if(master>=0&&(write(master,LINE,strlen(LINE))!=(ssize_t)strlen(LINE)||
		!job_answers((tty_job){.fd=slave,.session=true},0)))bad|=1U<<5;
	if(master>=0&&!job_resumes(slave,master,false))bad|=1U<<6;
	return bad;
}

static unsigned jobs_write(int slave){
	struct termios mode,saved;
	unsigned bad=0;
	if(!job_answers((tty_job){.fd=slave,.writes=true},0))bad|=1U<<0;
	if(tcgetattr(slave,&saved))return ~0U;
	mode=saved;
	mode.c_lflag|=TOSTOP;
	if(tcsetattr(slave,TCSANOW,&mode))return ~0U;
	if(!job_answers((tty_job){.fd=slave,.writes=true},EINTR+HANDLED))bad|=1U<<1;
	if(!job_answers((tty_job){.fd=slave,.writes=true,.signal=JOB_IGNORES},0))bad|=1U<<2;
	if(!job_answers((tty_job){.fd=slave,.writes=true,.signal=JOB_BLOCKS},0))bad|=1U<<3;
	if(!job_answers((tty_job){.fd=slave,.writes=true,.orphan=true},EIO))bad|=1U<<4;
	if(!job_answers((tty_job){.fd=slave,.writes=true,.session=true},0))bad|=1U<<5;
	if(!job_resumes(slave,-1,true))bad|=1U<<6;
	// the console is there for others after this
	if(tcsetattr(slave,TCSANOW,&saved))return ~0U;
	return bad;
}

// runs in the leader of a session that has the terminal, with all else it does in its foreground
static bool jobs_session(unsigned*bad_read,unsigned*bad_write,bool console){
	unsigned bad[2]={~0U,~0U};
	int report[2];
	pid_t child;
	if(pipe(report))return false;
	if(!(child=fork())){
		int master=-1,slave=-1;
		signal(SIGHUP,SIG_IGN);
		if(setsid()<0)_exit(1);
		if(console)slave=open("/dev/console",O_RDWR|O_NOCTTY);
		else if(openpty(&master,&slave,NULL,NULL,NULL))_exit(2);
		if(slave<0||ioctl(slave,TIOCSCTTY,0))_exit(3);
		bad[0]=jobs_read(slave,master);
		bad[1]=jobs_write(slave);
		_exit(write(report[1],bad,sizeof(bad))!=sizeof(bad));
	}
	close(report[1]);
	bool good=child>0&&read(report[0],bad,sizeof(bad))==sizeof(bad);
	close(report[0]);
	if(child>0)while(waitpid(child,NULL,0)<0&&errno==EINTR);
	*bad_read=bad[0],*bad_write=bad[1];
	return good;
}

void test_tty_jobs(void){
	static const char*const reads[]={
		"a read from the background sends SIGTTIN",
		"a read from the background fails when SIGTTIN is ignored",
		"a read from the background fails when SIGTTIN is blocked",
		"a read from the background fails when no parent is there to continue the group",
		"a read from the background stops a job that does not handle SIGTTIN",
		"a process of another session reads the terminal",
		"a read that stopped a job goes on in the foreground",
	},*const writes[]={
		"a write from the background is let through without TOSTOP",
		"a write from the background sends SIGTTOU with TOSTOP",
		"a write from the background is let through when SIGTTOU is ignored",
		"a write from the background is let through when SIGTTOU is blocked",
		"a write from the background fails when no parent is there to continue the group",
		"a process of another session writes to the terminal",
		"a write that stopped a job goes on in the foreground",
	};
	unsigned bad_read,bad_write;
	ktest_check(jobs_session(&bad_read,&bad_write,false),"a session with a PTY answers for its jobs");
	for(unsigned i=0;i<sizeof(reads)/sizeof(*reads);i++)ktest_check(!(bad_read&1U<<i),reads[i]);
	for(unsigned i=0;i<sizeof(writes)/sizeof(*writes);i++)ktest_check(!(bad_write&1U<<i),writes[i]);
	ktest_check(jobs_session(&bad_read,&bad_write,true)&&!bad_read,"reads of the console from the background do the same");
	ktest_check(!bad_write,"writes to the console from the background do the same");
}
