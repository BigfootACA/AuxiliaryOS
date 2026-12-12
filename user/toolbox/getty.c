/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<limits.h>
#include<sys/prctl.h>

typedef struct getty_options{
	bool no_prompt;
	bool wait_cr;
	bool no_issue;
	bool flow_control;
	bool local_line;
	bool login_chosen;
	const char*issue;
	const char*login;
}getty_options;

static bool baud_rate(const char*text,tcflag_t*value){
	static const struct baud_value{const char*name;tcflag_t value;}rates[]={
		{"0",B0},{"50",B50},{"75",B75},{"110",B110},{"134",B134},
		{"150",B150},{"200",B200},{"300",B300},{"600",B600},
		{"1200",B1200},{"1800",B1800},{"2400",B2400},{"4800",B4800},
		{"9600",B9600},{"19200",B19200},{"38400",B38400},
		{"57600",B57600},{"115200",B115200},{"230400",B230400},
		{"460800",B460800},{"500000",B500000},{"576000",B576000},
		{"921600",B921600},{"1000000",B1000000},{"1152000",B1152000},
		{"1500000",B1500000},{"2000000",B2000000},{"2500000",B2500000},
		{"3000000",B3000000},{"3500000",B3500000},{"4000000",B4000000},
	};
	for(size_t at=0;at<ARRAY_SIZE(rates);at++)if(!strcmp(text,rates[at].name)){
		*value=rates[at].value;return true;
	}
	return false;
}

static bool first_baud_rate(const char*list,tcflag_t*out){
	const char*p=list;
	char text[32];
	size_t length;
	bool first=true;
	if(!p||!*p)return false;
	while(*p){
		const char*start=p;
		tcflag_t value;
		while(isdigit((unsigned char)*p))p++;
		length=(size_t)(p-start);
		if(!length||length>=sizeof(text))return false;
		memcpy(text,start,length);text[length]=0;
		if(!baud_rate(text,&value))return false;
		if(first){*out=value;first=false;}
		if(!*p)return true;
		if(*p++!=','||!*p)return false;
	}
	return false;
}

static int open_tty(const char*name){
	char path[2048];
	int fd;
	if(!strcmp(name,"-"))return 0;
	if(strchr(name,'/'))strlcpy(path,name,sizeof(path));
	else if(snprintf(path,sizeof(path),"/dev/%s",name)>=(ssize_t)sizeof(path)){
		errno=ENAMETOOLONG;return -1;
	}
	fd=open(path,O_RDWR|O_NOCTTY);
	if(fd<0)return -1;
	return fd;
}

static int setup_tty(int fd,tcflag_t baud,const getty_options*options){
	struct termios termios;
	if(setsid()<0&&(errno!=EPERM||getsid(0)!=getpid()))return -1;
	if(ioctl(fd,TIOCSCTTY,(uintn_t)0)<0)return -1;
	if(dup2(fd,0)<0||dup2(fd,1)<0||dup2(fd,2)<0)return -1;
	if(fd>2)close(fd);
	if(tcgetattr(0,&termios)<0)return -1;
	termios.c_iflag|=ICRNL|IXON;
	termios.c_oflag|=OPOST|ONLCR;
	termios.c_cflag&=~(CSIZE|CBAUD|CLOCAL|CRTSCTS);
	termios.c_cflag|=CS8|CREAD|baud;
	if(options->local_line)termios.c_cflag|=CLOCAL;
	if(options->flow_control)termios.c_cflag|=CRTSCTS;
	termios.c_lflag|=ISIG|ICANON|ECHO|ECHOE|ECHOK|IEXTEN;
	termios.c_cc[VINTR]=3;
	termios.c_cc[VQUIT]=28;
	termios.c_cc[VERASE]=127;
	termios.c_cc[VKILL]=21;
	termios.c_cc[VEOF]=4;
	termios.c_cc[VSUSP]=26;
	return tcsetattr(0,TCSAFLUSH,&termios);
}

