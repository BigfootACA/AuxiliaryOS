/*
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * hostname: the host's name as uname tells it, and root's to set.
 */

#include"toolbox.h"

// the name in a file such as /etc/hostname: its first line that is neither blank nor a comment, trimmed
static char*name_in(char*text){
	for(char*line=text;line&&*line;){
		char*end=strchrnul(line,'\n'),*next=*end?end+1:NULL;
		*end=0;
		while(*line==' '||*line=='\t')line++;
		for(char*tail=line+strlen(line);tail>line&&isspace((unsigned char)tail[-1]);)*--tail=0;
		if(*line&&*line!='#')return line;
		line=next;
	}
	return NULL;
}

int hostname_main(int argc,char**argv){
	struct utsname uts;
	const char*file=NULL,*name=NULL;
	char*text=NULL,*dot;
	int option,part=0,status=0;
	optind=0;
	while((option=getopt(argc,argv,"dfsF:"))!=-1)switch(option){
		case 'd':case 'f':case 's':part=option;break;
		case 'F':file=optarg;break;
		default:return 1;
	}
	if(optind<argc)name=argv[optind++];
	if(optind<argc){error_msg("extra operand '%s'",argv[optind]);return 1;}
	if(file&&name){error_msg("a NAME and -F FILE are one too many");return 1;}
	if(file){
		if(!(text=read_all(file,NULL))){perror_msg(file);return 1;}
		if(!(name=name_in(text))){error_msg("%s: no name in it",file);free(text);return 1;}
	}
	if(name){
		if(!*name||strlen(name)>64||strpbrk(name," \t\n/")){
			error_msg("invalid host name '%s'",name);
			status=1;
		}else if(sethostname(name,strlen(name))<0){
			perror_msg(NULL);
			status=1;
		}
		free(text);
		return status;
	}
	if(uname(&uts)<0){perror_msg(NULL);return 1;}
	dot=strchr(uts.nodename,'.');
	// -d: what comes after the first dot; -s: what comes before it
	if(part=='d')return printf("%s\n",dot?dot+1:"")<0?1:0;
	if(part=='s'&&dot)*dot=0;
	return printf("%s\n",uts.nodename)<0?1:0;
}
