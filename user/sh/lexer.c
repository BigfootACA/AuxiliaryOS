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
	memzero(entry,sizeof(*entry));
	entry->type=type;
	entry->io=io;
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

static int scan_single(const char*script,size_t*offset){
	(*offset)++;
	while(script[*offset]&&script[*offset]!='\'')(*offset)++;
	if(!script[*offset])return -1;
	(*offset)++;
	return 0;
}

static int scan_backquote(const char*script,size_t*offset);
static int scan_substitution(const char*script,size_t*offset);
static int scan_arithmetic(const char*script,size_t*offset);

static int scan_arithmetic(const char*script,size_t*offset){
	size_t at=*offset;
	int depth=0;
	if(script[at]!='$'||script[at+1]!='('||script[at+2]!='(')return -1;
	at+=3;
	while(script[at]){
		char c=script[at];
		if(c=='\\'&&script[at+1]){
			at+=2;
			continue;
		}
		if(c=='\''){
			if(scan_single(script,&at)<0)return -1;
			continue;
		}
		if(c=='"'){
			bool closed=false;
			at++;
			while(script[at]){
				if(script[at]=='\\'&&script[at+1]){
					at+=2;
					continue;
				}
				if(script[at]=='"'){
					at++;
					closed=true;
					break;
				}
				if(script[at]=='`'){
					if(scan_backquote(script,&at)<0)return -1;
					continue;
				}
				if(script[at]=='$'&&script[at+1]=='('){
					if(script[at+2]=='('){
						if(scan_arithmetic(script,&at)<0)return -1;
					}else if(scan_substitution(script,&at)<0)return -1;
					continue;
				}
				at++;
			}
			if(!closed)return -1;
			continue;
		}
		if(c=='`'){
			if(scan_backquote(script,&at)<0)return -1;
			continue;
		}
		if(c=='$'&&script[at+1]=='('){
			if(script[at+2]=='('){
				if(scan_arithmetic(script,&at)<0)return -1;
			}else if(scan_substitution(script,&at)<0)return -1;
			continue;
		}
		if(c=='(')depth++;
		else if(c==')'){
			if(depth)depth--;
			else if(script[at+1]==')'){
				*offset=at+2;
				return 0;
			}else return -1;
		}
		at++;
	}
	return -1;
}

static int scan_substitution(const char*script,size_t*offset){
	int depth=1;
	*offset+=2;
	while(script[*offset]){
		char c=script[*offset];
		if(c=='\\'&&script[*offset+1]){
			*offset+=2;
			continue;
		}
		if(c=='\''){
			if(scan_single(script,offset)<0)return -1;
			continue;
		}
		if(c=='"'){
			size_t start=*offset;
			bool closed=false;
			(*offset)++;
			while(script[*offset]){
				if(script[*offset]=='\\'&&script[*offset+1]){
					*offset+=2;
					continue;
				}
				if(script[*offset]=='"'){
					(*offset)++;
					closed=true;
					break;
				}
				if(script[*offset]=='`'){
					if(scan_backquote(script,offset)<0)return -1;
					continue;
				}
				if(script[*offset]=='$'&&script[*offset+1]=='('){
					if(script[*offset+2]=='('){
						if(scan_arithmetic(script,offset)<0)return -1;
					}else if(scan_substitution(script,offset)<0)return -1;
					continue;
				}
				(*offset)++;
			}
			if(!closed||*offset==start+1)return -1;
			continue;
		}
		if(c=='`'){
			if(scan_backquote(script,offset)<0)return -1;
			continue;
		}
		if(c=='$'&&script[*offset+1]=='('){
			if(script[*offset+2]=='('){
				if(scan_arithmetic(script,offset)<0)return -1;
			}else if(scan_substitution(script,offset)<0)return -1;
			continue;
		}
		if(c=='(')depth++;
		else if(c==')'&&!--depth){
			(*offset)++;
			return 0;
		}
		(*offset)++;
	}
	return -1;
}

static int scan_backquote(const char*script,size_t*offset){
	(*offset)++;
	while(script[*offset]){
		if(script[*offset]=='\\'&&script[*offset+1]){
			*offset+=2;
			continue;
		}
		if(script[*offset]=='`'){
			(*offset)++;
			return 0;
		}
		(*offset)++;
	}
	return -1;
}

