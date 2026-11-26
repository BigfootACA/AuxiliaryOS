/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"log-viewer-private.h"
#include<aux-log.h>
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<unistd.h>

#define LOG_VIEWER_READ_CHUNK 16384U
/* No log the viewer opens is larger than this; a file that is gets its first part. */
#define LOG_VIEWER_TEXT_MAX (16U*1024U*1024U)

log_viewer_level log_viewer_parse_level(const char*word,size_t length){
	static const struct{
		const char*name;
		log_viewer_level level;
	}names[]={
		{"VERB",LOG_VIEWER_LEVEL_VERBOSE},
		{"DEBUG",LOG_VIEWER_LEVEL_DEBUG},
		{"INFO",LOG_VIEWER_LEVEL_INFO},
		{"NOTICE",LOG_VIEWER_LEVEL_NOTICE},
		{"WARN",LOG_VIEWER_LEVEL_WARNING},
		{"ERROR",LOG_VIEWER_LEVEL_ERROR},
		{"CRIT",LOG_VIEWER_LEVEL_CRITICAL},
		{"ALERT",LOG_VIEWER_LEVEL_ALERT},
		{"EMERG",LOG_VIEWER_LEVEL_EMERGENCY},
	};
	for(size_t index=0;index<sizeof(names)/sizeof(*names);index++)
		if(strlen(names[index].name)==length&&!strncasecmp(word,names[index].name,length))
			return names[index].level;
	return LOG_VIEWER_LEVEL_NONE;
}

/*
 * One line as the kernel writes it, "[  12.345678]  LEVEL: message": the time
 * without its brackets, the level, and the message. Anything else is all message.
 */
static log_viewer_line log_viewer_parse_line(char*line){
	log_viewer_line parsed={.time="",.message=line,.level=LOG_VIEWER_LEVEL_NONE};
	char*close,*word,*colon;
	if(line[0]!='['||!(close=strchr(line,']')))return parsed;
	*close=0;
	parsed.time=line+1;
	while(*parsed.time==' ')parsed.time++;
	word=close+1;
	while(*word==' ')word++;
	parsed.message=word;
	if((colon=strchr(word,':'))&&
		(parsed.level=log_viewer_parse_level(word,(size_t)(colon-word)))!=LOG_VIEWER_LEVEL_NONE){
		parsed.message=colon+1;
		while(*parsed.message==' ')parsed.message++;
	}
	return parsed;
}

int log_viewer_model_set(log_viewer_model*model,char*text,size_t length){
	size_t count=0,first=0;
	log_viewer_line*lines;
	if(!model||(!text&&length)){errno=EINVAL;return -1;}
	for(size_t index=0;index<length;index++)if(text[index]=='\n')count++;
	if(length&&text[length-1]!='\n')count++;
	if(count>LOG_VIEWER_LINES_MAX)first=count-LOG_VIEWER_LINES_MAX,count=LOG_VIEWER_LINES_MAX;
	if(count>model->line_capacity){
		if(!(lines=realloc(model->lines,count*sizeof(*lines))))return -1;
		model->lines=lines,model->line_capacity=count;
	}
	if(model->text!=text)free(model->text);
	model->text=text,model->length=length,model->capacity=length;
	/* A reload is a new source snapshot.  Sequence numbers alone are only
	 * meaningful within this generation, especially after tail truncation. */
	model->source_epoch++;
	if(!model->source_epoch)model->source_epoch=1;
	model->count=0;
	for(size_t start=0,line=0;start<length;line++){
		char*end=memchr(text+start,'\n',length-start);
		size_t stop=end?(size_t)(end-text):length;
		if(end)*end=0;
		/* The kernel's log ends its lines with CR LF, and LVGL breaks a line at CR. */
		if(stop>start&&text[stop-1]=='\r')text[stop-1]=0;
		if(line>=first){
			model->lines[model->count]=log_viewer_parse_line(text+start);
			model->lines[model->count++].sequence=line+1U;
		}
		start=stop+1;
	}
	return 0;
}

static void append_record(const aux_log_record*r,void*opaque){
	log_viewer_model*model=opaque;
	int n=aux_log_format(r,model->text+model->length,model->capacity-model->length);
	if(n>0&&(size_t)n<model->capacity-model->length)model->length+=(size_t)n;
}

static int load_bus(log_viewer_model*model){
	aux_log_query q={.level=AUX_LOG_VERBOSE,.pid=-1};
	log_viewer_model buffer={.capacity=1024U*768U};
	int bus=ipcbus_create(),r=0,saved;
	if(bus<0)return -1;
	if(!(buffer.text=malloc(buffer.capacity))){ipcbus_destroy(bus);return -1;}
	buffer.text[0]=0;
	for(unsigned i=0;i<64;i++){
		r=aux_log_read(bus,&q,append_record,&buffer,NULL);
		if(r<16)break;
	}
	saved=errno;
	ipcbus_destroy(bus);
	if(r<0){free(buffer.text);errno=saved;return -1;}
	r=log_viewer_model_set(model,buffer.text,buffer.length);
	if(r<0)free(buffer.text);
	return r;
}

int log_viewer_model_load(log_viewer_model*model,const char*path){
	size_t length=0,capacity=0;
	char*text=NULL,*grown;
	int fd,saved;
	if(!model||!path){errno=EINVAL;return -1;}
	if(!strcmp(path,AUX_LOG_PATH))return load_bus(model);
	/* The kernel's log answers EAGAIN when it has nothing more; a file ends. */
	if((fd=open(path,O_RDONLY|O_NONBLOCK|O_CLOEXEC))<0)return -1;
	for(;;){
		ssize_t got;
		if(capacity-length<LOG_VIEWER_READ_CHUNK){
			if(capacity>=LOG_VIEWER_TEXT_MAX)break;
			if(!(grown=realloc(text,capacity+LOG_VIEWER_READ_CHUNK+1U)))goto fail;
			text=grown,capacity+=LOG_VIEWER_READ_CHUNK;
		}
		got=read(fd,text+length,capacity-length);
		if(got<0){
			if(errno==EINTR)continue;
			if(errno==EAGAIN||errno==EWOULDBLOCK)break;
			goto fail;
		}
		if(!got)break;
		length+=(size_t)got;
	}
	(void)close(fd);
	if(text)text[length]=0;
	if(log_viewer_model_set(model,text,length)<0){
		saved=errno;
		free(text);
		errno=saved;
		return -1;
	}
	return 0;
fail:
	saved=errno;
	free(text);
	(void)close(fd);
	errno=saved;
	return -1;
}

void log_viewer_model_clear(log_viewer_model*model){
	if(!model)return;
	free(model->text),free(model->lines);
	memset(model,0,sizeof(*model));
}

bool log_viewer_line_shown(const log_viewer_line*line,log_viewer_filter filter){
	switch(filter){
	case LOG_VIEWER_FILTER_WARNINGS:return line->level>=LOG_VIEWER_LEVEL_WARNING;
	case LOG_VIEWER_FILTER_ERRORS:return line->level>=LOG_VIEWER_LEVEL_ERROR;
	default:return true;
	}
}
