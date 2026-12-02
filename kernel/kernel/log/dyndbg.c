/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "dyndbg"
#include <defines.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <sys/types.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/dyndbg.h>
#include <kernel/core/initdata.h>
#include <kernel/core/sections.h>
#include <kernel/core/driver.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/task/sync.h>
#include "log-private.h"

#define DYNDBG_QUERY_MAX 32U
#define DYNDBG_TOKEN_MAX 192U
#define DYNDBG_RULE_MAX 256U

typedef struct dyndbg_range {
	const char *module;
	dyndbg_site *start;
	size_t count;
	struct dyndbg_range *next;
} dyndbg_range;

typedef struct dyndbg_rule {
	char *query;
	struct dyndbg_rule *next;
} dyndbg_rule;

typedef struct dyndbg_query {
	char file[DYNDBG_TOKEN_MAX];
	char function[DYNDBG_TOKEN_MAX];
	char module[DYNDBG_TOKEN_MAX];
	char format[DYNDBG_TOKEN_MAX];
	unsigned line_start;
	unsigned line_end;
	unsigned mask;
	char operation;
	bool have_file;
	bool have_function;
	bool have_module;
	bool have_format;
	bool have_line;
} dyndbg_query;

static mutex dyndbg_lock=mutex_initiator("dyndbg");
static dyndbg_range dyndbg_builtin;
static dyndbg_range *dyndbg_modules;
static bool dyndbg_ready;
static dyndbg_rule *dyndbg_rules;
static size_t dyndbg_rule_count;
static dyndbg_generation_t dyndbg_generation = 1;

static bool dyndbg_glob(const char *pattern,const char *text){
	if(!pattern||!text)return false;
	while(*pattern){
		if(*pattern=='*'){
			while(*pattern=='*')pattern++;
			if(!*pattern)return true;
			for(const char *at=text;*at;at++)
				if(dyndbg_glob(pattern,at))return true;
			return false;
		}
		if(!*text||(*pattern!='?'&&*pattern!=*text))return false;
		pattern++,text++;
	}
	return !*text;
}

static bool dyndbg_file_match(const char *pattern,const char *file){
	const char *base;
	if(dyndbg_glob(pattern,file))return true;
	base=strrchr(file,'/');
	if(base&&dyndbg_glob(pattern,base+1))return true;
	if(!strchr(pattern,'*')&&!strchr(pattern,'?')){
		size_t plen=strlen(pattern),flen=strlen(file);
		return plen<=flen&&!strcmp(file+flen-plen,pattern)&&
			(flen==plen||file[flen-plen-1]=='/');
	}
	return false;
}

static int dyndbg_copy_token(char *out,size_t cap,const char *start,size_t len){
	if(!out||!cap||len>=cap)return E2BIG;
	memcpy(out,start,len);
	out[len]=0;
	if(len>=2&&out[0]=='"'&&out[len-1]=='"'){
		memmove(out,out+1,len-2);
		out[len-2]=0;
	}
	return 0;
}

static int dyndbg_next_token(char **cursor,char *token,size_t cap){
	char *p=*cursor,*start;
	bool quote=false;
	while(*p&&isspace((unsigned char)*p))p++;
	if(!*p){*cursor=p;return ENOENT;}
	start=p;
	if(*p=='"')quote=true,p++;
	while(*p){
		if(quote){
			if(*p=='"'){p++;break;}
		}else if(isspace((unsigned char)*p))break;
		p++;
	}
	if(quote&&p>start&&p[-1]!='"')return EINVAL;
	int r=dyndbg_copy_token(token,cap,start,(size_t)(p-start));
	while(*p&&isspace((unsigned char)*p))p++;
	*cursor=p;
	return r;
}

static int dyndbg_line_range(const char *text,unsigned *first,unsigned *last){
	char *end;
	unsigned long begin,finish;
	if(!text||!*text)return EINVAL;
	errno=0;
	begin=strtoul(text,&end,10);
	if(errno||end==text||begin>UINT_MAX)return EINVAL;
	if(!*end)finish=begin;
	else{
		if(*end!='-'||!end[1])return EINVAL;
		errno=0;
		finish=strtoul(end+1,&end,10);
		if(errno||*end||finish>UINT_MAX||finish<begin)return EINVAL;
	}
	*first=(unsigned)begin,*last=(unsigned)finish;
	return 0;
}

