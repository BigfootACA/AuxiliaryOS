/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../sh.h"
#include<pty.h>
#include<sys/socket.h>
#include<sys/un.h>

#define OUTPUT_SIZE 8192

typedef struct script_result{
	int status;
	char output[OUTPUT_SIZE];
}script_result;

static unsigned passed;
static unsigned failed;

typedef enum fault_case{
	FAULT_NONE,
	FAULT_JOB_ALLOC,
	FAULT_JOB_COMMAND,
	FAULT_JOB_TABLE,
	FAULT_PIPE_FORK,
	FAULT_PIPE_PIPE,
	FAULT_GROUP_ACCESS,
	FAULT_GROUP_GONE,
}fault_case;

static int fail_malloc=-1,fail_fork=-1,fail_pipe=-1;
static bool fail_strdup,record_children;
static int fail_group;
static pid_t started_children[8];
static size_t started_count;

extern void*__real_malloc(size_t size);
extern char*__real_strdup(const char*text);
extern pid_t __real_fork(void);
extern int __real_pipe(int pipefd[2]);
extern int __real_setpgid(pid_t pid,pid_t pgid);

void*__wrap_malloc(size_t size){
	if(fail_malloc==0){
		fail_malloc=-1;
		errno=ENOMEM;
		return NULL;
	}
	if(fail_malloc>0)fail_malloc--;
	return __real_malloc(size);
}

char*__wrap_strdup(const char*text){
	if(fail_strdup){
		fail_strdup=false;
		errno=ENOMEM;
		return NULL;
	}
	return __real_strdup(text);
}

pid_t __wrap_fork(void){
	pid_t pid;

	if(fail_fork==0){
		fail_fork=-1;
		errno=EAGAIN;
		return -1;
	}
	if(fail_fork>0)fail_fork--;
	pid=__real_fork();
	if(pid>0&&record_children&&started_count<SH_ARRAY_SIZE(started_children))
		started_children[started_count++]=pid;
	return pid;
}

int __wrap_pipe(int pipefd[2]){
	if(fail_pipe==0){
		fail_pipe=-1;
		errno=EMFILE;
		return -1;
	}
	if(fail_pipe>0)fail_pipe--;
	return __real_pipe(pipefd);
}

int __wrap_setpgid(pid_t pid,pid_t pgid){
	if(pid>0&&fail_group){
		errno=fail_group;
		fail_group=0;
		return -1;
	}
	return __real_setpgid(pid,pgid);
}

static bool already_reaped(pid_t pid){
	int status;
	pid_t waited=waitpid(pid,&status,WNOHANG);
	bool reaped=waited<0&&errno==ECHILD;

	if(!waited)sh_terminate_children(&pid,1);
	return reaped;
}

static pid_t idle_child(bool stopped){
	pid_t pid=fork();

	if(!pid){
		sh_child_signals();
		if(stopped)raise(SIGSTOP);
		for(;;)pause();
	}
	if(pid>0&&stopped){
		int status;

		if(waitpid(pid,&status,WUNTRACED)!=pid||!WIFSTOPPED(status)){
			sh_terminate_children(&pid,1);
			return -1;
		}
	}
	return pid;
}

static int job_failure_test(fault_case fault){
	pid_t children[64],pid;
	size_t count=0;
	bool ok=false;
	char*wait_args[]={"wait",NULL};
	int result,error;

	if(fault==FAULT_JOB_TABLE){
		while(count<SH_ARRAY_SIZE(children)){
			pid=idle_child(false);
			if(pid<0)break;
			if(sh_add_job(0,pid,"table test",&pid,1)<0){
				error=errno;
				ok=error==ENOSPC&&count>0&&sh_job_count()==count;
				ok=already_reaped(pid)&&ok;
				break;
			}
			children[count++]=pid;
		}
		for(size_t index=0;index<count;index++)kill(children[index],SIGTERM);
		sh_job_builtin(1,wait_args);
		return ok&&!sh_job_count()?0:1;
	}
	pid=idle_child(fault==FAULT_JOB_COMMAND);
	if(pid<0)return 1;
	if(fault==FAULT_JOB_COMMAND){
		fail_strdup=true;
		result=sh_wait_foreground(0,pid,"command test",&pid,1);
	}else{
		fail_malloc=0;
		result=sh_add_job(0,pid,"allocation test",&pid,1);
	}
	error=errno;
	ok=result==(fault==FAULT_JOB_COMMAND?1:-1)&&error==ENOMEM&&!sh_job_count();
	ok=already_reaped(pid)&&ok;
	if(sh_job_count())sh_job_builtin(1,wait_args);
	pid=idle_child(false);
	if(pid<0)return 1;
	if(sh_add_job(0,pid,"recovery test",&pid,1)<0)return 1;
	kill(pid,SIGTERM);
	sh_job_builtin(1,wait_args);
	return ok&&!sh_job_count()?0:1;
}

static unsigned int open_fds(void){
	unsigned int count=0;

	for(int descriptor=0;descriptor<32;descriptor++)
		if(fcntl(descriptor,F_GETFD)>=0)count++;
	return count;
}

static void check(bool condition,const char*name,const script_result*result){
	if(condition){
		passed++;
		return;
	}
	failed++;
	printf(
		"FAIL: %s (status %d)\n--- output ---\n%s--- end ---\n",
		name,result?result->status:-1,result?result->output:""
	);
}