static int scan_word(const char*script,size_t*offset){
	while(script[*offset]){
		char c=script[*offset];
		if(c=='\\'&&script[*offset+1]){
			*offset+=2;
			continue;
		}
		if(c=='\''){
			if(scan_single(script,offset)<0)return -1;
			continue;
		}
		if(c=='"'){
			size_t start=*offset;
			bool closed=false;
			(*offset)++;
			while(script[*offset]){
				if(script[*offset]=='\\'&&script[*offset+1]){
					*offset+=2;
					continue;
				}
				if(script[*offset]=='"'){
					(*offset)++;
					closed=true;
					break;
				}
				if(script[*offset]=='`'){
					if(scan_backquote(script,offset)<0)return -1;
					continue;
				}
				if(script[*offset]=='$'&&script[*offset+1]=='('){
					if(script[*offset+2]=='('){
						if(scan_arithmetic(script,offset)<0)return -1;
					}else if(scan_substitution(script,offset)<0)return -1;
					continue;
				}
				(*offset)++;
			}
			if(!closed||*offset==start+1)return -1;
			continue;
		}
		if(c=='`'){
			if(scan_backquote(script,offset)<0)return -1;
			continue;
		}
		if(c=='$'&&script[*offset+1]=='('){
			if(script[*offset+2]=='('){
				if(scan_arithmetic(script,offset)<0)return -1;
			}else if(scan_substitution(script,offset)<0)return -1;
			continue;
		}
		if(c==' '||c=='\t'||c=='\r'||operator_char(c))break;
		(*offset)++;
	}
	return 0;
}

size_t sh_find_substitution_end(const char*script,size_t offset){
	if(scan_substitution(script,&offset)<0)return (size_t)-1;
	return offset-1;
}

size_t sh_find_arithmetic_end(const char*script,size_t offset){
	if(scan_arithmetic(script,&offset)<0)return (size_t)-1;
	return offset-1;
}

size_t sh_find_backquote_end(const char*script,size_t offset){
	if(scan_backquote(script,&offset)<0)return (size_t)-1;
	return offset-1;
}

static int add_operator(lexer*lex,const char*script,size_t*offset){
	tok_type type;
	char c=script[*offset];
	if(c=='\n')type=TOK_NL;
	else if(c==';')type=script[*offset+1]==';'?TOK_DSEMI:TOK_SEMI;
	else if(c=='(')type=TOK_LP;
	else if(c==')')type=TOK_RP;
	else if(c=='&')type=script[*offset+1]=='&'?TOK_AND:TOK_AMP;
	else type=script[*offset+1]=='|'?TOK_OR:TOK_PIPE;
	*offset+=type==TOK_DSEMI||type==TOK_AND||type==TOK_OR?2:1;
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
	size_t start=*offset;
	if(scan_word(script,offset)<0){
		lex->error="unterminated quote or substitution";
		return -1;
	}
	if(*offset==start){
		lex->error="invalid token";
		return -1;
	}
	return add_token(lex,TOK_WORD,script+start,*offset-start,-1);
}

typedef struct heredoc_pending{
	size_t token;
	char*delimiter;
	bool strip;
}heredoc_pending;

static bool append_char(char**text,size_t*length,size_t*capacity,char c){
	char*next=sh_grow_array(*text,capacity,*length+2,sizeof(char));
	if(!next)return false;
	*text=next;
	(*text)[(*length)++]=c;
	return true;
}

static char*heredoc_delimiter(const char*raw,bool*quoted){
	char*text=NULL;
	size_t length=0,capacity=0;
	char quote=0;
	size_t i;
	for(i=0;raw[i];i++){
		char c=raw[i];
		if(quote){
			if(c==quote){
				quote=0;
				continue;
			}
			if(quote=='"'&&c=='\\'&&raw[i+1]){
				char next=raw[++i];
				if(next=='\n')continue;
				if(next=='$'||next=='`'||next=='"'||next=='\\'){
					if(!append_char(&text,&length,&capacity,next))goto fail;
					continue;
				}
				if(!append_char(&text,&length,&capacity,c))goto fail;
				if(!append_char(&text,&length,&capacity,next))goto fail;
				continue;
			}
			if(!append_char(&text,&length,&capacity,c))goto fail;
			continue;
		}
		if(c=='\''||c=='"'){
			quote=c;
			*quoted=true;
		}else if(c=='\\'&&raw[i+1]){
			*quoted=true;
			if(raw[++i]!='\n')
				if(!append_char(&text,&length,&capacity,raw[i]))goto fail;
		}else if(!append_char(&text,&length,&capacity,c))goto fail;
	}
	if(text)text[length]=0;
	return text?:strdup("");
	fail:
	free(text);
	return NULL;
}