static int dyndbg_parse_clause(const char *text,dyndbg_query *query){
	char copy[512],token[DYNDBG_TOKEN_MAX],value[DYNDBG_TOKEN_MAX];
	char *cursor;
	size_t length=strlen(text);
	if(!length||length>=sizeof(copy)||!query)return EINVAL;
	memcpy(copy,text,length+1);
	query[0]=(dyndbg_query){0};
	cursor=copy;
	for(;;){
		int r=dyndbg_next_token(&cursor,token,sizeof(token));
		if(r==ENOENT)break;
		if(r)return r;
		if(token[0]=='+'||token[0]=='-'||token[0]=='='){
			if(query->operation)return EINVAL;
			query->operation=token[0];
			if(!token[1])return EINVAL;
			for(const char *at=token+1;*at;at++){
				switch(*at){
					case 'p':query->mask|=DYNDBG_PRINT;break;
					case 'f':query->mask|=DYNDBG_SHOW_FUNCTION;break;
					case 'l':query->mask|=DYNDBG_SHOW_LINE;break;
					case 'm':query->mask|=DYNDBG_SHOW_MODULE;break;
					default:return EINVAL;
				}
			}
			continue;
		}
		if(!strcmp(token,"file")||!strcmp(token,"func")||
			!strcmp(token,"module")||!strcmp(token,"format")||!strcmp(token,"line")){
			if(dyndbg_next_token(&cursor,value,sizeof(value)))return EINVAL;
			if(!value[0])return EINVAL;
			if(!strcmp(token,"file")){
				if(query->have_file)return EINVAL;
				strcpy(query->file,value);query->have_file=true;
			}else if(!strcmp(token,"func")){
				if(query->have_function)return EINVAL;
				strcpy(query->function,value);query->have_function=true;
			}else if(!strcmp(token,"module")){
				if(query->have_module)return EINVAL;
				strcpy(query->module,value);query->have_module=true;
			}else if(!strcmp(token,"format")){
				if(query->have_format)return EINVAL;
				strcpy(query->format,value);query->have_format=true;
			}else{
				if(query->have_line||dyndbg_line_range(value,
					&query->line_start,&query->line_end))return EINVAL;
				query->have_line=true;
			}
			continue;
		}
		return EINVAL;
	}
	return query->operation?0:EINVAL;
}

static int dyndbg_parse(const char *queries,size_t length,dyndbg_query *parsed,size_t *count){
	const char *start=queries,*end;
	size_t n=0;
	if(!queries||!parsed||!count)return EINVAL;
	if(!length)length=strlen(queries);
	if(!length)return EINVAL;
	while(start<queries+length){
		end=memchr(start,';',queries+length-start);
		if(!end)end=queries+length;
		while(start<end&&isspace((unsigned char)*start))start++;
		while(end>start&&isspace((unsigned char)end[-1]))end--;
		if(start==end||n>=DYNDBG_QUERY_MAX)return E2BIG;
		char clause[512];
		size_t size=(size_t)(end-start);
		if(size>=sizeof(clause))return E2BIG;
		memcpy(clause,start,size);clause[size]=0;
		if(dyndbg_parse_clause(clause,&parsed[n++]))return EINVAL;
		start=end;
		if(start<queries+length)start++;
	}
	*count=n;
	return n?0:EINVAL;
}

static bool dyndbg_selected(const dyndbg_site *site,const dyndbg_query *query){
	return (!query->have_file||dyndbg_file_match(query->file,site->file))&&
		(!query->have_function||dyndbg_glob(query->function,site->function))&&
		(!query->have_module||dyndbg_glob(query->module,site->module))&&
		(!query->have_format||strstr(site->format,query->format))&&
		(!query->have_line||(site->line>=query->line_start&&site->line<=query->line_end));
}

static unsigned dyndbg_update_flags(unsigned old,const dyndbg_query *query){
	unsigned next=old;
	if(query->operation=='=')next=DYNDBG_EXPLICIT|query->mask;
	else if(query->operation=='+'){
		next|=query->mask;
		if(query->mask&DYNDBG_PRINT)next|=DYNDBG_EXPLICIT;
	}
	else if(query->operation=='-'){
		next&=~query->mask;
		if(query->mask&DYNDBG_PRINT)next|=DYNDBG_EXPLICIT;
	}
	else{
		next|=query->mask;
		if(query->mask&DYNDBG_PRINT)next|=DYNDBG_EXPLICIT;
	}
	return next;
}