static int run_script_fault(const char*script,script_result*result,fault_case fault){
	char buffer[512];
	int pipefd[2];
	pid_t pid,waited;
	size_t length=0;
	ssize_t got;
	int status;
	result->output[0]=0;
	if(pipe(pipefd)<0)return -1;
	fflush(NULL);
	pid=fork();
	if(pid==0){
		char*const argv[]={"sh",NULL};
		close(pipefd[0]);
		if(dup2(pipefd[1],1)<0||dup2(pipefd[1],2)<0)_exit(1);
		close(pipefd[1]);
		sh_init_vars(argv[0]);
		sh_pid=getpid();
		sh_interactive=false;
		sh_init_job_control();
		if(fault==FAULT_JOB_ALLOC||fault==FAULT_JOB_COMMAND||fault==FAULT_JOB_TABLE)
			status=job_failure_test(fault);
		else{
			unsigned int descriptors=open_fds();

			if(fault==FAULT_PIPE_FORK)fail_fork=1;
			if(fault==FAULT_PIPE_PIPE)fail_pipe=1;
			if(fault==FAULT_GROUP_ACCESS||fault==FAULT_GROUP_GONE){
				sh_interactive=true;
				fail_group=fault==FAULT_GROUP_ACCESS?EACCES:ESRCH;
			}
			record_children=fault==FAULT_PIPE_FORK||fault==FAULT_PIPE_PIPE;
			status=sh_eval(script);
			if(record_children){
				bool clean=status==1&&started_count==1&&open_fds()==descriptors;

				for(size_t child_index=0;child_index<started_count;child_index++)
					clean=already_reaped(started_children[child_index])&&clean;
				status=clean?0:1;
			}
		}
		fflush(NULL);
		_exit(sh_should_exit?sh_exit_status:status);
	}
	close(pipefd[1]);
	if(pid<0){
		close(pipefd[0]);
		return -1;
	}
	while((got=read(pipefd[0],buffer,sizeof(buffer)))>0){
		size_t copy=(size_t)got;
		if(copy>OUTPUT_SIZE-1-length)copy=OUTPUT_SIZE-1-length;
		memcpy(result->output+length,buffer,copy);
		length+=copy;
	}
	result->output[length]=0;
	close(pipefd[0]);
	do waited=waitpid(pid,&status,0);while(waited<0&&errno==EINTR);
	if(waited<0)return -1;
	result->status=WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status);
	return 0;
}

static int run_script(const char*script,script_result*result){
	return run_script_fault(script,result,FAULT_NONE);
}

static void failure_tests(void){
	static script_result result;
	const char*names[]={
		"job member allocation failure cancels and reaps its child",
		"job command allocation failure cancels and reaps a stopped child",
		"full job table preserves existing jobs and reaps a rejected child",
		"partial pipeline fork failure closes descriptors and reaps members",
		"partial pipeline pipe failure closes descriptors and reaps members",
		"parent setpgid tolerates EACCES after the child sets its group",
		"parent setpgid tolerates ESRCH while retaining its child status",
	};
	for(fault_case fault=FAULT_JOB_ALLOC;fault<=FAULT_GROUP_GONE;fault++){
		const char*script=fault>=FAULT_GROUP_ACCESS?"/bin/sh -c 'exit 7'":
			"sleep 30 | cat | cat";
		int expected=fault>=FAULT_GROUP_ACCESS?7:0;
		bool ok=run_script_fault(script,&result,fault)==0;

		check(ok&&result.status==expected,names[fault-FAULT_JOB_ALLOC],&result);
	}
}

static void repeated_stop_test(void){
	int status;
	pid_t waited,pid=fork();
	bool ok=false;

	if(!pid){
		sh_child_signals();
		raise(SIGSTOP);
		raise(SIGSTOP);
		_exit(7);
	}
	if(pid<0){
		check(false,"a new stop supersedes an unreported continuation",NULL);
		return;
	}
	do waited=waitpid(pid,&status,WUNTRACED);while(waited<0&&errno==EINTR);
	if(waited==pid&&WIFSTOPPED(status)&&kill(pid,SIGCONT)==0){
		do waited=waitpid(pid,&status,WUNTRACED);while(waited<0&&errno==EINTR);
		if(waited==pid&&WIFSTOPPED(status)){
			waited=waitpid(pid,&status,WNOHANG|WCONTINUED);
			ok=waited==0;
		}
	}
	sh_terminate_children(&pid,1);
	check(ok,"a new stop supersedes an unreported continuation",NULL);
}

static void expect_script(
	const char*name,const char*script,const char*output,int status
){
	static script_result result;
	bool ok=run_script(script,&result)==0;
	check(ok&&result.status==status&&!strcmp(result.output,output),name,&result);
}

static void expect_login_shell(void){
	int status=0;
	pid_t pid=fork();
	if(!pid){
		char*argv[]={"-sh","-c","exit 7",NULL};
		char*envp[]={"PATH=/bin",NULL};
		execve("/bin/sh",argv,envp);
		_exit(127);
	}
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))
		status=127<<8;
	check(WEXITSTATUS(status)==7,"login starts sh with a leading dash",NULL);
}

static void expect_error(
	const char*name,const char*script,int status,
	const char*message,const char*forbidden
){
	static script_result result;
	bool ok=run_script(script,&result)==0;
	check(ok&&result.status==status&&strstr(result.output,message)&&
		(!forbidden||!*forbidden||!strstr(result.output,forbidden)),name,&result);
}

static void break_continue_tests(void){
	expect_script(
		"break leaves the loop without running the rest of its body",
		"for x in 1 2 3; do echo $x; break; echo no; done; echo done\n",
		"1\ndone\n",0
	);
	expect_script(
		"continue starts the next for iteration",
		"for x in 1 2 3; do echo $x; continue; echo no; done; echo done\n",
		"1\n2\n3\ndone\n",0
	);
	expect_script(
		"break 2 leaves two nested for loops",
		"for a in 1 2; do for b in 1 2; do echo $a$b; break 2; done; echo no; done; echo done\n",
		"11\ndone\n",0
	);
	expect_script(
		"continue 2 resumes the outer for loop",
		"for a in 1 2; do for b in 1 2 3; do echo $a$b; continue 2; done; echo no; done; echo done\n",
		"11\n21\ndone\n",0
	);
	expect_script(
		"break larger than the loop depth leaves all loops",
		"for a in 1 2; do for b in 1 2; do echo $a$b; break 99; done; echo no; done; echo done\n",
		"11\ndone\n",0
	);
	expect_script(
		"while honours continue and break",
		"n=0; while [ $n -lt 5 ]; do n=$((n+1)); [ $n -eq 2 ] && continue; echo $n; [ $n -eq 3 ] && break; done; echo done\n",
		"1\n3\ndone\n",0
	);
	expect_script(
		"until honours continue and break",
		"n=0; until [ $n -ge 3 ]; do n=$((n+1)); [ $n -eq 2 ] && continue; echo $n; done; echo done\n",
		"1\n3\ndone\n",0
	);
	expect_script(
		"break in a while condition ends the loop",
		"while break; do echo no; done; echo done\n",
		"done\n",0
	);
	expect_script(
		"control flow crosses if and case",
		"for x in 1; do case $x in 1) if true; then break; fi;; esac; echo no; done; echo done\n",
		"done\n",0
	);
	expect_script(
		"control flow crosses a sourced file",
		"for x in 1 2; do echo o$x; echo 'echo s; break; echo no' > /tmp/sh-flow; . /tmp/sh-flow; echo a$x; done; echo done\n",
		"o1\ns\ndone\n",0
	);
	expect_script(
		"continue in an inverted command still reaches the loop",
		"for x in 1; do ! continue; echo no; done; echo done\n",
		"done\n",0
	);
	expect_script(
		"a function loops and breaks independently",
		"f() { for x in 1 2; do echo f$x; break; done; echo fa; }; f; echo done\n",
		"f1\nfa\ndone\n",0
	);
	expect_script(
		"a pipeline subshell cannot break its parent loop",
		"for n in 1 2; do echo o$n; echo x | { echo p; break; echo no; }; echo a$n; done; echo done\n",
		"o1\np\na1\no2\np\na2\ndone\n",0
	);
	expect_script(
		"a parenthesized subshell cannot break its parent loop",
		"for n in 1 2; do ( echo s$n; break; echo no ); echo a$n; done; echo done\n",
		"s1\na1\ns2\na2\ndone\n",0
	);
	expect_script(
		"a command substitution cannot break its parent loop",
		"for n in 1 2; do echo o$n; x=$(echo s; break; echo no); echo a$n:$x; done; echo done\n",
		"o1\na1:s\no2\na2:s\ndone\n",0
	);
	expect_error(
		"break outside a loop is diagnosed",
		"break; echo after:$?\n",
		0,"only meaningful in a loop",""
	);
	expect_error(
		"continue outside a loop is diagnosed",
		"continue; echo after:$?\n",
		0,"only meaningful in a loop",""
	);
	expect_error(
		"break rejects level zero",
		"for x in 1; do break 0; echo no; done; echo done\n",
		2,"invalid loop level","done"
	);
	expect_error(
		"continue rejects a non-numeric level",
		"for x in 1; do continue nope; echo no; done; echo done\n",
		2,"invalid loop level","done"
	);
}

