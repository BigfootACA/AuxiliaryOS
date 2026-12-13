/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* POSIX shell pattern matching with quote marks kept beside the word. */
#include"sh.h"
#include<ctype.h>

#define SH_PATTERN_LITERAL 2

typedef enum pattern_atom_kind{
	PATTERN_CHAR,
	PATTERN_CLASS,
	PATTERN_COLLATING,
	PATTERN_EQUIVALENCE,
}pattern_atom_kind;

typedef struct pattern_atom{
	pattern_atom_kind kind;
	unsigned char value;
	const char*name;
	size_t length;
	size_t next;
}pattern_atom;

static bool pattern_quoted(const unsigned char*marks,size_t at){
	return marks&&(marks[at]&SH_PATTERN_LITERAL)!=0;
}

static bool pattern_special_at(
	const char*text,const unsigned char*marks,size_t at,size_t end,
	pattern_atom*atom
){
	char delimiter;
	size_t i,begin;
	if(at+2>=end||text[at]!='['||pattern_quoted(marks,at)||
		pattern_quoted(marks,at+1))return false;
	delimiter=text[at+1];
	if(delimiter!=':'&&delimiter!='.'&&delimiter!='=')return false;
	begin=at+2;
	for(i=begin;i+1<end;i++)if(text[i]==delimiter&&text[i+1]==']'&&
		!pattern_quoted(marks,i)&&!pattern_quoted(marks,i+1)){
		atom->kind=delimiter==':'?PATTERN_CLASS:
			delimiter=='.'?PATTERN_COLLATING:PATTERN_EQUIVALENCE;
		atom->name=text+begin;
		atom->length=i-begin;
		atom->next=i+2;
		return true;
	}
	return false;
}

static bool pattern_atom_at(
	const char*text,const unsigned char*marks,size_t at,size_t end,
	pattern_atom*atom
){
	if(at>=end)return false;
	if(pattern_special_at(text,marks,at,end,atom))return true;
	atom->kind=PATTERN_CHAR;
	atom->value=(unsigned char)text[at];
	atom->name=NULL;
	atom->length=0;
	atom->next=at+1;
	return true;
}

/* Find an outer bracket close, skipping POSIX class/collating elements. */
static bool pattern_class_bounds(
	const char*text,const unsigned char*marks,size_t start,size_t end,
	size_t*close
){
	size_t at=start+1;
	bool member=false;
	if(start>=end||text[start]!='['||pattern_quoted(marks,start))return false;
	if(at<end&&!pattern_quoted(marks,at)&&
		(text[at]=='!'||text[at]=='^'))at++;
	if(at<end&&text[at]==']'&&!pattern_quoted(marks,at)){
		member=true;
		at++;
	}
	while(at<end){
		pattern_atom atom;
		if(text[at]==']'&&!pattern_quoted(marks,at)){
			if(!member)return false;
			*close=at;
			return true;
		}
		if(!pattern_atom_at(text,marks,at,end,&atom))break;
		member=true;
		at=atom.next;
	}
	return false;
}

static bool pattern_class_char(const char*name,size_t length,unsigned char c){
	if(length==5&&!strncmp(name,"alpha",5))return isalpha(c)!=0;
	if(length==5&&!strncmp(name,"digit",5))return isdigit(c)!=0;
	if(length==5&&!strncmp(name,"alnum",5))return isalnum(c)!=0;
	if(length==5&&!strncmp(name,"lower",5))return islower(c)!=0;
	if(length==5&&!strncmp(name,"upper",5))return isupper(c)!=0;
	if(length==5&&!strncmp(name,"blank",5))return c==' '||c=='\t';
	if(length==5&&!strncmp(name,"space",5))return isspace(c)!=0;
	if(length==5&&!strncmp(name,"cntrl",5))return iscntrl(c)!=0;
	if(length==5&&!strncmp(name,"punct",5))return ispunct(c)!=0;
	if(length==5&&!strncmp(name,"print",5))return isprint(c)!=0;
	if(length==5&&!strncmp(name,"graph",5))return isgraph(c)!=0;
	if(length==6&&!strncmp(name,"xdigit",6))return isxdigit(c)!=0;
	return false;
}

