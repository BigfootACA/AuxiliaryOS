/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../sh.h"

#define OUTPUT_SIZE 8192

typedef struct script_result{
	int status;
	char output[OUTPUT_SIZE];
}script_result;

static unsigned passed;
static unsigned failed;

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

static int run_script(const char*script,script_result*result){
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
		status=sh_eval(script);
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

static void process_group_tests(void){
	char command[256];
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
	expect_error("noninteractive fg requires job control",
		"fg",1,"no job control","");
	expect_error("noninteractive bg requires job control",
		"bg",1,"no job control","");
}

int main(int argc,char**argv){
	if(argc==3&&!strcmp(argv[1],"--check-pgrp")){
		if(getpgrp()!=strtol(argv[2],NULL,10))return 1;
		puts("GROUP_OK");return 0;
	}
	break_continue_tests();
	arithmetic_tests();
	expect_login_shell();
	process_group_tests();
	printf("sh selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