static int issue_append(
	char**output,size_t*used,size_t*capacity,const char*text,size_t length
){
	char*next;
	size_t wanted,new_capacity;
	if(length>SIZE_MAX-*used-1){errno=ENOMEM;return -1;}
	wanted=*used+length+1;
	if(wanted>*capacity){
		new_capacity=*capacity?:128;
		while(new_capacity<wanted){
			if(new_capacity>SIZE_MAX/2){new_capacity=wanted;break;}
			new_capacity*=2;
		}
		if(!(next=realloc(*output,new_capacity)))return -1;
		*output=next,*capacity=new_capacity;
	}
	memcpy(*output+*used,text,length);
	*used+=length;
	(*output)[*used]=0;
	return 0;
}

static int issue_text(const char*text,const char*tty,const struct utsname*u){
	char*output=NULL,literal;
	size_t used=0,capacity=0,length;
	const char*part;
	while(*text){
		if(*text!='\\'||!text[1]){
			part=text++,length=1;
			goto append;
		}
		text+=2;
		switch(text[-1]){
			case 's':part=u->sysname;break;
			case 'n':part=u->nodename;break;
			case 'r':part=u->release;break;
			case 'v':part=u->version;break;
			case 'm':part=u->machine;break;
			case 'l':part=tty;break;
			case '\\':part="\\";break;
			default:literal=text[-1],part=&literal;length=1;goto append;
		}
		length=strlen(part);
		append:
		if(issue_append(&output,&used,&capacity,part,length)<0){
			free(output);
			return -1;
		}
	}
	if(used&&full_write(1,output,used)<0){free(output);return -1;}
	free(output);
	return 0;
}

static void show_issue(const char*path,const char*tty,const struct utsname*u){
	char*text;
	size_t len;
	text=read_all(path,&len);
	if(!text)return;
	(void)len;
	(void)issue_text(text,tty,u);
	free(text);
}

static int read_login_name(char*name,size_t size){
	ssize_t got;
	char*start,*end;
	do got=read(0,name,size-1);while(got<0&&errno==EINTR);
	if(got<0)return -1;
	if(got==0){errno=EIO;return -1;}
	name[got]=0;
	start=name;
	while(*start&&isspace((unsigned char)*start))start++;
	end=start+strlen(start);
	while(end>start&&isspace((unsigned char)end[-1]))end--;
	*end=0;
	if(start!=name)memmove(name,start,(size_t)(end-start)+1);
	if(!*name){errno=EINVAL;return -1;}
	for(start=name;*start;start++)if(!isprint((unsigned char)*start)||isspace((unsigned char)*start)){
		errno=EINVAL;return -1;
	}
	return 0;
}

static int prompt_login_name(const char*prompt,char*name,size_t size){
	int r;
	for(;;){
		if(prompt)full_write(1,prompt,strlen(prompt));
		r=read_login_name(name,size);
		if(r==0)return 0;
		if(errno!=EINVAL)return r;
	}
}

static int parse_getty(
	int argc,char**argv,getty_options*options,char**operands,size_t*operand_count
){
	bool parsing=true;
	options->issue="/etc/issue";
	options->login="/bin/login";
	for(int i=1;i<argc;i++){
		char*arg=argv[i];
		if(parsing&&option_end(arg)){parsing=false;continue;}
		if(!parsing||arg[0]!='-'||!arg[1]){
			operands[(*operand_count)++]=arg;continue;
		}
		for(int at=1;arg[at];at++){
			const char*value;
			if(arg[at]=='n'){options->no_prompt=true;continue;}
			if(arg[at]=='w'){options->wait_cr=true;continue;}
			if(arg[at]=='i'){options->no_issue=true;continue;}
			if(arg[at]=='L'){options->local_line=true;continue;}
			if(arg[at]=='h'){options->flow_control=true;continue;}
			if(arg[at]!='f'&&arg[at]!='l'){
				error_msg("invalid option -- '%c'",arg[at]);return -1;
			}
			if(arg[at+1])value=arg+at+1;
			else if(++i<argc)value=argv[i];
			else{
				error_msg("option requires an argument -- '%c'",arg[at]);return -1;
			}
			if(arg[at]=='f')options->issue=value;
			else options->login=value,options->login_chosen=true;
			break;
		}
	}
	return 0;
}

