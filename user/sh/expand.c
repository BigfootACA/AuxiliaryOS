/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Shell word, parameter and command substitution. */
#include"sh.h"
#include<fnmatch.h>

#define MARK_SPLIT 1
#define MARK_LITERAL 2

typedef struct output{
	char*text;
	unsigned char*split;
	size_t length;
	size_t capacity;
	bool quoted;
	bool literal;
	bool failed;
}output;

static bool reserve(output*out,size_t need){
	unsigned char*marks;
	char*text;
	size_t capacity=out->capacity?out->capacity:8;
	if(out->failed)return false;
	while(capacity<need)capacity*=2;
	if(capacity==out->capacity)return true;
	if(!(marks=realloc(out->split,capacity)))goto fail;
	out->split=marks;
	memzero(marks+out->capacity,capacity-out->capacity);
	if(!(text=realloc(out->text,capacity)))goto fail;
	out->text=text;
	out->capacity=capacity;
	return true;
	fail:
	out->failed=true;
	return false;
}

static bool append(output*out,const char*text,size_t length,bool split){
	if(out->failed)return false;
	if(!length)return true;
	if(!reserve(out,out->length+length+1))return false;
	memset(
		out->split+out->length,
		(split?MARK_SPLIT:0)|(out->literal?MARK_LITERAL:0),length
	);
	memcpy(out->text+out->length,text,length);
	out->length+=length;
	out->text[out->length]=0;
	return true;
}

static bool append_number(output*out,long long value,bool split){
	char text[32];
	snprintf(text,sizeof(text),"%lld",value);
	return append(out,text,strlen(text),split);
}

static const char*positional(int index){
	if(index==0)return sh_get_var("0");
	if(index>0&&index<=sh_argc)return sh_argv[index-1];
	return "";
}

static bool append_all_args(output*out,bool split){
	int i;
	for(i=0;i<sh_argc;i++){
		if(i&&!append(out," ",1,split))return false;
		if(!append(out,sh_argv[i],strlen(sh_argv[i]),split))return false;
	}
	return true;
}

static bool name_char(char c){
	return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||
		(c>='0'&&c<='9')||c=='_';
}

static char*command_substitute(const char*script){
	char*text;
	int pipefd[2];
	int status=0;
	pid_t pid,waited;
	size_t length;
	sh_subst_ran=true;
	if(pipe(pipefd)<0){
		sh_subst_status=1;
		return strdup("");
	}
	pid=fork();
	if(pid==0){
		close(pipefd[0]);
		if(dup2(pipefd[1],1)<0)_exit(1);
		close(pipefd[1]);
		sh_in_subshell=true;
		sh_child_signals();
		status=sh_eval(script);
		fflush(NULL);
		_exit(sh_should_exit?sh_exit_status:status);
	}
	close(pipefd[1]);
	if(pid<0){
		close(pipefd[0]);
		sh_subst_status=1;
		return strdup("");
	}
	text=sh_read_all(pipefd[0]);
	close(pipefd[0]);
	do waited=waitpid(pid,&status,0);while(waited<0&&errno==EINTR);
	if(waited<0)status=1;
	else if(WIFEXITED(status))status=WEXITSTATUS(status);
	else if(WIFSIGNALED(status))status=128+WTERMSIG(status);
	else status=1;
	sh_subst_status=status;
	if(!text)return strdup("");
	length=strlen(text);
	while(length&&text[length-1]=='\n')text[--length]=0;
	return text;
}

static bool append_braced_special(output*out,const char*expression,bool split){
	if(!strcmp(expression,"?"))append_number(out,sh_last_status,split);
	else if(!strcmp(expression,"$"))append_number(out,sh_pid,split);
	else if(!strcmp(expression,"!"))append_number(
		out,sh_last_background_pid,split
	);
	else if(!strcmp(expression,"#"))append_number(out,sh_argc,split);
	else if(expression[0]>='0'&&expression[0]<='9'&&!expression[1]){
		const char*value=positional(expression[0]-'0');
		append(out,value,strlen(value),split);
	}else return false;
	return true;
}