static size_t dyndbg_apply_range(dyndbg_range *range,dyndbg_query *queries,size_t n){
	size_t changed=0;
	for(;range;range=range->next)for(size_t i=0;i<range->count;i++){
		dyndbg_site *site=&range->start[i];
		unsigned old=__atomic_load_n(&site->flags,__ATOMIC_ACQUIRE),next=old;
		for(size_t q=0;q<n;q++)if(dyndbg_selected(site,&queries[q]))
			next=dyndbg_update_flags(next,&queries[q]);
		if(next!=old){
			__atomic_store_n(&site->flags,next,__ATOMIC_RELEASE);
			changed++;
		}
	}
	return changed;
}

static void dyndbg_setup_locked(void){
	if(dyndbg_ready)return;
	dyndbg_builtin=(dyndbg_range){.module="kernel",
		.start=(dyndbg_site *)(uintptr_t)dyndbg_start,
		.count=(size_t)(dyndbg_end-dyndbg_start)/sizeof(dyndbg_site)};
	dyndbg_ready=true;
}

bool dyndbg_site_enabled(dyndbg_site *site){
	unsigned flags;
	if(unlikely(!site))return false;
	flags=__atomic_load_n(&site->flags,__ATOMIC_ACQUIRE);
	if(flags&DYNDBG_EXPLICIT)return flags&DYNDBG_PRINT;
	return log_level_enabled(LOG_DEBUG);
}

static char *dyndbg_format(const dyndbg_site *site,const char *format){
	unsigned flags=__atomic_load_n(&site->flags,__ATOMIC_ACQUIRE);
	char prefix[256];
	size_t used=0,length;
	char *result;
	int n;
	if(!(flags&(DYNDBG_SHOW_FUNCTION|DYNDBG_SHOW_LINE|DYNDBG_SHOW_MODULE)))return NULL;
	if(flags&DYNDBG_SHOW_MODULE){
		n=snprintf(prefix+used,sizeof(prefix)-used,"%s:",site->module);
		if(n<0||(size_t)n>=sizeof(prefix)-used)return NULL;
		used+=(size_t)n;
	}
	if(flags&DYNDBG_SHOW_FUNCTION){
		n=snprintf(prefix+used,sizeof(prefix)-used,"%s()",site->function);
		if(n<0||(size_t)n>=sizeof(prefix)-used)return NULL;
		used+=(size_t)n;
	}
	if(flags&DYNDBG_SHOW_LINE){
		n=snprintf(prefix+used,sizeof(prefix)-used,":%u",site->line);
		if(n<0||(size_t)n>=sizeof(prefix)-used)return NULL;
		used+=(size_t)n;
	}
	if(used+2>=sizeof(prefix))return NULL;
	prefix[used++]=' ';prefix[used]=0;
	length=strlen(format);
	if(length>SIZE_MAX-used-1)return NULL;
	if(!(result=malloc(used+length+1)))return NULL;
	memcpy(result,prefix,used);memcpy(result+used,format,length+1);
	return result;
}

void dyndbg_log_printf(dyndbg_site *site,const char *format,...){
	char *prefixed;
	va_list va;
	if(!site||!format)return;
	va_start(va,format);
	prefixed=dyndbg_format(site,format);
	log_vprintf_dynamic(LOG_DEBUG,prefixed?:format,va);
	free(prefixed);
	va_end(va);
}

void dyndbg_dev_printf(dyndbg_site *site,const struct device *dev,
	const char *format,...){
	char *buffer=NULL,*prefixed=NULL;
	va_list va;
	if(!site||!dev||!format)return;
	va_start(va,format);
	if(vasprintf(&buffer,format,va)>=0&&buffer){
		prefixed=dyndbg_format(site,buffer);
		log_printf_dynamic(LOG_DEBUG,"%s: %s",dev->id,prefixed?:buffer);
	}
	va_end(va);
	free(prefixed);
	free(buffer);
}