static void arithmetic_tests(void){
	expect_script(
		"arithmetic precedence and grouping",
		"echo $((1+2*3)) $(((1+2)*3)) $((16/3)) $((16%3))\n",
		"7 9 5 1\n",0
	);
	expect_script(
		"arithmetic relation, equality and bitwise operators",
		"echo $((1<2)) $((1<=1)) $((2>1)) $((1==1)) $((1!=1)) $((6&3)) $((4|1)) $((3^1))\n",
		"1 1 1 1 0 2 5 2\n",0
	);
	expect_script(
		"arithmetic logical and ternary operators",
		"echo $((1&&2)) $((0&&2)) $((1||0)) $((0||0)) $((1?4:5)) $((0?4:5))\n",
		"1 0 1 0 4 5\n",0
	);
	expect_script(
		"whitespace separates logical and bitwise operators",
		"echo $((1 && 2)) $((0 || 3)) $((6 & 3)) $((4 | 1))\n",
		"1 1 2 5\n",0
	);
	expect_script(
		"arithmetic unary, shift and base prefixes",
		"echo $((~0)) $((!0)) $((-5)) $((1<<4)) $((17>>2)) $((0x10)) $((010))\n",
		"-1 1 -5 16 4 16 8\n",0
	);
	expect_script(
		"arithmetic reads and assigns variables",
		"x=5; echo $((x+1)) $((x+=2)) $x; echo $((x=9)) $x\n",
		"6 7 7\n9 9\n",0
	);
	expect_script(
		"unset and empty variables evaluate as zero",
		"unset none; empty=; echo $((none+2)) $((empty+3))\n",
		"2 3\n",0
	);
	expect_script(
		"arithmetic expands before parsing",
		"n=4; echo $((n*2)) $((1 + $((2+3)))) \"$((n+1))\"\n",
		"8 6 5\n",0
	);
	expect_script(
		"command substitution participates in arithmetic",
		"echo $(( $(echo 3) + 1 ))\n",
		"4\n",0
	);
	expect_script(
		"logical operators do not evaluate skipped operands",
		"echo $((1 || 1/0)) $((0 && 1/0)) $((1 ? 7 : 1/0))\n",
		"1 0 7\n",0
	);
	expect_script(
		"arithmetic expansion is one field and joins adjacent text",
		"IFS=:; echo \"<$((1+2))>\" x$((2+3))y\n",
		"<3> x5y\n",0
	);
	expect_error(
		"division by zero aborts a non-interactive shell",
		"echo before; echo $((1/0)); echo after\n",
		2,"division by zero","after"
	);
	expect_error(
		"invalid octal aborts a non-interactive shell",
		"echo $((08)); echo after\n",
		2,"arithmetic expression","after"
	);
}

static const char*const glob_dirs[]={
	"/tmp/sh-glob-test/d/sub","/tmp/sh-glob-test/d","/tmp/sh-glob-test",
};
static const char*const glob_files[]={
	"1","22","abc",".hidden","]x","st*r","d/x.txt","d/y.txt","d/sub/z",
};

static void glob_cleanup(void){
	char path[128];
	size_t i;

	for(i=0;i<SH_ARRAY_SIZE(glob_files);i++){
		snprintf(path,sizeof(path),"/tmp/sh-glob-test/%s",glob_files[i]);
		unlink(path);
	}
	for(i=0;i<SH_ARRAY_SIZE(glob_dirs);i++)rmdir(glob_dirs[i]);
}

struct dash_case{
	const char*script;
	const char*output;
	int status;
};

static const struct dash_case dash_cases[]={
#include"dash-cases.inc"
};

/* every snippet must behave exactly as /usr/bin/dash did when generated */
static void dash_tests(void){
	for(size_t i=0;i<SH_ARRAY_SIZE(dash_cases);i++)
		expect_script(dash_cases[i].script,dash_cases[i].script,
			dash_cases[i].output,dash_cases[i].status);
}

static void dirent_record_test(void){
	union{
		char bytes[24];
		uint64_t align;
	}record={{0}};
	const char*name=NULL;
	size_t length=0;
	ssize_t offset=0;
	uint16_t reclen=24;

	/* a minimal Linux record: d_name starts at 19, padded to 24 */
	memcpy(record.bytes+16,&reclen,sizeof(reclen));
	record.bytes[19]='a';
	check(sh_dirent_name(record.bytes,sizeof(record.bytes),&offset,&name,&length)&&
		offset==24&&length==1&&!strcmp(name,"a"),
		"a 24 byte directory record with a one character name is accepted",NULL);
	offset=0;
	reclen=8;
	memcpy(record.bytes+16,&reclen,sizeof(reclen));
	check(!sh_dirent_name(record.bytes,sizeof(record.bytes),&offset,&name,&length)&&
		offset==0,"a truncated directory record is rejected",NULL);
}

