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

typedef struct log_viewer_buffer log_viewer_buffer;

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

/* Records of the kernel's log as text, and which of them each line is of. */
struct log_viewer_buffer{
	char*text;
	size_t length;
	size_t capacity;
	uint64_t*records;
	size_t lines;
	size_t line_capacity;
	bool failed;
};

static void append_record(const aux_log_record*r,void*opaque){
	log_viewer_buffer*buffer=opaque;
	char*text=buffer->text+buffer->length;
	int n=aux_log_format(r,text,buffer->capacity-buffer->length);
	if(n<=0||(size_t)n>=buffer->capacity-buffer->length)return;
	buffer->length+=(size_t)n;
	for(int at=0;at<n;at++){
		if(text[at]!='\n')continue;
		if(buffer->lines==buffer->line_capacity){
			size_t capacity=buffer->line_capacity?buffer->line_capacity*2U:256U;
			uint64_t*records=realloc(buffer->records,capacity*sizeof(*records));
			if(!records){buffer->failed=true;return;}
			buffer->records=records,buffer->line_capacity=capacity;
		}
		buffer->records[buffer->lines++]=r->seq;
	}
}

static int64_t log_viewer_now_ms(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (int64_t)now.tv_sec*1000+now.tv_nsec/1000000;
}

/* The records after q's cursor as the kernel writes lines; what buffer holds is the caller's. */
static int read_bus(aux_log_query*q,log_viewer_buffer*buffer,uint64_t*lost,int64_t deadline){
	const aux_log_query from=*q;
	int bus=ipcbus_create(),r=0,saved;
	if(bus<0)return -1;
	buffer->capacity=1024U*768U;
	if(!(buffer->text=malloc(buffer->capacity))){ipcbus_destroy(bus);return -1;}
	/* A clear or a restart between two pages would mix two logs: all of it again. */
	for(unsigned attempt=1;;attempt++){
		uint64_t cleared=0,epoch=0,total=0;
		bool changed=false;
		*q=from;
		buffer->length=buffer->lines=0,buffer->text[0]=0;
		for(unsigned i=0;i<64;i++){
			uint64_t missed=0;
			const int64_t left=deadline-log_viewer_now_ms();
			if(left<=0){
				r=-1,errno=ETIMEDOUT;
				break;
			}
			q->timeout_ms=(int)left;
			r=aux_log_read(bus,q,append_record,buffer,&missed);
			if(buffer->failed)r=-1,errno=ENOMEM;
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
	if(r<0){
		free(buffer->text),free(buffer->records);
		errno=saved;
		return -1;
	}
	return 0;
}

/* The text of buffer as the lines of model, read up to where q is; empties buffer. */
static int take_buffer(log_viewer_model*model,log_viewer_buffer*buffer,const aux_log_query*q){
	int result=log_viewer_model_set(model,buffer->text,buffer->length);
	if(result<0)free(buffer->text);
	else{
		for(size_t index=0;index<model->count;index++)
			model->lines[index].record=buffer->records[model->lines[index].sequence-1U];
		model->cursor=q->cursor,model->cursor_epoch=q->epoch;
		model->cleared=q->cleared,model->oldest=q->oldest;
	}
	free(buffer->records);
	return result;
}

static int load_bus(log_viewer_model*model,int64_t deadline){
	aux_log_query q={.level=AUX_LOG_VERBOSE,.pid=-1};
	log_viewer_buffer buffer={0};
	if(read_bus(&q,&buffer,NULL,deadline)<0)return -1;
	return take_buffer(model,&buffer,&q);
}

static const char*log_viewer_copy(char**at,const char*text){
	size_t size=strlen(text)+1U;
	char*copy=memcpy(*at,text,size);
	*at+=size;
	return copy;
}

/* The kept lines and added's move into one new text, without the first dropped; sequence numbers go on. */
static int log_viewer_model_append(log_viewer_model*model,const log_viewer_model*added,size_t dropped){
	size_t keep=model->count-dropped,count,size=1,first;
	log_viewer_line*lines;
	char*text,*at;
	uint64_t sequence=model->count?model->lines[model->count-1U].sequence:0;
	if(added->count>LOG_VIEWER_LINES_MAX-keep)keep=LOG_VIEWER_LINES_MAX-added->count;
	count=keep+added->count,first=model->count-keep;
	for(size_t index=0;index<keep;index++)
		size+=strlen(model->lines[first+index].time)+strlen(model->lines[first+index].message)+2U;
	for(size_t index=0;index<added->count;index++)
		size+=strlen(added->lines[index].time)+strlen(added->lines[index].message)+2U;
	if(!(lines=malloc((count?:1U)*sizeof(*lines))))return -1;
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

int log_viewer_model_gain(
	const log_viewer_model*at,log_viewer_model*added,bool*whole
){
	aux_log_query q={.level=AUX_LOG_VERBOSE,.pid=-1};
	log_viewer_buffer buffer={0};
	uint64_t lost=0;
	if(!at||!added||!whole){errno=EINVAL;return -1;}
	q.cursor=at->cursor,q.epoch=at->cursor_epoch;
	const int64_t deadline=log_viewer_now_ms()+LOG_VIEWER_READ_MS;
	if(read_bus(&q,&buffer,&lost,deadline)<0)return -1;
	/* A restarted, overrun or cleared log is a new snapshot, as Reload's. */
	*whole=q.epoch!=at->cursor_epoch||q.cleared!=at->cleared||lost;
	if(!*whole)return take_buffer(added,&buffer,&q);
	free(buffer.text),free(buffer.records);
	return load_bus(added,deadline);
}

int log_viewer_model_merge(
	log_viewer_model*model,log_viewer_model*added,bool whole
){
	size_t dropped=0;
	int result;
	if(!model||!added){errno=EINVAL;return -1;}
	if(whole){
		added->source_epoch=model->source_epoch+1U?:1U;
		log_viewer_model_clear(model);
		*model=*added;
		memset(added,0,sizeof(*added));
		return 1;
	}
	while(dropped<model->count&&model->lines[dropped].record<added->oldest)dropped++;
	result=added->count||dropped;
	if(result&&log_viewer_model_append(model,added,dropped)<0)result=-1;
	if(result>=0){
		model->cursor=added->cursor,model->cursor_epoch=added->cursor_epoch;
		model->oldest=added->oldest;
	}
	log_viewer_model_clear(added);
	return result;
}

int log_viewer_model_follow(log_viewer_model*model){
	log_viewer_model added={0};
	bool whole;
	if(log_viewer_model_gain(model,&added,&whole)<0)return -1;
	return log_viewer_model_merge(model,&added,whole);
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
