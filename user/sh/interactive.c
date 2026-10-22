/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Raw terminal line editor with common Bash key bindings. */
#include"sh.h"
#include<time.h>
#include<sys/utsname.h>

#define SH_HISTORY_MAX 64
#define SH_LINE_MAX 4096
#define SH_NO_CHANGE ((size_t)-1)

static char*history[SH_HISTORY_MAX];
static size_t history_count;

static void move_cursor(size_t from,size_t to){
	char escape[32];
	if(from==to)return;
	snprintf(
		escape,sizeof(escape),"\033[%zu%c",
		from>to?from-to:to-from,from>to?'D':'C'
	);
	write(1,escape,strlen(escape));
}

void sh_redraw_line(
	const char*prompt,const char*buf,size_t length,size_t position
){
	write(1,"\r\033[2K",5);
	write(1,prompt,strlen(prompt));
	write(1,buf,length);
	move_cursor(length,position);
}

static void update_line(
	const char*buf,size_t old_length,size_t old_position,
	size_t length,size_t position,size_t changed
){
	if(changed==SH_NO_CHANGE){
		move_cursor(old_position,position);
		return;
	}
	move_cursor(old_position,changed);
	if(length>changed)write(1,buf+changed,length-changed);
	if(length<old_length)write(1,"\033[K",3);
	move_cursor(length,position);
}

static void use_history(
	char*buf,size_t*length,size_t*position,size_t history_position
){
	if(history_position==history_count)buf[0]=0;
	else strlcpy(buf,history[history_position],SH_LINE_MAX);
	*length=strlen(buf);
	*position=*length;
}

static void erase_before(char*buf,size_t*length,size_t*position){
	if(!*position)return;
	memmove(
		buf+*position-1,buf+*position,
		*length-*position+1
	);
	(*position)--;
	(*length)--;
}

static void erase_word(char*buf,size_t*length,size_t*position){
	while(*position&&(buf[*position-1]==' '||buf[*position-1]=='\t'))
		erase_before(buf,length,position);
	while(*position&&buf[*position-1]!=' '&&buf[*position-1]!='\t')
		erase_before(buf,length,position);
}

static void move_word_left(const char*buf,size_t*position){
	while(*position&&(buf[*position-1]==' '||buf[*position-1]=='\t'))
		(*position)--;
	while(*position&&buf[*position-1]!=' '&&buf[*position-1]!='\t')
		(*position)--;
}

static void move_word_right(const char*buf,size_t length,size_t*position){
	while(*position<length&&(buf[*position]==' '||buf[*position]=='\t'))
		(*position)++;
	while(*position<length&&buf[*position]!=' '&&buf[*position]!='\t')
		(*position)++;
}

static void erase_word_forward(
	char*buf,size_t*length,size_t position
){
	size_t end=position;
	while(end<*length&&(buf[end]==' '||buf[end]=='\t'))end++;
	while(end<*length&&buf[end]!=' '&&buf[end]!='\t')end++;
	memmove(buf+position,buf+end,*length-end+1);
	*length-=end-position;
}

static void transpose_chars(
	char*buf,size_t length,size_t position,size_t*changed
){
	size_t at;
	if(length<2||!position)return;
	at=position==length?position-2:position-1;
	if(at+1>=length)return;
	{
		char value=buf[at];
		buf[at]=buf[at+1];
		buf[at+1]=value;
	}
	*changed=at;
}

static int read_key_byte(unsigned char*value){
	ssize_t got;
	if(!value)return -1;
	do got=read(0,value,1);while(got<0&&errno==EINTR);
	return got==1?0:-1;
}