static int read_heredoc(
	const char*script,size_t*offset,const char*delimiter,bool strip,
	char**result
){
	char*body=NULL;
	char*next;
	size_t used=0,capacity=0,length=strlen(delimiter);
	*result=NULL;
	while(script[*offset]){
		const char*line=script+*offset;
		const char*end=line;
		size_t line_length,text_length;
		while(*end&&*end!='\n')end++;
		line_length=(size_t)(end-line);
		if(strip)while(line_length&&*line=='\t')line++,line_length--;
		if(line_length==length&&!memcmp(line,delimiter,length)){
			*offset=(size_t)(end-script);
			if(script[*offset]=='\n')(*offset)++;
			if(!body&&!(body=strdup("")))goto fail;
			body[used]=0;
			*result=body;
			return 0;
		}
		text_length=(size_t)(end-line);
		next=sh_grow_array(body,&capacity,used+text_length+2,sizeof(char));
		if(!next)goto fail;
		body=next;
		memcpy(body+used,line,text_length);
		used+=text_length;
		if(*end)body[used++]='\n';
		*offset=(size_t)(end-script);
		if(script[*offset]=='\n')(*offset)++;
	}
	return 1;
	fail:
	free(body);
	return -1;
}

static int add_heredoc(
	lexer*lex,const char*script,size_t*offset,int io,heredoc_pending**queue,
	size_t*count,size_t*capacity
){
	bool strip=script[*offset+2]=='-';
	size_t token,start;
	heredoc_pending*items;
	char*raw,*delimiter;
	bool quoted=false;
	if(add_token(
		lex,strip?TOK_HEREDOC_STRIP:TOK_HEREDOC,NULL,0,io
	)<0)return -1;
	token=lex->count-1;
	*offset+=strip?3:2;
	while(script[*offset]==' '||script[*offset]=='\t')*offset+=1;
	start=*offset;
	if(scan_word(script,offset)<0||*offset==start){
		lex->error="here-document requires a delimiter";
		return -1;
	}
	raw=strndup(script+start,*offset-start);
	if(!raw)return -1;
	delimiter=heredoc_delimiter(raw,&quoted);
	free(raw);
	if(!delimiter)return -1;
	if(add_token(lex,TOK_WORD,script+start,*offset-start,-1)<0){
		free(delimiter);
		return -1;
	}
	lex->tokens[token].heredoc_quoted=quoted;
	items=sh_grow_array(*queue,capacity,*count+1,sizeof(*items));
	if(!items){
		free(delimiter);
		return -1;
	}
	*queue=items;
	items[*count].token=token;
	items[*count].delimiter=delimiter;
	items[*count].strip=strip;
	(*count)++;
	return 0;
}

int sh_lex(lexer*lex,const char*script){
	size_t offset=0,start;
	heredoc_pending*queue=NULL;
	size_t queue_count=0,queue_capacity=0,i;
	int result=-1;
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
		start=offset;
		while(script[offset]>='0'&&script[offset]<='9')offset++;
		if(offset>start&&(script[offset]=='<'||script[offset]=='>'))
			io=atoi(script+start);
		else offset=start;
		if(script[offset]=='<'&&script[offset+1]=='<'){
			if(add_heredoc(
				lex,script,&offset,io,&queue,&queue_count,&queue_capacity
			)<0)goto done;
			continue;
		}
		if(script[offset]=='<'||script[offset]=='>'){
			if(add_redirection(lex,script,&offset,io)<0)goto done;
			continue;
		}
		if(strchr("\n;&|()",script[offset])){
			bool newline=script[offset]=='\n';
			if(add_operator(lex,script,&offset)<0)goto done;
			if(newline)for(i=0;i<queue_count;i++){
				token*entry=&lex->tokens[queue[i].token];
				int error=read_heredoc(
					script,&offset,queue[i].delimiter,
					queue[i].strip,&entry->heredoc
				);
				if(error<0){
					lex->error="out of memory";
					goto done;
				}
				if(error>0){
					lex->error="unterminated here-document";
					goto done;
				}
			}
			if(newline)for(i=0;i<queue_count;i++)
				free(queue[i].delimiter);
			if(newline)queue_count=0;
			continue;
		}
		if(add_word(lex,script,&offset)<0)goto done;
	}
	if(queue_count){
		lex->error="unterminated here-document";
		goto done;
	}
	result=add_token(lex,TOK_EOF,NULL,0,-1);
	done:
	for(i=0;i<queue_count;i++)free(queue[i].delimiter);
	free(queue);
	return result;
}

void sh_free_lexer(lexer*lex){
	size_t i;
	for(i=0;i<lex->count;i++){
		free(lex->tokens[i].text);
		free(lex->tokens[i].heredoc);
	}
	free(lex->tokens);
}