/* ${name#pattern}, ${name##pattern}, ${name%pattern} and ${name%%pattern} */
static void append_trimmed(
	output*out,const char*value,const char*spec,bool split
){
	char kind=spec[0];
	bool longest=spec[1]==kind;
	char*pattern=sh_expand_pattern(spec+(longest?2:1));
	char*copy=pattern?strdup(value):NULL;
	size_t length=strlen(value),start=0,end=length,at;
	if(!copy){
		free(pattern);
		out->failed=true;
		return;
	}
	for(at=0;at<=length;at++){
		size_t cut=(kind=='#')==longest?length-at:at;
		if(kind=='#'){
			char saved=copy[cut];
			copy[cut]=0;
			if(!fnmatch(pattern,copy,0)){
				start=cut;
				break;
			}
			copy[cut]=saved;
		}else if(!fnmatch(pattern,copy+cut,0)){
			end=cut;
			break;
		}
	}
	append(out,value+start,end-start,split);
	free(pattern);
	free(copy);
}

static void append_braced(output*out,const char*expression,bool quoted){
	char name[128];
	char operator=0;
	char*expanded=NULL;
	const char*value;
	variable*entry;
	size_t at=0;
	bool colon=false,use_default,split=!quoted;
	if(append_braced_special(out,expression,split)){
		if(out->failed)return;
		return;
	}
	if(expression[0]=='#'&&sh_name_ok(expression+1,strlen(expression+1))){
		append_number(
			out,(long long)strlen(sh_get_var(expression+1)),split
		);
		return;
	}
	while(expression[at]&&name_char(expression[at]))at++;
	if(at>=sizeof(name))at=sizeof(name)-1;
	memcpy(name,expression,at);
	name[at]=0;
	if(expression[at]=='#'||expression[at]=='%'){
		entry=sh_find_var(name);
		append_trimmed(out,entry?entry->value:"",expression+at,split);
		return;
	}
	if(expression[at]==':'&&strchr("-+=?",expression[at+1])){
		colon=true;
		operator=expression[at+1];
		at+=2;
	}else if(expression[at]&&strchr("-+=?",expression[at])){
		operator=expression[at++];
	}
	entry=sh_find_var(name);
	use_default=!entry||(colon&&!entry->value[0]);
	if(!operator){
		value=entry?entry->value:"";
		append(out,value,strlen(value),split);
		return;
	}
	if(operator=='+')
		expanded=use_default?strdup(""):sh_expand_word(expression+at);
	else if(use_default){
		expanded=sh_expand_word(expression+at);
		if(expanded){
			if(operator=='=')sh_set_var(name,expanded,false);
			if(operator=='?')sh_fdprintf(
				2,"sh: %s: %s\n",name,
				*expanded?expanded:"parameter is unset"
			);
		}
	}else if(!(expanded=strdup(entry->value)))out->failed=true;
	if(!expanded)out->failed=true;
	else if(!append(out,expanded,strlen(expanded),split))out->failed=true;
	free(expanded);
}

static void expand_backquote(
	output*out,const char*raw,size_t*offset,bool quoted
){
	size_t end=sh_find_backquote_end(raw,*offset);
	size_t i;
	char*script,*cursor,*value;
	if(end==(size_t)-1){
		append(out,"`",1,false);
		return;
	}
	if(!(script=malloc(end-*offset))){
		*offset=end;
		out->failed=true;
		return;
	}
	cursor=script;
	for(i=*offset+1;i<end;i++){
		char c=raw[i];
		if(c=='\\'&&i+1<end&&strchr("$`\\",raw[i+1])){
			*cursor++=raw[++i];
			continue;
		}
		if(c=='\\'&&raw[i+1]=='\n'){
			i++;
			continue;
		}
		*cursor++=c;
	}
	*cursor=0;
	if(!(value=command_substitute(script)))out->failed=true;
	else append(out,value,strlen(value),!quoted);
	free(value);
	free(script);
	*offset=end;
}