static void glob_tests(void){
	char path[128];
	size_t i;
	int fd;

	glob_cleanup();
	mkdir(glob_dirs[2],0755);
	mkdir(glob_dirs[1],0755);
	mkdir(glob_dirs[0],0755);
	for(i=0;i<SH_ARRAY_SIZE(glob_files);i++){
		snprintf(path,sizeof(path),"/tmp/sh-glob-test/%s",glob_files[i]);
		fd=open(path,O_WRONLY|O_CREAT,0644);
		if(fd>=0)close(fd);
	}
	expect_script("star expands to sorted visible names",
		"cd /tmp/sh-glob-test; echo *\n","1 22 ]x abc d st*r\n",0);
	expect_script("bracket range matches one character",
		"cd /tmp/sh-glob-test; echo [0-9]* ?? ?\n","1 22 22 ]x 1 d\n",0);
	expect_script("negated bracket and character class",
		"cd /tmp/sh-glob-test; echo [!0-9]* [^0-9]b* [[:digit:]]*\n",
		"]x abc d st*r abc 1 22\n",0);
	expect_script("a closing bracket first in a bracket is literal",
		"cd /tmp/sh-glob-test; echo []]x [!]]* \n","]x 1 22 abc d st*r\n",0);
	expect_script("a leading dot is matched only explicitly",
		"cd /tmp/sh-glob-test; echo .* .h* \\.hid* *hidden [.]hidden\n",
		". .. .hidden .hidden .hidden *hidden [.]hidden\n",0);
	expect_script("slashes are matched per path component",
		"cd /tmp/sh-glob-test; echo d/* d/*/z */*.txt */ d/s*/*\n",
		"d/sub d/x.txt d/y.txt d/sub/z d/x.txt d/y.txt d/ d/sub/z\n",0);
	expect_script("absolute patterns keep their prefix",
		"echo /tmp/sh-glob-test/[0-9]*\n",
		"/tmp/sh-glob-test/1 /tmp/sh-glob-test/22\n",0);
	expect_script("a pattern without matches stays literal",
		"cd /tmp/sh-glob-test; echo nomatch* d/none/* [z]\n",
		"nomatch* d/none/* [z]\n",0);
	expect_script("quoted and escaped pattern characters are literal",
		"cd /tmp/sh-glob-test; echo \"*\" '*' \\* \"[0-9]\"* st\\*r* \"st*\"* a\"*\"\n",
		"* * * [0-9]* st*r st*r a*\n",0);
	expect_script("quoted star in a larger word still anchors",
		"cd /tmp/sh-glob-test; echo \"a\"* \"ab\"? \"1\"[0-9]\n","abc abc 1[0-9]\n",0);
	expect_script("unquoted parameter results are expanded",
		"cd /tmp/sh-glob-test; p='[0-9]*'; echo $p; echo \"$p\"; echo ${p}\n",
		"1 22\n[0-9]*\n1 22\n",0);
	expect_script("field splitting happens before pathname expansion",
		"cd /tmp/sh-glob-test; v='2* abc z*'; for f in $v; do echo \"<$f>\"; done\n",
		"<22>\n<abc>\n<z*>\n",0);
	expect_script("command substitution output is expanded",
		"cd /tmp/sh-glob-test; echo $(echo '[0-9]*') \"$(echo '[0-9]*')\"\n",
		"1 22 [0-9]*\n",0);
	expect_script("for loops iterate over matches",
		"cd /tmp/sh-glob-test; for f in [0-9]*; do echo \"<$f>\"; done\n",
		"<1>\n<22>\n",0);
	expect_script("set -f disables pathname expansion",
		"cd /tmp/sh-glob-test; set -f; echo [0-9]*; set +f; echo [0-9]*; "
		"set -o noglob; echo 2*; set +o noglob; echo 2*\n",
		"[0-9]*\n1 22\n2*\n22\n",0);
	expect_script("a backslash quotes the next character",
		"echo a\\ b\\\\c \\q \"x\\ty\"\n","a b\\c q x\\ty\n",0);
	expect_script("case patterns honor quoting",
		"case a in \"*\") echo star;; a) echo a;; esac; "
		"case '*' in \"*\") echo star;; esac; "
		"case x in \\*) echo no;; *) echo other;; esac; "
		"case ab in a\"*\") echo no;; a?) echo ab;; esac\n",
		"a\nstar\nother\nab\n",0);
	expect_script("a quoted bang in a bracket expression is literal",
		"case b in [\\!a]) echo in;; *) echo out;; esac; "
		"case '!' in [\\!a]) echo in;; esac; case a in [\\!a]) echo in;; esac\n",
		"out\nin\nin\n",0);
	expect_script("collating and equivalence atoms can form ranges",
		"case a in [[.a.]-c]) echo coll-a;; *) echo coll-no-a;; esac; "
		"case d in [![.a.]-c]) echo coll-neg-d;; *) echo coll-no-d;; esac; "
		"case a in [[=a=]-c]) echo equiv-a;; *) echo equiv-no-a;; esac; "
		"case - in [[=a=]-c]) echo equiv-dash;; *) echo equiv-no-dash;; esac; "
		"case d in [^[=a=]-c]) echo equiv-neg-d;; *) echo equiv-no-d;; esac; "
		"case - in [^[=a=]-c]) echo equiv-no-neg-dash;; *) echo equiv-neg-dash;; esac; "
		"cd /tmp/sh-glob-test; echo [[.a.]-c]* [![.a.]-c]* "
		"[[=a=]-c]* [![=a=]-c]*\n",
		"coll-a\ncoll-neg-d\nequiv-a\nequiv-dash\nequiv-neg-d\nequiv-neg-dash\n"
		"abc 1 22 ]x d st*r abc 1 22 ]x d st*r\n",0);
	expect_script("nested parameter expansions inside a removal pattern",
		"p='a*'; v=abc; echo ${v#${p}} ${v##${p}x}\n","bc abc\n",0);
	expect_script("an unterminated brace expansion stays literal text",
		"echo ${v#a\n","${v#a\n",0);
	dirent_record_test();
	dash_tests();
	glob_cleanup();
}

