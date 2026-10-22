/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Shell word and parameter expansion. */
#include"sh.h"

typedef struct output{
	char*text;
	size_t length;
	size_t capacity;
}output;

static void append(output*out,const char*text,size_t length){
	char*next=sh_grow_array(
		out->text,&out->capacity,out->length+length+1,sizeof(char)
	);
	if(!next)return;
	out->text=next;
	memcpy(out->text+out->length,text,length);
	out->length+=length;
	out->text[out->length]=0;
}

static void append_number(output*out,long long value){
	char text[32];
	snprintf(text,sizeof(text),"%lld",value);
	append(out,text,strlen(text));
}

static const char*positional(int index){
	if(index==0)return sh_get_var("0");
	if(index>0&&index<=sh_argc)return sh_argv[index-1];
	return "";
}

static void append_all_args(output*out){
	int i;
	for(i=0;i<sh_argc;i++){
		if(i)append(out," ",1);
		append(out,sh_argv[i],strlen(sh_argv[i]));
	}
}

static bool name_char(char c){
	return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||
		(c>='0'&&c<='9')||c=='_';
}

static bool append_braced_special(output*out,const char*expression){
	if(!strcmp(expression,"?"))append_number(out,sh_last_status);
	else if(!strcmp(expression,"$"))append_number(out,sh_pid);
	else if(!strcmp(expression,"!"))append_number(out,sh_last_background_pid);
	else if(!strcmp(expression,"#"))append_number(out,sh_argc);
	else if(expression[0]>='0'&&expression[0]<='9'&&!expression[1]){
		const char*value=positional(expression[0]-'0');
		append(out,value,strlen(value));
	}else return false;
	return true;
}

static void append_braced(output*out,const char*expression){
	char name[128];
	char operator=0;
	char*expanded=NULL;
	const char*value;
	variable*entry;
	size_t at=0;
	bool colon=false,use_default;
	if(append_braced_special(out,expression))return;
	if(expression[0]=='#'&&sh_name_ok(expression+1,strlen(expression+1))){
		append_number(out,(long long)strlen(sh_get_var(expression+1)));
		return;
	}
	while(expression[at]&&name_char(expression[at]))at++;
	if(at>=sizeof(name))at=sizeof(name)-1;
	memcpy(name,expression,at);
	name[at]=0;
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
		append(out,value,strlen(value));
		return;
	}
	if(operator=='+')
		expanded=use_default?strdup(""):sh_expand_word(expression+at);
	else if(use_default){
		expanded=sh_expand_word(expression+at);
		if(operator=='=')sh_set_var(name,expanded,false);
		if(operator=='?')sh_fdprintf(
			2,"sh: %s: %s\n",name,*expanded?expanded:"parameter is unset"
		);
	}else expanded=strdup(entry->value);
	if(expanded){
		append(out,expanded,strlen(expanded));
		free(expanded);
	}
}

static void expand_dollar(output*out,const char*raw,size_t*offset){
	char c=raw[++*offset];
	if(!c){
		append(out,"$",1);
		(*offset)--;
		return;
	}
	if(c=='?')append_number(out,sh_last_status);
	else if(c=='$')append_number(out,sh_pid);
	else if(c=='!')append_number(out,sh_last_background_pid);
	else if(c=='#')append_number(out,sh_argc);
	else if(c>='0'&&c<='9'){
		const char*value=positional(c-'0');
		append(out,value,strlen(value));
	}else if(c=='@'||c=='*')append_all_args(out);
	else if(c=='{'){
		char expression[256];
		size_t start=++*offset;
		size_t length;
		while(raw[*offset]&&raw[*offset]!='}')(*offset)++;
		if(raw[*offset]!='}'){
			/*
			 * Never closed: the rest as it is, "${" and all, and the offset
			 * left on its last character, which the caller steps past, not
			 * on the end it would step over and read on beyond.
			 */
			append(out,raw+start-2,*offset-(start-2));
			(*offset)--;
			return;
		}
		length=MIN(*offset-start,sizeof(expression)-1);
		memcpy(expression,raw+start,length);
		expression[length]=0;
		append_braced(out,expression);
	}else if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'){
		char name[128];
		size_t length=0;
		const char*value;
		name[length++]=c;
		while(raw[*offset+1]&&length<sizeof(name)-1&&name_char(raw[*offset+1]))
			name[length++]=raw[++*offset];
		name[length]=0;
		value=sh_get_var(name);
		append(out,value,strlen(value));
	}else{
		append(out,"$",1);
		(*offset)--;
	}
}

char*sh_expand_parameter(const char*raw,size_t*offset){
	output out={0};
	expand_dollar(&out,raw,offset);
	return out.text?out.text:strdup("");
}

char*sh_expand_word(const char*raw){
	output out={0};
	size_t i=0;
	char quote=0;
	if(raw[0]=='~'&&(raw[1]==0||raw[1]=='/')){
		const char*home=sh_get_var("HOME");
		append(&out,home,strlen(home));
		i=1;
	}
	for(;raw[i];i++){
		char c=raw[i];
		if(quote=='\''){
			if(c=='\'')quote=0;
			else append(&out,&c,1);
			continue;
		}
		if(c=='\''&&!quote){
			quote=c;
			continue;
		}
		if(c=='"'){
			quote=quote?0:'"';
			continue;
		}
		if(c=='\\'&&raw[i+1]){
			c=raw[++i];
			append(&out,&c,1);
			continue;
		}
		if(c=='$')expand_dollar(&out,raw,&i);
		else append(&out,&c,1);
	}
	return out.text?:strdup("");
}