static void expand_arithmetic(
	output*out,const char*raw,size_t*offset
){
	size_t end=sh_find_arithmetic_end(raw,*offset-1);
	size_t start=*offset+2;
	char*expression,*expanded;
	char error[128];
	long long value;
	if(end==(size_t)-1||end<start+1){
		sh_fdprintf(2,"sh: arithmetic expression: missing '))'\n");
		if(!sh_interactive){
			sh_should_exit=true;
			sh_exit_status=2;
		}
		out->failed=true;
		return;
	}
	if(!(expression=strndup(raw+start,end-1-start))){
		out->failed=true;
		return;
	}
	expanded=sh_expand_word(expression);
	free(expression);
	if(!expanded){
		out->failed=true;
		return;
	}
	if(sh_arith_eval(expanded,&value,error,sizeof(error))<0){
		sh_fdprintf(
			2,"sh: arithmetic expression: %s\n",
			error[0]?error:"syntax error"
		);
		if(!sh_interactive){
			sh_should_exit=true;
			sh_exit_status=2;
		}
		out->failed=true;
	}else append_number(out,value,false);
	free(expanded);
	*offset=end;
}

// the } closing the ${ whose { is at start, skipping nested constructs
static size_t find_brace_end_depth(
	const char*raw,size_t start,unsigned int recursion
);

static size_t find_brace_end(const char*raw,size_t start){
	return find_brace_end_depth(raw,start,0);
}

static size_t find_brace_end_depth(
	const char*raw,size_t start,unsigned int recursion
){
	size_t i,end;
	int depth=1;
	for(i=start+1;raw[i];i++){
		char c=raw[i];
		if(c=='\\'&&raw[i+1]){
			i++;
		}else if(c=='\''){
			while(raw[i+1]&&raw[i+1]!='\'')i++;
			if(raw[i+1])i++;
		}else if(c=='"'){
			while(raw[++i]&&raw[i]!='"'){
				if(raw[i]=='\\'&&raw[i+1])i++;
				else if(raw[i]=='$'&&raw[i+1]=='{'){
					// a quoted } only closes a ${ opened inside the quotes
					if(recursion>=16)return (size_t)-1;
					end=find_brace_end_depth(raw,i+1,recursion+1);
					if(end==(size_t)-1)return end;
					i=end;
				}else if(raw[i]=='`'){
					end=sh_find_backquote_end(raw,i);
					if(end==(size_t)-1)return end;
					i=end;
				}else if(raw[i]=='$'&&raw[i+1]=='('){
					end=raw[i+2]=='('?sh_find_arithmetic_end(raw,i):
						sh_find_substitution_end(raw,i);
					if(end==(size_t)-1)return end;
					i=end;
				}
			}
			if(!raw[i])break;
		}else if(c=='`'){
			end=sh_find_backquote_end(raw,i);
			if(end!=(size_t)-1)i=end;
		}else if(c=='$'&&raw[i+1]=='('){
			end=raw[i+2]=='('?sh_find_arithmetic_end(raw,i):
				sh_find_substitution_end(raw,i);
			if(end!=(size_t)-1)i=end;
		}else if(c=='$'&&raw[i+1]=='{'){
			depth++;
			i++;
		}else if(c=='}'&&!--depth)return i;
	}
	return (size_t)-1;
}

static void expand_dollar(output*out,const char*raw,size_t*offset,bool quoted){
	bool split=!quoted;
	char c=raw[++*offset];
	if(!c){
		append(out,"$",1,false);
		(*offset)--;
		return;
	}
	if(c=='?')append_number(out,sh_last_status,split);
	else if(c=='$')append_number(out,sh_pid,split);
	else if(c=='!')append_number(out,sh_last_background_pid,split);
	else if(c=='#')append_number(out,sh_argc,split);
	else if(c>='0'&&c<='9'){
		const char*value=positional(c-'0');
		append(out,value,strlen(value),split);
	}else if(c=='@'||c=='*')append_all_args(out,split);
	else if(c=='('&&raw[*offset+1]=='('){
		expand_arithmetic(out,raw,offset);
	}else if(c=='('){
		size_t start=*offset+1;
		size_t end=sh_find_substitution_end(raw,*offset-1);
		char*script,*value;
		if(end==(size_t)-1){
			append(out,"$",1,false);
			(*offset)--;
			return;
		}
		if(!(script=strndup(raw+start,end-start))){
			out->failed=true;
			return;
		}
		if(!(value=command_substitute(script)))out->failed=true;
		else append(out,value,strlen(value),split);
		free(value);
		free(script);
		*offset=end;
	}else if(c=='{'){
		char expression[256];
		size_t start=++*offset;
		size_t length;
		size_t close=find_brace_end(raw,start-1);
		*offset=close==(size_t)-1?start+strlen(raw+start):close;
		if(raw[*offset]!='}'){
			append(out,raw+start-2,*offset-(start-2),false);
			(*offset)--;
			return;
		}
		length=MIN(*offset-start,sizeof(expression)-1);
		memcpy(expression,raw+start,length);
		expression[length]=0;
		append_braced(out,expression,quoted);
	}else if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'){
		char name[128];
		size_t length=0;
		const char*value;
		name[length++]=c;
		while(raw[*offset+1]&&length<sizeof(name)-1&&name_char(raw[*offset+1]))
			name[length++]=raw[++*offset];
		name[length]=0;
		value=sh_get_var(name);
		append(out,value,strlen(value),split);
	}else{
		append(out,"$",1,false);
		(*offset)--;
	}
}

