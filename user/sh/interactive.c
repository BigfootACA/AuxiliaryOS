/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Raw terminal line editor with common Bash key bindings. */
#include"sh.h"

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
	while(*position&&buf[*position-1]==' ')
		erase_before(buf,length,position);
	while(*position&&buf[*position-1]!=' ')
		erase_before(buf,length,position);
}

static void escape_key(
	char*buf,size_t*length,size_t*position,size_t*history_position,
	size_t*changed
){
	unsigned char first,second;
	if(read(0,&first,1)<=0||first!='['||read(0,&second,1)<=0)return;
	if(second=='D'&&*position)(*position)--;
	else if(second=='C'&&*position<*length)(*position)++;
	else if(second=='A'&&*history_position){
		(*history_position)--;
		use_history(buf,length,position,*history_position);
		*changed=0;
	}else if(second=='B'){
		if(*history_position<history_count)(*history_position)++;
		use_history(buf,length,position,*history_position);
		*changed=0;
	}else if(second=='H')*position=0;
	else if(second=='F')*position=*length;
	else if(second=='3'){
		read(0,&first,1);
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

char*sh_interactive_line(void){
	char*buf=malloc(SH_LINE_MAX);
	size_t length=0,position=0,history_position=history_count;
	const char*prompt=sh_get_var("PS1");
	struct termios raw=sh_termios;
	if(!buf)return NULL;
	buf[0]=0;
	raw.c_lflag&=~(ICANON|ECHO|ISIG);
	raw.c_cc[VMIN]=1;
	raw.c_cc[VTIME]=0;
	tcsetattr(0,TCSANOW,&raw);
	write(1,prompt,strlen(prompt));
	for(;;){
		unsigned char key;
		size_t old_length=length,old_position=position,changed=SH_NO_CHANGE;
		if(read(0,&key,1)<=0){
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
			write(1,"^C\r\n",4);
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
	if(length)add_history(buf);
	return buf;
}