int dyndbg_apply(const char *queries,size_t length,size_t *changed){
	dyndbg_query *parsed;
	dyndbg_rule *rule;
	size_t count;
	int result;
	if(!(parsed=malloc(sizeof(*parsed)*DYNDBG_QUERY_MAX)))return ENOMEM;
	int r=dyndbg_parse(queries,length,parsed,&count);
	if(r){free(parsed);return r;}
	if(!(rule=zalloc(sizeof(*rule)))){free(parsed);return ENOMEM;}
	if(!(rule->query=strndup(queries,length?:strlen(queries)))){
		free(rule);free(parsed);return ENOMEM;
	}
	r=mutex_lock_uninterruptible(&dyndbg_lock);
	if(r){free(rule->query);free(rule);free(parsed);return r;}
	dyndbg_setup_locked();
	result=dyndbg_apply_range(&dyndbg_builtin,parsed,count)+
		dyndbg_apply_range(dyndbg_modules,parsed,count);
	if(changed)*changed=result;
	if(dyndbg_rule_count>=DYNDBG_RULE_MAX){
		dyndbg_rule *old=dyndbg_rules;
		if(old){
			dyndbg_rules=old->next;
			free(old->query);
			free(old);
			dyndbg_rule_count--;
		}
	}
	if(!dyndbg_rules)dyndbg_rules=rule;
	else{
		dyndbg_rule *last=dyndbg_rules;
		while(last->next)last=last->next;
		last->next=rule;
	}
	dyndbg_rule_count++;
	mutex_unlock(&dyndbg_lock);
	free(parsed);
	return 0;
}

int dyndbg_register_module(const char *module,dyndbg_site *start,size_t count){
	dyndbg_range *range;
	dyndbg_query *parsed;
	if(!module||!start||!count)return EINVAL;
	if(!(range=zalloc(sizeof(*range))))return ENOMEM;
	if(!(parsed=malloc(sizeof(*parsed)*DYNDBG_QUERY_MAX))){free(range);return ENOMEM;}
	*range=(dyndbg_range){.module=module,.start=start,.count=count};
	if(mutex_lock_uninterruptible(&dyndbg_lock)){free(parsed);free(range);return EBUSY;}
	dyndbg_setup_locked();
	range->next=dyndbg_modules;dyndbg_modules=range;
	dyndbg_generation++;
	for(size_t i=0;i<count;i++)range->start[i].module=module;
	for(dyndbg_rule *rule=dyndbg_rules;rule;rule=rule->next){
		size_t n;
		if(!dyndbg_parse(rule->query,0,parsed,&n))dyndbg_apply_range(range,parsed,n);
	}
	mutex_unlock(&dyndbg_lock);
	free(parsed);
	return 0;
}

void dyndbg_unregister_module(dyndbg_site *start,size_t count){
	if(mutex_lock_uninterruptible(&dyndbg_lock))return;
	dyndbg_range **at=&dyndbg_modules;
	while(*at){
		if((*at)->start==start&&(*at)->count==count){
			dyndbg_range *old=*at;*at=old->next;free(old);break;
		}
		at=&(*at)->next;
	}
	dyndbg_generation++;
	mutex_unlock(&dyndbg_lock);
}

static size_t dyndbg_flags(const dyndbg_site *site,char *out,size_t cap){
	unsigned flags=__atomic_load_n(&site->flags,__ATOMIC_ACQUIRE);
	size_t n=0;
	if(flags&DYNDBG_PRINT&&n+1<cap)out[n++]='p';
	if(flags&DYNDBG_SHOW_FUNCTION&&n+1<cap)out[n++]='f';
	if(flags&DYNDBG_SHOW_LINE&&n+1<cap)out[n++]='l';
	if(flags&DYNDBG_SHOW_MODULE&&n+1<cap)out[n++]='m';
	if(!n&&cap>1)out[n++]='-';
	if(cap)out[MIN(n,cap-1)]=0;
	return n;
}

static int dyndbg_write_site(ipcbus_writer *writer, const dyndbg_site *site)
{
	char flags[8], *line = NULL;
	ipcbus_writer row;
	size_t row_len;
	int r;

	dyndbg_flags(site, flags, sizeof(flags));
	if (asprintf(&line, "%s:%u [%s]%s =%s \"%s\"", site->file, site->line,
		     site->module, site->function, flags, site->format) < 0)
		return ENOMEM;
	ipcbus_writer_init(&row, NULL, 0);
	r = ipcbus_write_string(&row, line);
	row_len = row.len;
	if (!r && (writer->len > IPCBUS_LIST_PAGE_BYTES - 1024U ||
		   row_len > IPCBUS_LIST_PAGE_BYTES - 1024U - writer->len))
		r = EMSGSIZE;
	if (!r)
		r = ipcbus_write_string(writer, line);
	ipcbus_writer_fini(&row);
	free(line);
	return r;
}