static void expand_double(output*out,const char*raw,size_t*offset){
	(*offset)++;
	out->quoted=true;
	out->literal=true;
	while(raw[*offset]&&raw[*offset]!='"'&&!out->failed){
		char c=raw[*offset];
		if(c=='\\'&&raw[*offset+1]){
			char next=raw[*offset+1];
			if(next=='$'||next=='`'||next=='"'||next=='\\'){
				append(out,&next,1,false);
				*offset+=2;
				continue;
			}
			if(next=='\n'){
				*offset+=2;
				continue;
			}
		}
		if(c=='`'){
			expand_backquote(out,raw,offset,true);
			(*offset)++;
			continue;
		}
		if(c=='$'){
			expand_dollar(out,raw,offset,true);
			(*offset)++;
			continue;
		}
		append(out,&c,1,false);
		(*offset)++;
	}
	out->literal=false;
}

static char*expand_word(const char*raw,unsigned char**split,bool*quoted){
	output out={0};
	size_t i=0;
	if(raw[0]=='~'&&(raw[1]==0||raw[1]=='/')){
		const char*home=sh_get_var("HOME");
		out.literal=true;
		append(&out,home,strlen(home),false);
		out.literal=false;
		i=1;
	}
	for(;raw[i]&&!out.failed;i++){
		char c=raw[i];
		if(c=='\''){
			out.quoted=true;
			out.literal=true;
			while(raw[++i]&&raw[i]!='\''&&!out.failed){
				append(&out,raw+i,1,false);
			}
			out.literal=false;
			continue;
		}
		if(c=='"'){
			expand_double(&out,raw,&i);
			continue;
		}
		if(c=='\\'&&raw[i+1]){
			char next=raw[i+1];
			if(next=='\n')i++;
			else{
				out.literal=true;
				append(&out,&next,1,false);
				out.literal=false;
				out.quoted=true;
				i++;
			}
			continue;
		}
		if(c=='`'){
			expand_backquote(&out,raw,&i,false);
			continue;
		}
		if(c=='$'){
			expand_dollar(&out,raw,&i,false);
			continue;
		}
		append(&out,&c,1,false);
	}
	if(out.failed){
		free(out.text);
		free(out.split);
		return NULL;
	}
	if(!out.text&&!(out.text=strdup("")))return NULL;
	if(split)*split=out.split;
	else free(out.split);
	if(quoted)*quoted=out.quoted;
	return out.text;
}

char*sh_expand_parameter(const char*raw,size_t*offset){
	output out={0};
	expand_dollar(&out,raw,offset,false);
	free(out.split);
	if(out.failed){
		free(out.text);
		return NULL;
	}
	return out.text?:strdup("");
}

/*
 * Build an fnmatch pattern from a slice of an expanded word: characters
 * that came from quotes or backslashes lose their special meaning.
 */