int getty_main(int argc,char**argv){
	getty_options options={0};
	struct utsname uts;
	char name[128],term_env[160];
	char prompt[256];
	char**operands;
	char*login_argv[3];
	char*envp[]={"PATH=/bin:/sbin","HOME=/",term_env,NULL};
	const char*term="linux";
	size_t operand_count=0;
	tcflag_t baud;
	int fd;
	if(!(operands=calloc((size_t)argc+1,sizeof(*operands)))){
		perror_msg(NULL);return 1;
	}
	if(parse_getty(argc,argv,&options,operands,&operand_count)<0){free(operands);return 1;}
	if(operand_count<2||operand_count>3){
		error_msg("usage: getty [OPTIONS] BAUD_RATE TTY [TERM]");free(operands);return 1;
	}
	if(!first_baud_rate(operands[0],&baud)){
		error_msg("invalid baud rate '%s'",operands[0]);free(operands);return 1;
	}
	if(operand_count>2)term=operands[2];
	fd=open_tty(operands[1]);
	if(fd<0){perror_msg(operands[1]);free(operands);return 1;}
	if(setup_tty(fd,baud,&options)<0){perror_msg(operands[1]);free(operands);return 1;}
	if(uname(&uts)<0)memset(&uts,0,sizeof(uts));
	if(options.wait_cr){
		char discard[16];
		if(read(0,discard,sizeof(discard))<=0)return 1;
	}
	if(!options.no_issue)show_issue(options.issue,operands[1],&uts);
	if(options.no_prompt)name[0]=0;
	else{
		snprintf(
			prompt,sizeof(prompt),"%s login: ",
			uts.nodename[0]?uts.nodename:"localhost"
		);
		if(prompt_login_name(prompt,name,sizeof(name))<0)return 1;
	}
	snprintf(term_env,sizeof(term_env),"TERM=%s",term);
	login_argv[0]=(char*)base_name(options.login);
	login_argv[1]=name[0]?name:NULL;
	login_argv[2]=NULL;
	free(operands);
	/*
	 * The stock login runs in this process, so getty's admin grant is still
	 * unused while the account is checked and only root's login turns it into
	 * admin. A grant cannot cross exec, so a login program chosen with -l
	 * starts without it.
	 */
	if(!options.login_chosen){
		environ=envp;
		return login_main(login_argv[1]?2:1,login_argv);
	}
	execve(options.login,login_argv,envp);
	{
		int status=errno==ENOENT?127:126;
		perror_msg(options.login);
		return status;
	}
}

typedef struct passwd_entry{
	char*name;
	char*password;
	char*home;
	char*shell;
	unsigned uid,gid;
}passwd_entry;

static bool find_user(char*file,const char*name,passwd_entry*out){
	char*line=file;
	while(line&&*line){
		char*next=strchr(line,'\n');
		char*field[7];
		int i;
		if(next)*next++=0;
		field[0]=line;
		for(i=1;i<7;i++){
			char*colon=strchr(field[i-1],':');
			if(!colon)break;
			*colon=0;field[i]=colon+1;
		}
		if(i==7&&!strcmp(field[0],name)){
			char*end;
			unsigned long uid,gid;
			/* An id that does not fit, or is -1, names no account: setres[gu]id would keep or wrap it */
			uid=strtoul(field[2],&end,10);
			if(!*field[2]||*end||uid>=UINT32_MAX)return false;
			gid=strtoul(field[3],&end,10);
			if(!*field[3]||*end||gid>=UINT32_MAX)return false;
			out->name=field[0];out->password=field[1];out->uid=(unsigned)uid;out->gid=(unsigned)gid;out->home=field[5];out->shell=field[6];
			return true;
		}
		line=next;
	}
	return false;
}