static void brace_depth_test(void){
	const size_t layers=200000;
	const size_t prefix=6,suffix=2;
	char*word=malloc(layers*(prefix+suffix)+2);
	char*expanded;
	size_t at=0;
	if(!word){
		check(false,"nested brace scanning is bounded",NULL);
		return;
	}
	for(size_t i=0;i<layers;i++){
		memcpy(word+at,"${x:-\"",prefix);
		at+=prefix;
	}
	word[at++]='x';
	for(size_t i=0;i<layers;i++){
		memcpy(word+at,"\"}",suffix);
		at+=suffix;
	}
	word[at]=0;
	expanded=sh_expand_word(word);
	check(expanded!=NULL,"nested brace scanning is bounded",NULL);
	free(expanded);
	free(word);
}

static void parameter_trim_tests(void){
	expect_script("prefix and suffix removal use shortest and longest matches",
		"f=/a/b/c.tar.gz; echo ${f#*/} ${f##*/} ${f%.*} ${f%%.*} ${f%/*} "
		"${f%%/*}x ${f#nomatch} ${f%nomatch}\n",
		"a/b/c.tar.gz c.tar.gz /a/b/c.tar /a/b/c /a/b x "
		"/a/b/c.tar.gz /a/b/c.tar.gz\n",0);
	expect_script("removal patterns support brackets and parameters",
		"v=abc123; p='*[a-z]'; echo ${v%[0-9]*} ${v%%[0-9]*} ${v##*[a-z]} "
		"${v##$p}\n","abc12 abc 123 123\n",0);
	expect_script("quoted removal patterns are literal",
		"set -f; v='*x*'; echo ${v#\"*\"} ${v#\\*} ${v%\"*\"} ${v#*}\n",
		"x* x* *x *x*\n",0);
	expect_script("removal works in double quotes and on unset variables",
		"f=a.b.c; echo \"${f%.*}\" \"<${none%x}>\" \"${f#a.}\"\n",
		"a.b <> b.c\n",0);
}

static void test_builtin_tests(void){
	expect_script("test supports -a and -o connectives",
		"[ 1 = 1 -a 2 = 2 ] && echo a; [ 1 = 2 -o 2 = 2 ] && echo b; "
		"[ 1 = 1 -a 2 = 3 ] || echo c; test -n x -a -z '' && echo d\n",
		"a\nb\nc\nd\n",0);
	expect_script("test supports parentheses and negation",
		"[ \\( 1 = 2 -o 3 = 3 \\) -a ! 4 = 5 ] && echo a; "
		"[ ! \\( 1 = 1 \\) ] || echo b; [ ! -e /nonexistent -a -d /tmp ] && echo c\n",
		"a\nb\nc\n",0);
	expect_script("test -o has lower precedence than -a",
		"[ 1 = 1 -o 1 = 2 -a 1 = 2 ] && echo yes\n","yes\n",0);
	expect_script("test -t reports a descriptor that is not a terminal",
		"[ -t 99 ]; echo $?; [ -t x ]; echo $?\n","1\n1\n",0);
	expect_script("test compares files with -nt, -ot and -ef",
		"[ /tmp -ef /tmp/. ] && echo same; [ /tmp -nt /nonexistent ] && echo new; "
		"[ /nonexistent -ot /tmp ] && echo old\n","same\nnew\nold\n",0);
	expect_script("test keeps its two and three argument forms",
		"[ ! ]; echo $?; [ -n ]; echo $?; [ ! x ]; echo $?; [ = = = ]; echo $?\n",
		"0\n0\n1\n0\n",0);
	expect_script("test applies the POSIX rules for one to four operands",
		"test '(' '!' ')'; echo $?; test '(' = ')'; echo $?; "
		"test ! '(' x ')'; echo $?; test '(' '' ')'; echo $?\n","0\n1\n1\n1\n",0);
	expect_error("test rejects a non-integer operand",
		"test abc -eq 0; echo $?\n",0,"integer expression expected","");
	expect_script("test integer operands accept blanks and a sign",
		"test ' 7' -eq +7; echo $?; test -3 -lt 0; echo $?; "
		"test 1.5 -eq 1 2>/dev/null; echo $?; test '' -eq 0 2>/dev/null; echo $?\n",
		"0\n0\n2\n2\n",0);
	expect_script("test treats an out of range integer as an error",
		"test 99999999999999999999 -eq 1 2>/dev/null; echo $?\n","2\n",0);
	expect_error("test rejects trailing operands",
		"[ a b ]; echo $?\n",0,"syntax error","");
}

static void process_group_tests(void){
	char command[256];
	char expected[32];
	long group=(long)getpgrp();

	snprintf(command,sizeof(command),"/bin/sh-selftest --check-pgrp %ld",group);
	expect_script("foreground command stays in the shell process group",
		command,"GROUP_OK\n",0);
	snprintf(command,sizeof(command),"/bin/sh-selftest --check-pgrp %ld | cat",group);
	expect_script("foreground pipeline stays in the shell process group",
		command,"GROUP_OK\n",0);
	snprintf(command,sizeof(command),"(/bin/sh-selftest --check-pgrp %ld)",group);
	expect_script("foreground subshell stays in the shell process group",
		command,"GROUP_OK\n",0);
	snprintf(command,sizeof(command),
		"/bin/sh -c '/bin/sh-selftest --check-pgrp %ld'",group);
	expect_script("command string keeps the inherited process group",
		command,"GROUP_OK\n",0);
	snprintf(command,sizeof(command),
		"/bin/sh-selftest --check-pgrp %ld & wait",group);
	expect_script("background command stays in the shell process group",
		command,"GROUP_OK\n",0);
	snprintf(command,sizeof(command),
		"printf x | /bin/sh-selftest --check-pgrp %ld & wait",group);
	expect_script("background pipeline stays in the shell process group",
		command,"GROUP_OK\n",0);
	snprintf(command,sizeof(command),
		"(/bin/sh-selftest --check-pgrp %ld) & wait",group);
	expect_script("background subshell stays in the shell process group",
		command,"GROUP_OK\n",0);
	expect_script("wait for a background pipeline includes every child",
		"rm -f /tmp/sh-bg-wait; "
		"(sleep 1; printf READY > /tmp/sh-bg-wait) | true & "
		"wait $!; test -f /tmp/sh-bg-wait","",0);
	expect_script("wait preserves a background pipeline exit status",
		"true | /bin/sh -c 'exit 7' & wait $!","",7);
	snprintf(expected,sizeof(expected),"%d 7\n",128+SIGSTOP);
	expect_script("wait reaches an older stopped job after reaping a newer job",
		"/bin/sh -c 'kill -STOP $$; exit 7' & first=$!; wait $first; "
		"true & wait; stopped=$?; kill -CONT $first; wait $first; "
		"echo \"$stopped $?\"",expected,0);
	expect_error("noninteractive fg requires job control",
		"fg",1,"no job control","");
	expect_error("noninteractive bg requires job control",
		"bg",1,"no job control","");
}