static char*build_pattern(
	const char*text,const unsigned char*marks,size_t start,size_t end,
	bool*magic
){
	char*pattern=malloc((end-start)*2+1);
	size_t i,length=0;
	if(!pattern)return NULL;
	if(magic)*magic=false;
	for(i=start;i<end;i++){
		char c=text[i];
		if(marks[i]&MARK_LITERAL){
			if(strchr("*?[]\\",c))pattern[length++]='\\';
			pattern[length++]=c;
			continue;
		}
		if(c=='['){
			size_t at=i+1,k,k_start;
			bool negated=false;
			if(at<end&&(text[at]=='!'||text[at]=='^')&&
			   !(marks[at]&MARK_LITERAL)){
				negated=true;
				at++;
			}
			k=at;
			if(at<end&&text[at]==']'&&!(marks[at]&MARK_LITERAL))at++;
			k_start=at;
			while(at<end&&(text[at]!=']'||(marks[at]&MARK_LITERAL)))at++;
			if(at<end){
				size_t front=0,tail=0,body=0;
				char*part=malloc((at-i)*3+1);
				char*head=part,*middle,*last;
				if(!part){
					free(pattern);
					return NULL;
				}
				/*
				 * Quoted members become plain ones: the characters that
				 * would be special at their place are moved aside.
				 */
				middle=head+(at-i);
				last=middle+(at-i);
				for(;k<at;k++){
					bool lit=marks[k]&MARK_LITERAL;
					char m=text[k];
					bool range_left=lit&&strchr("-[!^",m)&&
						k+2<at&&text[k+1]=='-'&&
						!(marks[k+1]&MARK_LITERAL);
					bool range_left_close=lit&&m==']'&&
						k+2<at&&text[k+1]=='-'&&
						!(marks[k+1]&MARK_LITERAL);
					bool range_right=lit&&m==']'&&k>=k_start+2&&
						text[k-1]=='-'&&!(marks[k-1]&MARK_LITERAL);
					if(range_left_close){
						if(!memchr(head,']',front)){
							memmove(head+1,head,front);
							head[0]=']';
							front++;
						}
						memcpy(last+tail,middle,body);
						tail+=body;
						body=0;
						middle[body++]='-';
					}else if(range_left){
						/* keep quoted range endpoints in their original order */
						if(body==0&&strchr("!^",m)){
							head[front++]=']';
							middle[body++]=m;
						}
						else if(m=='-'){
							if(body){
								memcpy(last+tail,middle,body);
								tail+=body;
								body=0;
							}
							head[front++]='-';
						}else middle[body++]=m;
					}else if(range_right){
						/* ] terminates a class; use its predecessor in the range */
						if(!memchr(head,']',front)){
							memmove(head+1,head,front);
							head[0]=']';
							front++;
						}
						middle[body++]='\\';
					}else if(lit&&m==']'){
						if(!memchr(head,']',front)){
							memmove(head+1,head,front);
							head[0]=']';
							front++;
						}
					}else if(lit&&(strchr("-[",m)||(body==0&&strchr("!^",m)))){
						if(!memchr(last,m,tail))last[tail++]=m;
					}else middle[body++]=m;
				}
				/* a leading ! or ^ would negate the class: put - or [ first */
				if(!front&&!body&&!negated&&tail>1&&strchr("!^",last[0])){
					for(size_t j=1;j<tail;j++){
						if(strchr("!^",last[j]))continue;
						char swap=last[0];
						last[0]=last[j];
						last[j]=swap;
						break;
					}
				}
				if(magic)*magic=true;
				if(!front&&!body&&tail==1&&!negated)
					pattern[length++]='\\';
				else pattern[length++]='[';
				if(front||body||tail>1||negated){
					if(negated)pattern[length++]='!';
					memcpy(pattern+length,head,front);
					length+=front;
					memcpy(pattern+length,middle,body);
					length+=body;
					memcpy(pattern+length,last,tail);
					length+=tail;
					pattern[length++]=']';
				}else pattern[length++]=last[0];
				free(part);
				i=at;
				continue;
			}
		}else if(c=='*'||c=='?'){
			if(magic)*magic=true;
		}
		pattern[length++]=c;
	}
	pattern[length]=0;
	return pattern;
}

char*sh_expand_pattern(const char*raw){
	unsigned char*marks=NULL;
	char*text=expand_word(raw,&marks,NULL),*pattern;
	if(!text)return NULL;
	pattern=build_pattern(text,marks,0,strlen(text),NULL);
	free(text);
	free(marks);
	return pattern;
}

char*sh_expand_word(const char*raw){
	return expand_word(raw,NULL,NULL);
}