static void escape_key(
	char*buf,size_t*length,size_t*position,size_t*history_position,
	size_t*changed
){
	unsigned char sequence[16],first;
	unsigned parameters[3]={0};
	size_t parameter_count=0;
	size_t sequence_length=0;
	if(read_key_byte(&first)!=0)return;
	if(first=='b'||first=='B'){
		move_word_left(buf,position);
		return;
	}
	if(first=='f'||first=='F'){
		move_word_right(buf,*length,position);
		return;
	}
	if(first=='d'||first=='D'){
		if(*position<*length){
			*changed=*position;
			erase_word_forward(buf,length,*position);
		}
		return;
	}
	if(first==127||first==8){
		erase_word(buf,length,position);
		*changed=*position;
		return;
	}
	if(first=='O'){
		if(read_key_byte(&first)!=0)return;
		if(first=='D'&&*position)(*position)--;
		else if(first=='C'&&*position<*length)(*position)++;
		else if(first=='A'&&*history_position){
			(*history_position)--;
			use_history(buf,length,position,*history_position);
			*changed=0;
		}else if(first=='B'){
			if(*history_position<history_count)(*history_position)++;
			use_history(buf,length,position,*history_position);
			*changed=0;
		}else if(first=='H')*position=0;
		else if(first=='F')*position=*length;
		return;
	}
	if(first!='[')return;
	while(sequence_length<sizeof(sequence)){
		if(read_key_byte(&first)!=0)return;
		sequence[sequence_length++]=first;
		if(first>=0x40&&first<=0x7e)break;
	}
	if(!sequence_length)return;
	for(size_t at=0;at<sequence_length-1;at++){
		if(sequence[at]>='0'&&sequence[at]<='9'){
			if(parameter_count>=ARRAY_SIZE(parameters))break;
			parameters[parameter_count]=parameters[parameter_count]*10U+
				(unsigned)(sequence[at]-'0');
		}else if(sequence[at]==';'){
			if(parameter_count+1>=ARRAY_SIZE(parameters))break;
			parameter_count++;
		}else break;
	}
	if(sequence[0]>='0'&&sequence[0]<='9')parameter_count++;
	first=sequence[sequence_length-1];
	if(first=='D'&&parameter_count>1&&parameters[1]>=3)
		move_word_left(buf,position);
	else if(first=='C'&&parameter_count>1&&parameters[1]>=3)
		move_word_right(buf,*length,position);
	else if(first=='D'&&*position)(*position)--;
	else if(first=='C'&&*position<*length)(*position)++;
	else if(first=='A'&&*history_position){
		(*history_position)--;
		use_history(buf,length,position,*history_position);
		*changed=0;
	}else if(first=='B'){
		if(*history_position<history_count)(*history_position)++;
		use_history(buf,length,position,*history_position);
		*changed=0;
	}else if(first=='H'||(first=='~'&&parameter_count&&parameters[0]==1))*position=0;
	else if(first=='F'||(first=='~'&&parameter_count&&parameters[0]==4))*position=*length;
	else if(first=='~'&&parameter_count&&parameters[0]==3){
		if(*position<*length){
			*changed=*position;
			memmove(
				buf+*position,buf+*position+1,*length-*position
			);
			(*length)--;
		}
	}
}

static void add_history(const char*line){
	if(history_count==SH_ARRAY_SIZE(history)){
		free(history[0]);
		memmove(
			history,history+1,(history_count-1)*sizeof(*history)
		);
		history_count--;
	}
	history[history_count++]=strdup(line);
}

// lines read and run so far, for \#
static unsigned long commands_read;

typedef struct prompt_out{
	char*text;
	size_t len,size;
}prompt_out;

static void prompt_add(prompt_out*o,const char*s,size_t n){
	n=MIN(n,o->size-1-o->len);
	memcpy(o->text+o->len,s,n);
	o->len+=n;
	o->text[o->len]=0;
}

static void prompt_str(prompt_out*o,const char*s){
	prompt_add(o,s,strlen(s));
}

// uid's name in /etc/passwd, or the number when it has none there
static void user_name(uid_t uid,char*out,size_t size){
	static char buf[4096];
	ssize_t got;
	int fd=open("/etc/passwd",O_RDONLY|O_CLOEXEC);
	snprintf(out,size,"%u",(unsigned)uid);
	if(fd<0)return;
	got=read(fd,buf,sizeof(buf)-1);
	close(fd);
	if(got<=0)return;
	buf[got]=0;
	for(char*line=buf;line&&*line;){
		char*next=strchr(line,'\n'),*name_end,*id;
		if(next)*next++=0;
		// in this line only, once it is cut: a line with none would find the next one's
		name_end=strchr(line,':');
		// name:password:uid:...
		if(name_end&&(id=strchr(name_end+1,':'))&&strtoul(id+1,NULL,10)==uid&&id[1]>='0'&&id[1]<='9'){
			*name_end=0;
			snprintf(out,size,"%s",line);
			return;
		}
		line=next;
	}
}

/*
 * The working directory as bash writes it for \w: HOME, unless that is /,
 * as ~, and with PROMPT_DIRTRIM set to N, only the last N parts after
 * the ~ or the / it starts with, the rest as "...".
 */