static void multiple_wait_tests(void){
	expect_script("wait consumes multiple PIDs and returns the last status",
		"/bin/sh -c 'exit 3' & first=$!; /bin/sh -c 'exit 7' & second=$!; "
		"wait $first $second; status=$?; wait $first; echo \"$status $?\"",
		"7 127\n",0);
	expect_script("wait follows operand order rather than launch order",
		"/bin/sh -c 'exit 3' & first=$!; /bin/sh -c 'exit 7' & second=$!; "
		"wait $second $first","",3);
	expect_script("wait accepts multiple numeric jobs",
		"/bin/sh -c 'exit 3' & /bin/sh -c 'exit 7' & wait %1 %2","",7);
	expect_script("wait mixes job and PID operands",
		"/bin/sh -c 'exit 3' & /bin/sh -c 'exit 7' & wait %1 $!","",7);
	expect_script("wait proceeds after an unknown PID",
		"/bin/sh -c 'exit 7' & wait 2147483647 $!","",7);
	expect_script("wait returns 127 when its last PID is unknown",
		"true & first=$!; wait $first 2147483647; status=$?; "
		"wait $first; echo \"$status $?\"","127 127\n",0);
	expect_script("wait proceeds after an unknown job",
		"/bin/sh -c 'exit 7' & wait %missing %1","",7);
	expect_script("wait reports a repeated consumed operand as unknown",
		"true & wait $! $!","",127);
	expect_script("multiple wait operands include every pipeline member",
		"rm -f /tmp/sh-multi-wait; "
		"(sleep 1; printf READY > /tmp/sh-multi-wait) | true & first=$!; "
		"/bin/sh -c 'exit 7' & wait $first %2; status=$?; "
		"test -f /tmp/sh-multi-wait && echo \"$status\"","7\n",0);
}

#define FILE_TEST_ROOT "/tmp/sh-test-file-types"
#define FILE_TEST_PATH(name) FILE_TEST_ROOT "/" name

static bool create_file_test_file(const char*name,const char*contents,mode_t mode){
	char path[128];
	FILE*file;
	snprintf(path,sizeof(path),"%s/%s",FILE_TEST_ROOT,name);
	if(!(file=fopen(path,"w")))return false;
	if(contents&&fputs(contents,file)<0){fclose(file);return false;}
	if(fclose(file)<0)return false;
	return chmod(path,mode)==0;
}

static bool remove_file_test_fixtures(void){
	static const char*files[]={
		"regular","empty","setgid","setuid",
		"readable","unreadable","writable","readonly",
		"executable","noexec","block","fifo","fifo-link","block-link","char-link",
		"directory-link","regular-link","dangling-link","setgid-link",
		"setuid-link","readable-link","writable-link","executable-link",
		"socket","socket-link","effective-none","uid-r-allow","uid-r-real",
		"uid-w-allow","uid-w-real","uid-x-allow","uid-x-real",
		"gid-r-allow","gid-r-real","gid-w-allow","gid-w-real",
		"gid-x-allow","gid-x-real",
	};
	char path[128];
	bool clean=true;
	for(size_t index=0;index<SH_ARRAY_SIZE(files);index++){
		snprintf(path,sizeof(path),"%s/%s",FILE_TEST_ROOT,files[index]);
		if(unlink(path)<0&&errno!=ENOENT)clean=false;
	}
	if(rmdir(FILE_TEST_PATH("directory"))<0&&errno!=ENOENT)clean=false;
	if(rmdir(FILE_TEST_ROOT)<0&&errno!=ENOENT)clean=false;
	return clean;
}

static void expect_unary_test(
	const char*name,const char*operator,const char*operand,int expected
){
	static script_result result;
	char script[256];
	bool ok=snprintf(script,sizeof(script),"test %s %s",operator,operand)>0;
	ok=ok&&run_script(script,&result)==0;
	check(ok&&result.status==expected,name,&result);
}

