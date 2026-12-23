/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"log-viewer-private.h"
#include<aux-log.h>
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<time.h>
#include<unistd.h>

#define LOG_VIEWER_READ_CHUNK 16384U
#define LOG_VIEWER_READ_ATTEMPTS 4U
/* The interface waits for the whole read, pages and new attempts, no longer than this. */
#define LOG_VIEWER_READ_MS 2000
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

static int64_t log_viewer_now_ms(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (int64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}

/* The records after q's cursor as the kernel writes lines; buffer->text is the caller's. */
static int read_bus(aux_log_query*q,log_viewer_model*buffer,uint64_t*lost,int64_t deadline){
	const aux_log_query from=*q;
	int bus=ipcbus_create(),r=0,saved;
	if(bus<0)return -1;
	if(!(buffer->text=malloc(buffer->capacity))){ipcbus_destroy(bus);return -1;}
	/* A clear or a restart between two pages would mix two logs: all of it again. */
	for(unsigned attempt=1;;attempt++){
		uint64_t cleared=0,epoch=0,total=0;
		bool changed=false;
		*q=from;
		buffer->length=0,buffer->text[0]=0;
		for(unsigned i=0;i<64;i++){
			uint64_t missed=0;
			const int64_t left=deadline-log_viewer_now_ms();
			if(left<=0){
				r=-1,errno=ETIMEDOUT;
				break;
			}
			q->timeout_ms=(int)left;
			r=aux_log_read(bus,q,append_record,buffer,&missed);
			if(r<0)break;
			total+=missed;
			if(!i)cleared=q->cleared,epoch=q->epoch;
			else if((changed=q->cleared!=cleared||q->epoch!=epoch))break;
			if(r<16)break;
		}
		if(!changed){
			if(lost)*lost=total;
			break;
		}
		/* The caller keeps what it shows; the next read starts over. */
		if(attempt==LOG_VIEWER_READ_ATTEMPTS){
			r=-1,errno=EAGAIN;
			break;
		}
	}
	saved=errno;
	ipcbus_destroy(bus);
	if(r<0){free(buffer->text);errno=saved;return -1;}
	return 0;
}

static int load_bus(log_viewer_model*model,int64_t deadline){
	aux_log_query q={.level=AUX_LOG_VERBOSE,.pid=-1};
	log_viewer_model buffer={.capacity=1024U*768U};
	if(read_bus(&q,&buffer,NULL,deadline)<0)return -1;
	if(log_viewer_model_set(model,buffer.text,buffer.length)<0){
		free(buffer.text);
		return -1;
	}
	model->cursor=q.cursor,model->cursor_epoch=q.epoch;
	model->cleared=q.cleared;
	return 0;
}

static const char*log_viewer_copy(char**at,const char*text){
	size_t size=strlen(text)+1U;
	char*copy=memcpy(*at,text,size);
	*at+=size;
	return copy;
}

/* The kept lines and added's move into one new text; sequence numbers go on. */
static int log_viewer_model_append(log_viewer_model*model,log_viewer_model*added){
	size_t keep=model->count,count,size=1,first;
	log_viewer_line*lines;
	char*text,*at;
	uint64_t sequence=model->count?model->lines[model->count-1U].sequence:0;
	if(added->count>LOG_VIEWER_LINES_MAX-keep)keep=LOG_VIEWER_LINES_MAX-added->count;
	count=keep+added->count,first=model->count-keep;
	for(size_t index=0;index<keep;index++)
		size+=strlen(model->lines[first+index].time)+strlen(model->lines[first+index].message)+2U;
	for(size_t index=0;index<added->count;index++)
		size+=strlen(added->lines[index].time)+strlen(added->lines[index].message)+2U;
	if(!(lines=malloc(count*sizeof(*lines))))return -1;
	if(!(text=malloc(size))){free(lines);return -1;}
	at=text;
	for(size_t index=0;index<count;index++){
		lines[index]=index<keep?model->lines[first+index]:added->lines[index-keep];
		if(index>=keep)lines[index].sequence=++sequence;
		lines[index].time=log_viewer_copy(&at,lines[index].time);
		lines[index].message=log_viewer_copy(&at,lines[index].message);
	}
	free(model->text),free(model->lines);
	model->text=text,model->length=(size_t)(at-text),model->capacity=size;
	model->lines=lines,model->count=count,model->line_capacity=count;
	return 0;
}

int log_viewer_model_follow(log_viewer_model*model){
	aux_log_query q={.level=AUX_LOG_VERBOSE,.pid=-1};
	log_viewer_model buffer={.capacity=1024U*768U},added={0};
	uint64_t lost=0;
	int result=0;
	if(!model){errno=EINVAL;return -1;}
	q.cursor=model->cursor,q.epoch=model->cursor_epoch;
	const int64_t deadline=log_viewer_now_ms()+LOG_VIEWER_READ_MS;
	if(read_bus(&q,&buffer,&lost,deadline)<0)return -1;
	/* A restarted, overrun or cleared log is a new snapshot, as Reload's. */
	if(q.epoch!=model->cursor_epoch||q.cleared!=model->cleared||lost){
		free(buffer.text);
		return load_bus(model,deadline)<0?-1:1;
	}
	if(!buffer.length)free(buffer.text);
	else if(log_viewer_model_set(&added,buffer.text,buffer.length)<0){
		free(buffer.text);
		return -1;
	}else result=log_viewer_model_append(model,&added)<0?-1:1;
	log_viewer_model_clear(&added);
	if(result>=0)model->cursor=q.cursor,model->cursor_epoch=q.epoch;
	return result;
}

int log_viewer_model_load(log_viewer_model*model,const char*path){
	size_t length=0,capacity=0;
	char*text=NULL,*grown;
	int fd,saved;
	if(!model||!path){errno=EINVAL;return -1;}
	if(!strcmp(path,AUX_LOG_PATH))return load_bus(model,log_viewer_now_ms()+LOG_VIEWER_READ_MS);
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