static void prompt_dir(prompt_out*o,bool last_only){
	const char*pwd=sh_get_var("PWD"),*home=sh_get_var("HOME"),*rest=pwd;
	const char*trim=sh_get_var("PROMPT_DIRTRIM");
	size_t home_len=home?strlen(home):0,parts=0;
	long keep=trim&&*trim?strtol(trim,NULL,10):0;
	bool tilde=false;
	if(!pwd||!*pwd){
		prompt_str(o,"?");
		return;
	}
	if(home_len>1&&!strncmp(pwd,home,home_len)&&(!pwd[home_len]||pwd[home_len]=='/')){
		tilde=true;
		rest=pwd+home_len;
	}
	if(last_only){
		const char*slash=strrchr(pwd,'/');
		if(tilde&&!*rest)prompt_str(o,"~");
		else prompt_str(o,slash&&slash[1]?slash+1:pwd);
		return;
	}
	if(tilde)prompt_str(o,"~");
	for(const char*c=rest;*c;c++)if(*c=='/'&&c[1]&&c[1]!='/')parts++;
	if(keep>0&&parts>(size_t)keep){
		// past the parts left out, to the / before the last keep of them
		const char*at=rest+strlen(rest);
		for(long k=0;k<keep&&at>rest;){
			at--;
			if(*at=='/')k++;
		}
		prompt_str(o,tilde?"/...":"...");
		prompt_str(o,at);
		return;
	}
	prompt_str(o,rest);
}

static void prompt_time(prompt_out*o,const char*format){
	char text[128];
	time_t now=time(NULL);
	struct tm tm;
	if(!localtime_r(&now,&tm)||!strftime(text,sizeof(text),format,&tm))return;
	prompt_str(o,text);
}

/*
 * PS1 as bash shows it: each backslash escape decoded, and each $ in it
 * expanded as it would be in double quotes, with what an escape gives
 * not expanded again.
 *
 *   \a \e \n \r     bell, escape, a new line, a carriage return
 *   \h \H           the host's name up to its first dot, and all of it
 *   \u              the user's name
 *   \w \W           the working directory, and the last part of it
 *   \$              # for root, $ for anyone else
 *   \d              the date, "Tue May 26"
 *   \t \T \@ \A     the time: 24 and 12 hour with seconds, 12 hour with am
 *                   or pm, 24 hour without seconds
 *   \D{FORMAT}      the time as strftime writes FORMAT, %X when it is empty
 *   \j              the jobs the shell has
 *   \l              the terminal's name
 *   \s              the shell's name
 *   \v \V           the shell's version, and with its patch level
 *   \!  \#          the number of this line in history, and of this command
 *   \NNN            the character of octal NNN
 *   \\              a backslash
 *   \[ \]           around characters that move nothing, which take no room
 *                   here and are left out
 *
 * Anything else after a backslash is shown as it is, the backslash too.
 */
static void expand_prompt(const char*ps1,char*text,size_t size){
	prompt_out o={text,0,size};
	struct utsname uts;
	bool have_uts=false;
	if(!size)return;
	text[0]=0;
	if(!ps1)return;
	for(size_t i=0;ps1[i]&&o.len<size-1;i++){
		char c=ps1[i];
		if(c=='$'){
			char*value=sh_expand_parameter(ps1,&i);
			if(value){
				prompt_str(&o,value);
				free(value);
			}
			continue;
		}
		if(c!='\\'||!ps1[i+1]){
			prompt_add(&o,&c,1);
			continue;
		}
		c=ps1[++i];
		switch(c){
			case 'a':prompt_str(&o,"\a");break;
			case 'e':prompt_str(&o,"\033");break;
			case 'n':prompt_str(&o,"\r\n");break;
			case 'r':prompt_str(&o,"\r");break;
			case 'h':case 'H':
				if(!have_uts&&(uname(&uts)||!uts.nodename[0]))strlcpy(uts.nodename,"localhost",sizeof(uts.nodename));
				have_uts=true;
				prompt_add(&o,uts.nodename,c=='h'?strcspn(uts.nodename,"."):strlen(uts.nodename));
				break;
			case 'u':{
				char name[64];
				user_name(geteuid(),name,sizeof(name));
				prompt_str(&o,name);
				break;
			}
			case 'w':case 'W':prompt_dir(&o,c=='W');break;
			case '$':prompt_str(&o,geteuid()?"$":"#");break;
			case 'd':prompt_time(&o,"%a %b %d");break;
			case 't':prompt_time(&o,"%H:%M:%S");break;
			case 'T':prompt_time(&o,"%I:%M:%S");break;
			case '@':prompt_time(&o,"%I:%M %p");break;
			case 'A':prompt_time(&o,"%H:%M");break;
			case 'D':{
				const char*end=ps1[i+1]=='{'?strchr(ps1+i+2,'}'):NULL;
				char format[128];
				size_t len;
				if(!end){
					prompt_str(&o,"\\D");
					break;
				}
				len=MIN((size_t)(end-(ps1+i+2)),sizeof(format)-1);
				memcpy(format,ps1+i+2,len);
				format[len]=0;
				prompt_time(&o,len?format:"%X");
				i=(size_t)(end-ps1);
				break;
			}
			case 'j':{
				char n[24];
				snprintf(n,sizeof(n),"%zu",sh_job_count());
				prompt_str(&o,n);
				break;
			}
			case 'l':{
				char target[256];
				ssize_t got=readlink("/proc/self/fd/0",target,sizeof(target)-1);
				const char*slash;
				if(got<=0){
					prompt_str(&o,"tty");
					break;
				}
				target[got]=0;
				slash=strrchr(target,'/');
				prompt_str(&o,slash?slash+1:target);
				break;
			}
			case 's':{
				const char*zero=sh_get_var("0"),*slash=zero?strrchr(zero,'/'):NULL;
				prompt_str(&o,slash?slash+1:zero&&*zero?zero:"sh");
				break;
			}
			case 'v':prompt_str(&o,"1.0");break;
			case 'V':prompt_str(&o,"1.0.0");break;
			case '!':case '#':{
				char n[24];
				snprintf(n,sizeof(n),"%lu",c=='!'?(unsigned long)history_count+1:commands_read+1);
				prompt_str(&o,n);
				break;
			}
			case '\\':prompt_str(&o,"\\");break;
			case '[':case ']':break;
			default:
				if(c>='0'&&c<='7'){
					unsigned v=0;
					for(int k=0;k<3&&ps1[i]>='0'&&ps1[i]<='7';k++)v=v*8+(unsigned)(ps1[i++]-'0');
					i--;
					c=(char)v;
					prompt_add(&o,&c,1);
				}else{
					prompt_str(&o,"\\");
					prompt_add(&o,&c,1);
				}
				break;
		}
	}
}