static void file_test_tests(void){
	typedef struct unary_test{
		const char*operator,*value,*false_value,*missing_value;
	}unary_test;
	static const unary_test tests[]={
		{"-b",FILE_TEST_PATH("block-link"),FILE_TEST_PATH("regular"),FILE_TEST_PATH("missing")},
		{"-c","/dev/null",FILE_TEST_PATH("regular"),FILE_TEST_PATH("missing")},
		{"-d",FILE_TEST_PATH("directory-link"),FILE_TEST_PATH("regular"),FILE_TEST_PATH("missing")},
		{"-e",FILE_TEST_PATH("regular-link"),FILE_TEST_PATH("dangling-link"),FILE_TEST_PATH("missing")},
		{"-f",FILE_TEST_PATH("regular-link"),FILE_TEST_PATH("directory"),FILE_TEST_PATH("missing")},
		{"-g",FILE_TEST_PATH("setgid-link"),FILE_TEST_PATH("regular"),FILE_TEST_PATH("missing")},
		{"-h",FILE_TEST_PATH("dangling-link"),FILE_TEST_PATH("regular"),FILE_TEST_PATH("missing")},
		{"-L",FILE_TEST_PATH("dangling-link"),FILE_TEST_PATH("regular"),FILE_TEST_PATH("missing")},
		{"-p",FILE_TEST_PATH("fifo-link"),FILE_TEST_PATH("regular"),FILE_TEST_PATH("missing")},
		{"-r",FILE_TEST_PATH("readable-link"),FILE_TEST_PATH("unreadable"),FILE_TEST_PATH("missing")},
		{"-s",FILE_TEST_PATH("regular-link"),FILE_TEST_PATH("empty"),FILE_TEST_PATH("missing")},
		{"-S",FILE_TEST_PATH("socket-link"),FILE_TEST_PATH("regular"),FILE_TEST_PATH("missing")},
		{"-t",NULL,NULL,"2147483647"},
		{"-u",FILE_TEST_PATH("setuid-link"),FILE_TEST_PATH("regular"),FILE_TEST_PATH("missing")},
		{"-w",FILE_TEST_PATH("writable-link"),FILE_TEST_PATH("readonly"),FILE_TEST_PATH("missing")},
		{"-x",FILE_TEST_PATH("executable-link"),FILE_TEST_PATH("noexec"),FILE_TEST_PATH("missing")},
	};
	int master=-1,slave=-1,regular_fd=-1,socket_fd=-1;
	struct sockaddr_un address={.sun_family=AF_UNIX};
	char path[128],tty_fd[16],file_fd[16];
	bool fixtures;
	if(!remove_file_test_fixtures()||mkdir(FILE_TEST_ROOT,0777)<0||
		chmod(FILE_TEST_ROOT,0777)<0){
		check(false,"file test fixture directory is created",NULL);
		return;
	}
	fixtures=create_file_test_file("regular","file\n",0644)&&
		create_file_test_file("empty",NULL,0644)&&
		mkdir(FILE_TEST_PATH("directory"),0755)==0&&
		create_file_test_file("setgid","x",S_ISGID|0644)&&
		create_file_test_file("setuid","x",S_ISUID|0644)&&
		create_file_test_file("readable","x",0444)&&
		create_file_test_file("unreadable","x",0000)&&
		create_file_test_file("writable","x",0666)&&
		create_file_test_file("readonly","x",0444)&&
		create_file_test_file("executable","x",0555)&&
		create_file_test_file("noexec","x",0644)&&
		mknod(FILE_TEST_PATH("block"),S_IFBLK|0600,makedev(1,3))==0&&
		mknod(FILE_TEST_PATH("fifo"),S_IFIFO|0600,0)==0&&
		create_file_test_file("effective-none","x",0000)&&
		create_file_test_file("uid-r-allow","x",0400)&&
		create_file_test_file("uid-r-real","x",0400)&&
		create_file_test_file("uid-w-allow","x",0200)&&
		create_file_test_file("uid-w-real","x",0200)&&
		create_file_test_file("uid-x-allow","x",0100)&&
		create_file_test_file("uid-x-real","x",0100)&&
		create_file_test_file("gid-r-allow","x",0040)&&
		create_file_test_file("gid-r-real","x",0040)&&
		create_file_test_file("gid-w-allow","x",0020)&&
		create_file_test_file("gid-w-real","x",0020)&&
		create_file_test_file("gid-x-allow","x",0010)&&
		create_file_test_file("gid-x-real","x",0010)&&
		chown(FILE_TEST_PATH("uid-r-allow"),1001,2000)==0&&
		chown(FILE_TEST_PATH("uid-r-real"),0,2000)==0&&
		chown(FILE_TEST_PATH("uid-w-allow"),1001,2000)==0&&
		chown(FILE_TEST_PATH("uid-w-real"),0,2000)==0&&
		chown(FILE_TEST_PATH("uid-x-allow"),1001,2000)==0&&
		chown(FILE_TEST_PATH("uid-x-real"),0,2000)==0&&
		chown(FILE_TEST_PATH("gid-r-allow"),2000,1001)==0&&
		chown(FILE_TEST_PATH("gid-r-real"),2000,0)==0&&
		chown(FILE_TEST_PATH("gid-w-allow"),2000,1001)==0&&
		chown(FILE_TEST_PATH("gid-w-real"),2000,0)==0&&
		chown(FILE_TEST_PATH("gid-x-allow"),2000,1001)==0&&
		chown(FILE_TEST_PATH("gid-x-real"),2000,0)==0&&
		chown(FILE_TEST_PATH("effective-none"),2000,2000)==0&&
		symlink(FILE_TEST_PATH("block"),FILE_TEST_PATH("block-link"))==0&&
		symlink(FILE_TEST_PATH("fifo"),FILE_TEST_PATH("fifo-link"))==0&&
		symlink("/dev/null",FILE_TEST_PATH("char-link"))==0&&
		symlink(FILE_TEST_PATH("directory"),FILE_TEST_PATH("directory-link"))==0&&
		symlink(FILE_TEST_PATH("regular"),FILE_TEST_PATH("regular-link"))==0&&
		symlink(FILE_TEST_PATH("missing"),FILE_TEST_PATH("dangling-link"))==0&&
		symlink(FILE_TEST_PATH("setgid"),FILE_TEST_PATH("setgid-link"))==0&&
		symlink(FILE_TEST_PATH("setuid"),FILE_TEST_PATH("setuid-link"))==0&&
		symlink(FILE_TEST_PATH("readable"),FILE_TEST_PATH("readable-link"))==0&&
		symlink(FILE_TEST_PATH("writable"),FILE_TEST_PATH("writable-link"))==0&&
		symlink(FILE_TEST_PATH("executable"),FILE_TEST_PATH("executable-link"))==0&&
		symlink(FILE_TEST_PATH("socket"),FILE_TEST_PATH("socket-link"))==0&&
		openpty(&master,&slave,NULL,NULL,NULL)==0;
	if(fixtures){
		strcpy(address.sun_path,FILE_TEST_PATH("socket"));
		socket_fd=socket(AF_UNIX,SOCK_STREAM,0);
		fixtures=socket_fd>=0&&bind(socket_fd,(struct sockaddr*)&address,sizeof(address))==0;
	}
	if(fixtures){
		regular_fd=open(FILE_TEST_PATH("regular"),O_RDONLY);
		fixtures=regular_fd>=0&&snprintf(tty_fd,sizeof(tty_fd),"%d",slave)>0&&
			snprintf(file_fd,sizeof(file_fd),"%d",regular_fd)>0;
	}
	check(fixtures,"file test fixtures are created",NULL);
	if(!fixtures)goto out;
	if(setgroups(0,NULL)<0||setresgid(65534,65534,0)<0){
		check(false,"file test drops privileges for access checks",NULL);
		goto out;
	}
	if(setresuid(65534,65534,0)<0){
		check(false,"file test drops privileges for access checks",NULL);
		goto out;
	}
	for(size_t index=0;index<SH_ARRAY_SIZE(tests);index++){
		const unary_test*test=&tests[index];
		const char*true_value=test->value;
		const char*false_value=test->false_value;
		if(!strcmp(test->operator,"-t")){
			true_value=tty_fd;
			false_value=file_fd;
		}
		snprintf(path,sizeof(path),"test %s accepts its matching file type",test->operator);
		expect_unary_test(path,test->operator,true_value,0);
		snprintf(path,sizeof(path),"test %s rejects a different file type",test->operator);
		expect_unary_test(path,test->operator,false_value,1);
		snprintf(path,sizeof(path),"test %s rejects a missing path or descriptor",test->operator);
		expect_unary_test(path,test->operator,test->missing_value,1);
	}
	expect_unary_test("test -f follows a symbolic link","-f",
		FILE_TEST_PATH("regular-link"),0);
	expect_unary_test("test -c follows a symbolic link","-c",
		FILE_TEST_PATH("char-link"),0);
	expect_unary_test("test -e follows a symbolic link","-e",
		FILE_TEST_PATH("regular-link"),0);
	if(setresuid(0,0,0)<0||setresgid(0,0,0)<0){
		check(false,"file test restores root for cleanup",NULL);
		goto out;
	}
	if(setresgid(0,1001,0)<0){
		check(false,"file test creates split UID and GID identities",NULL);
		goto out;
	}
	if(setresuid(0,1001,0)<0){
		check(false,"file test creates split UID and GID identities",NULL);
		goto out;
	}
	expect_unary_test("test -r uses the effective UID","-r",
		FILE_TEST_PATH("uid-r-allow"),0);
	expect_unary_test("test -r ignores the real UID","-r",
		FILE_TEST_PATH("uid-r-real"),1);
	expect_unary_test("test -w uses the effective UID","-w",
		FILE_TEST_PATH("uid-w-allow"),0);
	expect_unary_test("test -w ignores the real UID","-w",
		FILE_TEST_PATH("uid-w-real"),1);
	expect_unary_test("test -x uses the effective UID","-x",
		FILE_TEST_PATH("uid-x-allow"),0);
	expect_unary_test("test -x ignores the real UID","-x",
		FILE_TEST_PATH("uid-x-real"),1);
	expect_unary_test("test -r uses the effective GID","-r",
		FILE_TEST_PATH("gid-r-allow"),0);
	expect_unary_test("test -r ignores the real GID","-r",
		FILE_TEST_PATH("gid-r-real"),1);
	expect_unary_test("test -w uses the effective GID","-w",
		FILE_TEST_PATH("gid-w-allow"),0);
	expect_unary_test("test -w ignores the real GID","-w",
		FILE_TEST_PATH("gid-w-real"),1);
	expect_unary_test("test -x uses the effective GID","-x",
		FILE_TEST_PATH("gid-x-allow"),0);
	expect_unary_test("test -x ignores the real GID","-x",
		FILE_TEST_PATH("gid-x-real"),1);
	expect_unary_test("test -r rejects an inaccessible file","-r",
		FILE_TEST_PATH("effective-none"),1);
	expect_unary_test("test -w rejects an inaccessible file","-w",
		FILE_TEST_PATH("effective-none"),1);
	expect_unary_test("test -x rejects an inaccessible file","-x",
		FILE_TEST_PATH("effective-none"),1);
out:
	setresuid(0,0,0);
	setresgid(0,0,0);
	if(socket_fd>=0)close(socket_fd);
	if(master>=0)close(master);
	if(slave>=0)close(slave);
	if(regular_fd>=0)close(regular_fd);
	check(remove_file_test_fixtures(),"file test fixtures are cleaned",NULL);
}