static int dyndbg_write_range_page(ipcbus_writer *writer, dyndbg_range *range,
	size_t offset, size_t limit, size_t *index, size_t *written, bool *full)
{
	for (size_t i = 0; i < range->count && *written < limit;
	     i++, (*index)++) {
		int r;

		if (*index < offset)
			continue;
		r = dyndbg_write_site(writer, &range->start[i]);
		if (r == EMSGSIZE && *written) {
			*full = true;
			return 0;
		}
		if (r)
			return r;
		(*written)++;
	}
	return 0;
}

int dyndbg_write_page(void *opaque, size_t offset, size_t limit,
	size_t *total, size_t *written, dyndbg_generation_t expected_generation,
	dyndbg_generation_t *generation)
{
	ipcbus_writer *writer = opaque;
	size_t count, index = 0;
	bool full = false;
	int r;

	if (!writer || !total || !written || !limit ||
	    limit > IPCBUS_LIST_PAGE_MAX)
		return EINVAL;
	r = mutex_lock_uninterruptible(&dyndbg_lock);
	if (r)
		return r;
	if (expected_generation && expected_generation != dyndbg_generation) {
		r = ESTALE;
		goto out;
	}
	if (generation)
		*generation = dyndbg_generation;
	dyndbg_setup_locked();
	count = dyndbg_builtin.count;
	for (dyndbg_range *range = dyndbg_modules; range; range = range->next) {
		if (range->count > SIZE_MAX - count) {
			r = EOVERFLOW;
			goto out;
		}
		count += range->count;
	}
	if (offset > count) {
		r = ERANGE;
		goto out;
	}
	*total = count;
	*written = 0;
	r = dyndbg_write_range_page(writer, &dyndbg_builtin, offset, limit,
				     &index, written, &full);
	for (dyndbg_range *range = dyndbg_modules;
	     !r && !full && range && *written < limit; range = range->next)
		r = dyndbg_write_range_page(writer, range, offset, limit, &index,
					    written, &full);
out:
	mutex_unlock(&dyndbg_lock);
	return r;
}

static void dyndbg_cmdline_token(char *token){
	char *equal=strchr(token,'='),*key,*value;
	if(!equal)return;
	*equal=0;key=token;value=equal+1;
	if(value[0]=='"'){
		size_t len=strlen(value);
		if(len>=2&&value[len-1]=='"')value[len-1]=0,value++;
	}
	if(!strcmp(key,"dyndbg")){
		size_t changed;
		(void)dyndbg_apply(value,0,&changed);
		return;
	}
	size_t len=strlen(key);
	if(len>7&&!strcmp(key+len-7,".dyndbg")){
		key[len-7]=0;
		if(key[0]&&value[0]){
			char *query=malloc(CMDLINE_VALUE_MAX+128U);
			if(!query)return;
			snprintf(query,CMDLINE_VALUE_MAX+128U,"module %s %s",key,value);
			size_t changed;
			(void)dyndbg_apply(query,0,&changed);
			free(query);
		}
	}
}

void dyndbg_cmdline_apply(void){
	const char *line=cmdline_get();
	char *token=malloc(CMDLINE_VALUE_MAX);
	if(!token)return;
	while(line&&*line){
		size_t n=0;
		while(*line&&isspace((unsigned char)*line))line++;
		if(!*line)break;
		bool quote=false;
		while(*line&&(!isspace((unsigned char)*line)||quote)){
			if(*line=='"')quote=!quote;
			if(n+1<CMDLINE_VALUE_MAX)token[n++]=*line;
			line++;
		}
		token[n]=0;
		if(n)dyndbg_cmdline_token(token);
	}
	free(token);
}

static void dyndbg_init(void){
	if(mutex_lock_uninterruptible(&dyndbg_lock))return;
	dyndbg_setup_locked();
	mutex_unlock(&dyndbg_lock);
}
REGISTER_TASK_INIT(dyndbg_init);