static void show_motd(void){
	char*text;
	size_t len;
	text=read_all("/etc/motd",&len);
	if(!text)return;
	full_write(1,text,len);
	free(text);
}

static bool login_managed_environment(const char*entry){
	static const char*const names[]={"HOME","LOGNAME","PATH","SHELL","TERM","USER"};
	for(size_t at=0;at<ARRAY_SIZE(names);at++){
		size_t length=strlen(names[at]);
		if(!strncmp(entry,names[at],length)&&entry[length]=='=')return true;
	}
	return false;
}

static char**login_environment(char**managed,bool preserve){
	size_t inherited=0,count=0;
	char**result;
	if(preserve)while(environ&&environ[inherited])inherited++;
	if(!(result=calloc(inherited+7,sizeof(*result))))return NULL;
	if(preserve)for(size_t at=0;at<inherited;at++)
		if(!login_managed_environment(environ[at]))result[count++]=environ[at];
	for(size_t at=0;at<6;at++)result[count++]=managed[at];
	return result;
}

int login_main(int argc,char**argv){
	char username[128],term_env[160],user_env[160],logname_env[160];
	char home_env[512],shell_env[512];
	char*file;
	size_t len;
	passwd_entry user={0};
	const char*term=env_get(environ,"TERM")?:"linux";
	char*managed[]={"PATH=/bin:/sbin",home_env,term_env,user_env,logname_env,shell_env};
	char**envp;
	char*shell_argv[]={"-sh",NULL};
	const char*requested=NULL;
	bool parsing=true,preserve=false;
	for(int i=1;i<argc;i++){
		if(parsing&&option_end(argv[i])){parsing=false;continue;}
		if(parsing&&!strcmp(argv[i],"-p")){preserve=true;continue;}
		if(parsing&&argv[i][0]=='-'&&argv[i][1]){
			error_msg("invalid option '%s'",argv[i]);return 1;
		}
		if(requested){error_msg("too many arguments");return 1;}
		requested=argv[i];
	}
	if(requested){strlcpy(username,requested,sizeof(username));}
	else{
		if(prompt_login_name("login: ",username,sizeof(username))<0)return 1;
	}
	file=read_all("/etc/passwd",&len);
	if(!file){perror_msg("/etc/passwd");return 1;}
	(void)len;
	if(!find_user(file,username,&user)||*user.password){
		put("Login incorrect\n");free(file);sleep(1);return 1;
	}
	if(!*user.home)user.home="/";
	if(!*user.shell)user.shell="/bin/sh";
	snprintf(home_env,sizeof(home_env),"HOME=%s",user.home);
	snprintf(term_env,sizeof(term_env),"TERM=%s",term);
	snprintf(user_env,sizeof(user_env),"USER=%s",user.name);
	snprintf(logname_env,sizeof(logname_env),"LOGNAME=%s",user.name);
	snprintf(shell_env,sizeof(shell_env),"SHELL=%s",user.shell);
	if(!(envp=login_environment(managed,preserve))){
		perror_msg(NULL);free(file);return 1;
	}
	if(chdir(user.home)<0)chdir("/");
	show_motd();
	/* getty's admin grant was unused for the check above: only root's account turns it into admin, anyone else drops it first */
	if(aux_login_session(user.uid,user.gid)<0){
		perror_msg("login");free(envp);free(file);return 1;
	}
	execve(user.shell,shell_argv,envp);
	{
		int status=errno==ENOENT?127:126;
		perror_msg(user.shell);
		free(envp);
		free(file);
		return status;
	}
}