/* An expression ends at its NUL, whatever lies behind it. */
static void arithmetic_end_test(void){
	static const char text[]="ktest_end\0= 5";
	long long value=0;
	char error[64];
	check(!sh_set_var("ktest_end","7",false)&&!sh_arith_eval(text,&value,error,sizeof(error))&&value==7,
		"arithmetic does not read past the end of an expression",NULL);
}

/* Doubles a word until there are far more than a directory full of names. */
#define MANY_WORDS(times) "a=w;for i in " times ";do a=\"$a $a\";done;"

/* What starting a program fails with when count more arguments have length characters each, the last one last. */
static int argument_error(unsigned count,size_t length,size_t last){
	enum{MOST=40};
	static char word[8192];
	char*argv[MOST+4]={"sh","-c","exit 0"};
	char*envp[]={"PATH=/bin",NULL};
	int status=0;
	pid_t pid;
	if(count>MOST||length>=sizeof(word)||last>=sizeof(word))return EINVAL;
	memset(word,'w',sizeof(word)-1);
	for(unsigned i=0;i<count;i++)argv[3+i]=word+sizeof(word)-1-(i+1==count?last:length);
	if(!(pid=fork())){
		execve("/bin/sh",argv,envp);
		_exit(errno);
	}
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return ECHILD;
	return WEXITSTATUS(status);
}

static void argument_count_tests(void){
	/* The first three, 32 of 4000 characters and the NULL leave 2739 of 128 KiB for the last. */
	check(argument_error(33,4000,2730)==0,"arguments may take 128 KiB with the pointers to them",NULL);
	check(argument_error(33,4000,2731)==E2BIG,"a byte more is too much, the last pointer counts as well",NULL);
	check(argument_error(1,0,4095)==0,"an argument may have 4095 characters",NULL);
	check(argument_error(1,0,4096)==E2BIG,"a longer one is too long, not a bad address",NULL);
	expect_script("a program takes a thousand arguments",
		MANY_WORDS("1 2 3 4 5 6 7 8 9 10")"/bin/sh -c 'echo $#' sh $a","1024\n",0);
	expect_error("a program on PATH that is given too many says so",
		MANY_WORDS("1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16")"cat $a",126,
		strerror(E2BIG),strerror(ENOENT));
	expect_error("a program that is not there is still not found",
		"no-such-program",127,strerror(ENOENT),"");
}

int main(int argc,char**argv){
	if(argc==3&&!strcmp(argv[1],"--check-pgrp")){
		if(getpgrp()!=strtol(argv[2],NULL,10))return 1;
		puts("GROUP_OK");return 0;
	}
	break_continue_tests();
	arithmetic_tests();
	arithmetic_end_test();
	glob_tests();
	brace_depth_test();
	parameter_trim_tests();
	test_builtin_tests();
	expect_login_shell();
	process_group_tests();
	multiple_wait_tests();
	failure_tests();
	repeated_stop_test();
	expect_script("a nested subshell waits for its own asynchronous child",
		"(printf nested & wait)","nested",0);
	expect_error("wait rejects unsupported options","wait -n",2,"expected PID","");
	expect_script("wait rejects a nonpositive PID","wait 0","",127);
	expect_script("wait rejects an invalid job id","wait %invalid","",127);
	expect_script("wait accepts a numeric job operand",
		"/bin/sh -c 'exit 7' & wait %1","",7);
	expect_script("wait reports an already consumed child as unavailable",
		"true & wait $!; wait $!","",127);
	expect_error("set does not enable monitor options","set -m",2,"only set --","");
	file_test_tests();
	file_test_tests();
	argument_count_tests();
	printf("sh selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
