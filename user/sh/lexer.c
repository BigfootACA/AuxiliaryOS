/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* POSIX shell tokenization. */
#include"sh.h"

static int add_token(lexer*lex,tok_type type,const char*text,size_t length,int io){
	token*entry;
	token*items=sh_grow_array(
		lex->tokens,&lex->capacity,lex->count+1,sizeof(*items)
	);
	if(!items)return -1;
	lex->tokens=items;
	entry=&lex->tokens[lex->count++];
	entry->type=type;
	entry->io=io;
	entry->text=NULL;
	if(text){
		if(!(entry->text=malloc(length+1)))return -1;
		memcpy(entry->text,text,length);
		entry->text[length]=0;
	}
	return 0;
}

static bool operator_char(char c){
	return c=='\n'||c==';'||c=='&'||c=='|'||c=='('||c==')'||c=='<'||c=='>';
}

static int add_operator(lexer*lex,const char*script,size_t*offset){
	tok_type type;
	char c=script[*offset];
	if(c=='\n')type=TOK_NL;
	else if(c==';')type=TOK_SEMI;
	else if(c=='(')type=TOK_LP;
	else if(c==')')type=TOK_RP;
	else if(c=='&')type=script[*offset+1]=='&'?TOK_AND:TOK_AMP;
	else type=script[*offset+1]=='|'?TOK_OR:TOK_PIPE;
	*offset+=(type==TOK_AND||type==TOK_OR)?2:1;
	return add_token(lex,type,NULL,0,-1);
}

static int add_redirection(lexer*lex,const char*script,size_t*offset,int io){
	bool output=script[*offset]=='>';
	tok_type type=output?TOK_OUT:TOK_IN;
	(*offset)++;
	if(script[*offset]==(output?'>':'<')){
		type=output?TOK_APPEND:TOK_IN;
		(*offset)++;
	}else if(script[*offset]=='&'){
		type=output?TOK_DUPOUT:TOK_DUPIN;
		(*offset)++;
	}
	return add_token(lex,type,NULL,0,io);
}

static int add_word(lexer*lex,const char*script,size_t*offset){
	char quote=0;
	size_t start=*offset;
	while(script[*offset]){
		char c=script[*offset];
		if(quote){
			if(c==quote){
				quote=0;
				(*offset)++;
				continue;
			}
			*offset+=(quote=='"'&&c=='\\'&&script[*offset+1])?2:1;
			continue;
		}
		if(c=='\''||c=='"'){
			quote=c;
			(*offset)++;
			continue;
		}
		if(c=='\\'&&script[*offset+1]){
			*offset+=2;
			continue;
		}
		if(c==' '||c=='\t'||c=='\r'||operator_char(c))break;
		(*offset)++;
	}
	if(quote){
		lex->error="unterminated quote";
		return -1;
	}
	if(*offset==start){
		lex->error="invalid token";
		return -1;
	}
	return add_token(lex,TOK_WORD,script+start,*offset-start,-1);
}

int sh_lex(lexer*lex,const char*script){
	size_t offset=0,start;
	memzero(lex,sizeof(*lex));
	while(script[offset]){
		int io=-1;
		while(script[offset]==' '||script[offset]=='\t'||script[offset]=='\r')
			offset++;
		if(!script[offset])break;
		if(script[offset]=='#'){
			while(script[offset]&&script[offset]!='\n')offset++;
			continue;
		}
		if(strchr("\n;&|()",script[offset])){
			if(add_operator(lex,script,&offset)<0)return -1;
			continue;
		}
		start=offset;
		while(script[offset]>='0'&&script[offset]<='9')offset++;
		if(offset>start&&(script[offset]=='<'||script[offset]=='>'))
			io=atoi(script+start);
		else offset=start;
		if(script[offset]=='<'||script[offset]=='>'){
			if(add_redirection(lex,script,&offset,io)<0)return -1;
			continue;
		}
		if(add_word(lex,script,&offset)<0)return -1;
	}
	return add_token(lex,TOK_EOF,NULL,0,-1);
}

void sh_free_lexer(lexer*lex){
	size_t i;
	for(i=0;i<lex->count;i++)free(lex->tokens[i].text);
	free(lex->tokens);
}
