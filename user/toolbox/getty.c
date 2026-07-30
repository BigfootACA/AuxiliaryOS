/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"

typedef struct getty_options{
	bool no_prompt;
	bool wait_cr;
	bool no_issue;
	const char*issue;
	const char*login;
}getty_options;

static bool valid_baud_list(const char*list){
	const char*p=list;
	if(!p||!*p)return false;
	while(*p){
		if(!isdigit((unsigned char)*p))return false;
		while(isdigit((unsigned char)*p))p++;
		if(!*p)return true;
		if(*p++!=','||!*p)return false;
	}
	return true;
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

static int setup_tty(int fd){
	struct termios termios;
	if(setsid()<0&&(errno!=EPERM||getsid(0)!=getpid()))return -1;
	if(ioctl(fd,TIOCSCTTY,(uintn_t)0)<0)return -1;
	if(dup2(fd,0)<0||dup2(fd,1)<0||dup2(fd,2)<0)return -1;
	if(fd>2)close(fd);
	if(tcgetattr(0,&termios)<0)return -1;
	termios.c_iflag|=ICRNL|IXON;
	termios.c_oflag|=OPOST|ONLCR;
	termios.c_cflag|=CS8|CREAD|CLOCAL;
	termios.c_lflag|=ISIG|ICANON|ECHO|ECHOE|ECHOK|IEXTEN;
	termios.c_cc[VINTR]=3;
	termios.c_cc[VQUIT]=28;
	termios.c_cc[VERASE]=127;
	termios.c_cc[VKILL]=21;
	termios.c_cc[VEOF]=4;
	termios.c_cc[VSUSP]=26;
	return tcsetattr(0,TCSAFLUSH,&termios);
}

static void issue_text(const char*text,const char*tty,const struct utsname*u){
	while(*text){
		if(*text!='\\'||!text[1]){putchar(*text++);continue;}
		text+=2;
		switch(text[-1]){
			case 's':put(u->sysname);break;
			case 'n':put(u->nodename);break;
			case 'r':put(u->release);break;
			case 'v':put(u->version);break;
			case 'm':put(u->machine);break;
			case 'l':put(tty);break;
			case '\\':put("\\");break;
			default:putchar(text[-1]);break;
		}
	}
}

static void show_issue(const char*path,const char*tty,const struct utsname*u){
	char*text;
	size_t len;
	text=read_all(path,&len);
	if(!text)return;
	(void)len;
	issue_text(text,tty,u);
	free(text);
}

static int read_login_name(char*name,size_t size){
	ssize_t got;
	char*start,*end;
	do got=read(0,name,size-1);while(got<0&&errno==EINTR);
	if(got<=0)return -1;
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

static int parse_getty(int argc,char**argv,int*index,getty_options*options){
	int i=1;
	options->issue="/etc/issue";
	options->login="/bin/login";
	while(i<argc&&argv[i][0]=='-'&&argv[i][1]){
		if(option_end(argv[i])){i++;break;}
		if(!strcmp(argv[i],"-n")){options->no_prompt=true;i++;continue;}
		if(!strcmp(argv[i],"-w")){options->wait_cr=true;i++;continue;}
		if(!strcmp(argv[i],"-i")){options->no_issue=true;i++;continue;}
		if(!strcmp(argv[i],"-L")||!strcmp(argv[i],"-h")){i++;continue;}
		if((!strcmp(argv[i],"-f")||!strcmp(argv[i],"-l"))&&i+1<argc){
			if(argv[i][1]=='f')options->issue=argv[i+1];
			else options->login=argv[i+1];
			i+=2;continue;
		}
		error_msg("invalid option -- '%s'",argv[i]);return -1;
	}
	*index=i;
	return 0;
}

int getty_main(int argc,char**argv){
	getty_options options={0};
	struct utsname uts;
	char name[128],term_env[160];
	char*login_argv[3];
	char*envp[]={"PATH=/bin:/sbin","HOME=/",term_env,NULL};
	const char*term="linux";
	int i,fd;
	if(parse_getty(argc,argv,&i,&options)<0)return 1;
	if(argc-i<2||argc-i>3){error_msg("usage: getty [OPTIONS] BAUD_RATE TTY [TERM]");return 1;}
	if(!valid_baud_list(argv[i])){error_msg("invalid baud rate '%s'",argv[i]);return 1;}
	i++;
	if(i+1<argc)term=argv[i+1];
	fd=open_tty(argv[i]);
	if(fd<0){perror_msg(argv[i]);return 1;}
	if(setup_tty(fd)<0){perror_msg(argv[i]);return 1;}
	if(uname(&uts)<0)memset(&uts,0,sizeof(uts));
	if(options.wait_cr){
		char discard[16];
		if(read(0,discard,sizeof(discard))<=0)return 1;
	}
	if(!options.no_issue)show_issue(options.issue,argv[i],&uts);
	if(options.no_prompt)name[0]=0;
	else{
		printf("%s login: ",uts.nodename[0]?uts.nodename:"localhost");
		if(read_login_name(name,sizeof(name))<0)return 1;
	}
	snprintf(term_env,sizeof(term_env),"TERM=%s",term);
	login_argv[0]=(char*)base_name(options.login);
	login_argv[1]=name[0]?name:NULL;
	login_argv[2]=NULL;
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
			out->name=field[0];out->password=field[1];out->home=field[5];out->shell=field[6];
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

int login_main(int argc,char**argv){
	char username[128],term_env[160],user_env[160],logname_env[160];
	char home_env[512],shell_env[512];
	char*file;
	size_t len;
	passwd_entry user={0};
	const char*term=env_get(environ,"TERM")?:"linux";
	char*envp[]={"PATH=/bin:/sbin",home_env,term_env,user_env,logname_env,shell_env,NULL};
	char*shell_argv[]={"-sh",NULL};
	int i=1;
	if(i<argc&&!strcmp(argv[i],"-p"))i++;
	if(i<argc){strlcpy(username,argv[i],sizeof(username));}
	else{
		put("login: ");
		if(read_login_name(username,sizeof(username))<0)return 1;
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
	if(chdir(user.home)<0)chdir("/");
	show_motd();
	execve(user.shell,shell_argv,envp);
	{
		int status=errno==ENOENT?127:126;
		perror_msg(user.shell);
		free(file);
		return status;
	}
}
