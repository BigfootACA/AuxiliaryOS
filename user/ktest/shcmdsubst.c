/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * POSIX command substitution: the table below is the contract, not the
 * implementation, so every row is ordinary shell parsed by /bin/sh.
 */
#include<tests/wait.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdio.h>
#include<string.h>
#include<errno.h>
#include<poll.h>
#include<signal.h>
#include<unistd.h>
#include<sys/wait.h>

extern void ktest_check(bool ok,const char*what);
#define check ktest_check
#define OUTPUT_SIZE 65536

static int run_script(
	const char*script,char*output,size_t size,bool*truncated,size_t*length
){
	char*argv[]={(char*)"/bin/sh",(char*)"-c",(char*)script,
		(char*)"ktest-sh-cmdsubst",NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	char sink[256];
	size_t used=0,room,take;
	bool failed=false;
	int pipefd[2],status=0;
	pid_t pid,n;
	ssize_t got;
	*truncated=false;
	*length=0;
	if(pipe(pipefd)<0)return -1;
	if(!(pid=fork())){
		close(pipefd[0]);
		if(dup2(pipefd[1],1)<0)_exit(127);
		close(pipefd[1]);
		execve(argv[0],argv,envp);
		_exit(127);
	}
	close(pipefd[1]);
	if(pid<0){
		close(pipefd[0]);
		return -1;
	}
	test_wait_while(true){
		struct pollfd ready={.fd=pipefd[0],.events=POLLIN};
		int ready_count=test_wait_poll(&ready,1,-1);
		if(ready_count<0&&errno==EINTR)continue;
		if(ready_count<=0){
			failed=true;
			break;
		}
		room=used+1<size?size-used-1:0;
		got=read(pipefd[0],room?output+used:sink,room?room:sizeof(sink));
		if(got<0&&errno==EINTR)continue;
		if(got<0){
			failed=true;
			break;
		}
		if(!got)break;
		if(!room){
			*truncated=true;
			continue;
		}
		take=(size_t)got<room?(size_t)got:room;
		used+=take;
		if(take<(size_t)got)*truncated=true;
	}
	output[used]=0;
	*length=used;
	close(pipefd[0]);
	if(failed)kill(pid,SIGKILL);
	do n=waitpid(pid,&status,0);while(n<0&&errno==EINTR);
	if(failed||n!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static void run_case(const char*name,const char*script,
	const char*expected,int expected_status
){
	static char output[OUTPUT_SIZE];
	size_t length;
	bool truncated;
	int status=run_script(
		script,output,sizeof(output),&truncated,&length
	);
	bool ok=status==expected_status&&!truncated&&
		length==strlen(expected)&&!strcmp(output,expected);
	check(ok,name);
	if(!ok)printf(
		"    script: %s\n    status: %d (expected %d) truncated: %d\n"
		"    output: <%s>\n    expected: <%s>\n",
		script,status,expected_status,truncated,output,expected
	);
}

void test_shell_cmdsubst(void){
	static const struct{
		const char*name;
		const char*script;
		const char*expected;
		int status;
	}cases[]={
		{"command substitution replaces a word",
		 "echo x $(echo y)\n","x y\n",0},
		{"command substitution expands inside double quotes",
		 "echo \"q $(echo w)\"\n","q w\n",0},
		{"command substitutions nest",
		 "echo $(echo $(echo z))\n","z\n",0},
		{"nested substitutions keep inner double quotes",
		 "echo \"$(echo \"$(echo nested)\")\"\n","nested\n",0},
		{"command substitution removes trailing newlines",
		 "printf '<%s>\\n' \"$(printf 'a\\n\\n\\n')\"\n","<a>\n",0},
		{"unquoted substitution fields split on IFS",
		 "set -- $(printf 'a b\\nc\\n'); echo $#\n","3\n",0},
		{"quoted substitution does not field split",
		 "set -- \"$(printf 'a b\\nc\\n')\"; echo $#\n","1\n",0},
		{"custom IFS splits unquoted substitution",
		 "IFS=:; set -- $(printf 'a:b::c'); echo $#; "
		 "printf '<%s>\\n' \"$@\"\n","4\n<a>\n<b>\n<>\n<c>\n",0},
		{"custom IFS keeps leading and drops trailing empty field",
		 "IFS=:; set -- $(printf ':a:'); printf '<%s>\\n' \"$@\"\n",
		 "<>\n<a>\n",0},
		{"custom IFS keeps empty fields before adjacent delimiters",
		 "IFS=:; set -- $(printf 'a::'); printf '<%s>\\n' \"$@\"\n",
		 "<a>\n<>\n",0},
		{"IFS whitespace around a delimiter is one separator",
		 "IFS=' :'; set -- $(printf ' : a : :b: '); echo $#; "
		 "printf '<%s>\\n' \"$@\"\n","4\n<>\n<a>\n<>\n<b>\n",0},
		{"IFS ignores whitespace not named in IFS",
		 "IFS=:; set -- $(printf ' \\ta: b'); echo $#; "
		 "printf '<%s>\\n' \"$@\"\n","2\n< \ta>\n< b>\n",0},
		{"IFS excludes newline when only space is named",
		 "IFS=' '; set -- $(printf 'a\\nb c'); echo $#; "
		 "printf '<%s>\\n' \"$@\"\n","2\n<a\nb>\n<c>\n",0},
		{"empty IFS disables field splitting",
		 "IFS=; set -- $(printf 'a b'); echo $#\n","1\n",0},
		{"unset IFS uses the default IFS",
		 "unset IFS; set -- $(printf ' a  b '); echo $#\n","2\n",0},
		{"literal and substituted text split as one word",
		 "set -- a$(printf ' b')c; printf '<%s>\\n' \"$@\"\n",
		 "<a>\n<bc>\n",0},
		{"bare assignment takes the substitution status",
		 "x=$(false)\n","",1},
		{"last substitution supplies the assignment status",
		 "x=$(exit 7) y=$(true)\n","",0},
		{"assignment status is the last substitution status",
		 "x=$(true) y=$(exit 7)\n","",7},
		{"redirected assignment keeps the last substitution status",
		 "x=$(exit 7) >/run/ktest-sh-cmdsubst-status; r=$?; "
		 "rm -f /run/ktest-sh-cmdsubst-status; echo $r\n","7\n",0},
		{"redirection failure outranks assignment status",
		 "x=$(exit 7) >/nonexistent/ktest-sh\n","",1},
		{"substitutions cannot change parent variables",
		 "x=outer; y=$(x=inner; echo $x); echo \"$x:$y\"\n",
		 "outer:inner\n",0},
		{"substitutions cannot change the parent directory",
		 "before=$(pwd); x=$(cd /run; pwd); "
		 "[ \"$x\" = /run ] && [ \"$(pwd)\" = \"$before\" ]; echo $?\n",
		 "0\n",0},
		{"backquotes substitute and remove escaped characters",
		 "echo `echo b` \"`printf 'a\\nb\\n'`\"\n","b a\nb\n",0},
		{"backquotes remove a backslash before a dollar",
		 "echo `printf '%s' '\\$HOME'`\n","$HOME\n",0},
		{"backquotes nest through escaped backquotes",
		 "echo `echo \\`echo nested\\``\n","nested\n",0},
		{"a substitution that dies by signal reports its status",
		 "x=$(exec /bin/sh -c 'kill -TERM $$'); echo $?\n","143\n",0},
		{"a substitution that closes stdout early keeps its output",
		 "x=$(printf abc; exec 1>&-; exit 5); "
		 "printf '<%s>:%s\\n' \"$x\" \"$?\"\n","<abc>:5\n",0},
		{"a substitution drains more than a pipe holds",
		 "x=$(seq 1 10000); set -- $x; echo $#\n","10000\n",0},
		{"a substitution preserves large output exactly",
		 "x=$(seq 1 10000); echo \"$x\" | cksum\n",
		 "1588019829 48894\n",0},
		{"for lists field split substitutions",
		 "for x in $(echo a b); do echo $x; done\n","a\nb\n",0},
		{"case words substitute",
		 "case $(echo b) in a) echo A;; b) echo B;; esac\n","B\n",0},
		{"case is a valid function body compound",
		 "f(){ case x in x) echo ok;; esac; }; f\n","ok\n",0},
		{"case is valid inside a group",
		 "{ case x in (x) echo group;; esac; }\n","group\n",0},
		{"case accepts multiple patterns and wildcard",
		 "case x in y|z) echo no;; x) echo multi;; esac\n","multi\n",0},
		{"case accepts several patterns without a leading parenthesis",
		 "case b in a|c|d) echo no;; b|z) echo yes;; esac\n","yes\n",0},
		{"case accepts several patterns with a leading parenthesis",
		 "case b in (a|c|d) echo no;; (b|z) echo yes;; esac\n","yes\n",0},
		{"case without a match succeeds",
		 "case z in x) echo x;; esac; echo $?\n","0\n",0},
		{"case allows a final item without a separator",
		 "case x in x) echo body\nesac\n","body\n",0},
		{"case rejects a missing separator before another item",
		 "case x in x) echo one y) echo two esac\n","",2},
		{"redirection words substitute",
		 "printf data >/run/$(echo ktest-sh-cmdsubst); r=$?; "
		 "cat /run/ktest-sh-cmdsubst; c=$?; "
		 "rm -f /run/ktest-sh-cmdsubst; [ $r -eq 0 ] && [ $c -eq 0 ]\n",
		 "data",0},
		{"unquoted here-document substitutes",
		 "cat <<EOF\n$(echo hi)\nEOF\n","hi\n",0},
		{"quoted here-document is literal",
		 "cat <<'EOF'\n$(echo no)\nEOF\n","$(echo no)\n",0},
		{"plain here-document body",
		 "cat <<EOF\nplain\nEOF\n","plain\n",0},
		{"here-document expands parameters",
		 "x=value; cat <<EOF\n$x\nEOF\n","value\n",0},
		{"tab-stripping here-document removes body tabs",
		 "cat <<-EOF\n\tone\n\tEOF\n","one\n",0},
		{"empty here-document body",
		 "cat <<EOF\nEOF\n","",0},
		{"double-quoted here-document delimiter is literal",
		 "cat <<\"EOF\"\n$(echo no)\nEOF\n","$(echo no)\n",0},
		{"backslash-quoted here-document delimiter is literal",
		 "cat <<\\EOF\n$(echo no)\nEOF\n","$(echo no)\n",0},
		{"escaped quote in a here-document delimiter is removed",
		 "cat <<\"E\\\"OF\"\nliteral\nE\"OF\n","literal\n",0},
		{"a here-document body substitutes multiple lines",
		 "cat <<EOF\n$(printf 'a\\nb')\nEOF\n","a\nb\n",0},
		{"multiple here-documents bind in order",
		 "cat <<A <<B\nfirst\nA\nsecond\nB\n","second\n",0},
		{"here-document keeps an explicit descriptor",
		 "cat 3<<EOF <&3\nfd3\nEOF\n","fd3\n",0},
		{"a failed command restores a here-document descriptor",
		 "echo x 3<<EOF >/nonexistent/ktest-sh-cmdsubst-fail\n"
		 "body\nEOF\ncat <&3\n","",1},
		{"unterminated here-document is a syntax error",
		 "cat <<EOF\nbody\n","",2},
	};
	size_t i;
	for(i=0;i<sizeof(cases)/sizeof(*cases);i++)run_case(
		cases[i].name,cases[i].script,cases[i].expected,cases[i].status
	);
	unlink("/run/ktest-sh-cmdsubst");
	unlink("/run/ktest-sh-cmdsubst-status");
}