static bool pattern_atom_match(const pattern_atom*atom,unsigned char value){
	switch(atom->kind){
	case PATTERN_CHAR:return atom->value==value;
	case PATTERN_CLASS:return pattern_class_char(atom->name,atom->length,value);
	case PATTERN_COLLATING:
	case PATTERN_EQUIVALENCE:
		return atom->length==1&&(unsigned char)atom->name[0]==value;
	}
	return false;
}

static bool pattern_atom_endpoint(
	const pattern_atom*atom,unsigned char*value
){
	if(atom->kind==PATTERN_CHAR){
		*value=atom->value;
		return true;
	}
	if(atom->kind==PATTERN_COLLATING&&atom->length==1){
		*value=(unsigned char)atom->name[0];
		return true;
	}
	return false;
}

static bool pattern_class_match(
	const char*text,const unsigned char*marks,size_t start,size_t close,
	unsigned char value
){
	size_t at=start;
	bool negated=false,matched=false;
	if(at<close&&!pattern_quoted(marks,at)&&
		(text[at]=='!'||text[at]=='^')){
		negated=true;
		at++;
	}
	while(at<close){
		pattern_atom first,right;
		unsigned char left_value,right_value;
		if(!pattern_atom_at(text,marks,at,close,&first))break;
		if(first.next<close&&text[first.next]=='-'&&
			!pattern_quoted(marks,first.next)&&first.next+1<close&&
			pattern_atom_at(text,marks,first.next+1,close,&right)&&
			pattern_atom_endpoint(&first,&left_value)&&
			pattern_atom_endpoint(&right,&right_value)){
			if(value>=left_value&&value<=right_value)matched=true;
			at=right.next;
			continue;
		}
		if(pattern_atom_match(&first,value))matched=true;
		at=first.next;
	}
	return negated?!matched:matched;
}

static bool pattern_match_here(
	const char*text,const unsigned char*marks,size_t end,
	const char*value,size_t pi,size_t vi
){
	while(pi<end){
		char c=text[pi];
		bool quoted=pattern_quoted(marks,pi);
		if(!quoted&&c=='*'){
			do pi++;while(pi<end&&text[pi]=='*'&&
				!pattern_quoted(marks,pi));
			if(pi==end)return true;
			for(size_t at=vi;;at++){
				if(pattern_match_here(text,marks,end,value,pi,at))return true;
				if(!value[at])break;
			}
			return false;
		}
		if(!quoted&&c=='['){
			size_t close;
			if(pattern_class_bounds(text,marks,pi,end,&close)){
				if(!value[vi]||!pattern_class_match(text,marks,pi+1,close,
					(unsigned char)value[vi]))return false;
				pi=close+1;
				vi++;
				continue;
			}
		}
		if(!value[vi])return false;
		if(!quoted&&c=='?'){
			pi++;
			vi++;
			continue;
		}
		if((unsigned char)c!=(unsigned char)value[vi])return false;
		pi++;
		vi++;
	}
	return value[vi]==0;
}

bool sh_pattern_match(
	const char*text,const unsigned char*marks,size_t start,size_t end,
	const char*value
){
	return text&&value&&start<=end&&pattern_match_here(
		text,marks,end,value,start,0
	);
}

bool sh_pattern_has_magic(
	const char*text,const unsigned char*marks,size_t start,size_t end
){
	size_t at=start;
	if(!text)return false;
	while(at<end){
		if(!pattern_quoted(marks,at)&&(text[at]=='*'||text[at]=='?'))return true;
		if(!pattern_quoted(marks,at)&&text[at]=='['){
			size_t close;
			if(pattern_class_bounds(text,marks,at,end,&close))return true;
		}
		at++;
	}
	return false;
}

/* A leading dot is special in pathname expansion even when a class includes it. */
bool sh_pattern_starts_dot(
	const char*text,const unsigned char*marks,size_t start,size_t end
){
	(void)marks;
	(void)end;
	return text&&start<end&&text[start]=='.';
}