char*sh_expand_heredoc(const char*raw){
	output out={0};
	size_t i;
	for(i=0;raw[i]&&!out.failed;i++){
		char c=raw[i];
		if(c=='\\'&&raw[i+1]){
			char next=raw[i+1];
			if(next=='\n'){
				i++;
				continue;
			}
			if(next=='$'||next=='`'||next=='\\'){
				append(&out,&next,1,false);
				i++;
				continue;
			}
		}
		if(c=='`'){
			expand_backquote(&out,raw,&i,true);
			continue;
		}
		if(c=='$'){
			expand_dollar(&out,raw,&i,true);
			continue;
		}
		append(&out,&c,1,false);
	}
	if(out.failed){
		free(out.text);
		free(out.split);
		return NULL;
	}
	free(out.split);
	return out.text?:strdup("");
}

static int add_field(char***fields,size_t*count,size_t*capacity,
	const char*text,size_t length
){
	char**items;
	char*field;
	if(!(field=malloc(length+1)))return -1;
	memcpy(field,text,length);
	field[length]=0;
	items=sh_grow_array(*fields,capacity,*count+2,sizeof(*items));
	if(!items){
		free(field);
		return -1;
	}
	*fields=items;
	items[(*count)++]=field;
	items[*count]=NULL;
	return 0;
}

// add one split field, replacing it with its pathname matches if any
static int add_slice(
	char***fields,size_t*count,size_t*capacity,
	const char*text,const unsigned char*marks,size_t start,size_t end
){
	char*pattern;
	char**matches=NULL;
	size_t found=0,i;
	bool magic=false;
	int status;
	if(sh_noglob||start==end)
		return add_field(fields,count,capacity,text+start,end-start);
	if(!(pattern=build_pattern(text,marks,start,end,&magic)))return -1;
	if(!magic){
		free(pattern);
		return add_field(fields,count,capacity,text+start,end-start);
	}
	status=sh_glob(pattern,&matches,&found);
	free(pattern);
	if(status<0)return -1;
	if(!found)
		return add_field(fields,count,capacity,text+start,end-start);
	for(i=0;i<found;i++){
		char**items=sh_grow_array(*fields,capacity,*count+2,sizeof(*items));
		if(!items){
			while(i<found)free(matches[i++]);
			free(matches);
			return -1;
		}
		*fields=items;
		items[(*count)++]=matches[i];
		items[*count]=NULL;
	}
	free(matches);
	return 0;
}

static bool ifs_white(const char*ifs,char c){
	return strchr(ifs,c)&&(c==' '||c=='\t'||c=='\n');
}

char**sh_expand_fields(const char*raw,size_t*count){
	unsigned char*split=NULL;
	bool quoted=false;
	char*text=expand_word(raw,&split,&quoted);
	const char*ifs=" \t\n";
	char**fields=NULL;
	size_t capacity=0,length,i=0;
	variable*entry;
	*count=0;
	if(!text)return NULL;
	if((entry=sh_find_var("IFS")))ifs=entry->value;
	length=strlen(text);
	if(!*ifs){
		if(length||quoted)
			if(add_slice(&fields,count,&capacity,text,split,0,length)<0)
				goto fail;
		goto done;
	}
	if(!length){
		if(quoted&&add_field(&fields,count,&capacity,"",0)<0)goto fail;
		goto done;
	}
	while(i<length){
		size_t start,end;
		while(i<length&&(split[i]&MARK_SPLIT)&&ifs_white(ifs,text[i]))
			i++;
		if(i==length)break;
		start=i;
		while(i<length&&!((split[i]&MARK_SPLIT)&&strchr(ifs,text[i])))i++;
		end=i;
		while(end>start&&(split[end-1]&MARK_SPLIT)&&ifs_white(ifs,text[end-1]))end--;
		if(add_slice(&fields,count,&capacity,text,split,start,end)<0)
			goto fail;
		if(i==length)break;
		while(i<length&&(split[i]&MARK_SPLIT)&&ifs_white(ifs,text[i]))
			i++;
		if(i<length&&(split[i]&MARK_SPLIT)&&strchr(ifs,text[i])){
			i++;
			while(i<length&&(split[i]&MARK_SPLIT)&&ifs_white(ifs,text[i]))i++;
		}
	}
	done:
	free(split);
	free(text);
	if(!fields)fields=zalloc(sizeof(*fields));
	return fields;
	fail:
	sh_free_argv(fields);
	free(split);
	free(text);
	return NULL;
}