char*sh_interactive_line(void){
	char*buf=malloc(SH_LINE_MAX);
	size_t length=0,position=0,history_position=history_count;
	static char prompt[512];
	struct termios raw=sh_termios;
	if(!buf)return NULL;
	expand_prompt(sh_get_var("PS1"),prompt,sizeof(prompt));
	buf[0]=0;
	cfmakeraw(&raw);
	if(tcsetattr(0,TCSANOW,&raw)<0){
		free(buf);
		return NULL;
	}
	write(1,prompt,strlen(prompt));
	for(;;){
		unsigned char key;
		size_t old_length=length,old_position=position,changed=SH_NO_CHANGE;
		if(read_key_byte(&key)!=0){
			free(buf);
			tcsetattr(0,TCSANOW,&sh_termios);
			return NULL;
		}
		if(key=='\r'||key=='\n'){
			write(1,"\r\n",2);
			break;
		}
		if(key==4&&length==0){
			free(buf);
			tcsetattr(0,TCSANOW,&sh_termios);
			return NULL;
		}
		if(key==1)position=0;
		else if(key==5)position=length;
		else if(key==2&&position)position--;
		else if(key==6&&position<length)position++;
		else if(key==4&&position<length){
			changed=position;
			memmove(buf+position,buf+position+1,length-position);
			length--;
		}else if(key==11){
			changed=position;
			length=position;
			buf[length]=0;
		}else if(key==21){
			if(position){
				changed=0;
				memmove(buf,buf+position,length-position);
				length-=position;
				position=0;
				buf[length]=0;
			}
		}else if(key==23){
			erase_word(buf,&length,&position);
			if(length!=old_length)changed=position;
		}else if(key==20){
			transpose_chars(buf,length,position,&changed);
		}else if(key==12){
			write(1,"\033[H\033[2J",7);
			sh_redraw_line(prompt,buf,length,position);
		}else if(key==9){
			sh_complete_line(
				buf,&length,&position,SH_LINE_MAX,prompt
			);
			if(length!=old_length)changed=old_position;
		}else if(key==16&&history_position){
			history_position--;
			use_history(buf,&length,&position,history_position);
			changed=0;
		}else if(key==14){
			if(history_position<history_count)history_position++;
			use_history(buf,&length,&position,history_position);
			changed=0;
		}else if((key==127||key==8)&&position){
			erase_before(buf,&length,&position);
			changed=position;
		}else if(key==27)escape_key(
			buf,&length,&position,&history_position,&changed
		);
		else if(key==3){
			length=position=0;
			buf[0]=0;
			sh_last_status=130;
			write(1,"\r\033[2K^C\r\n",9);
			write(1,prompt,strlen(prompt));
			continue;
		}else if(key>=32&&length<SH_LINE_MAX-1){
			changed=position;
			memmove(buf+position+1,buf+position,length-position+1);
			buf[position++]=(char)key;
			length++;
		}
		update_line(
			buf,old_length,old_position,length,position,changed
		);
	}
	tcsetattr(0,TCSANOW,&sh_termios);
	if(length){
		add_history(buf);
		commands_read++;
	}
	return buf;
}
