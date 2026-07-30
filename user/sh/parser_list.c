/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* List grammar, AST cleanup and top-level parse entry. */
#include"sh.h"

static token*peek(lexer*lex){
	return &lex->tokens[lex->position];
}

static token*take(lexer*lex){
	return &lex->tokens[lex->position++];
}

static node*new_node(node_type type){
	node*command=zalloc(sizeof(*command));
	if(command)command->type=type;
	return command;
}

static bool word_is(lexer*lex,const char*word){
	token*current=peek(lex);
	return current->type==TOK_WORD&&!strcmp(current->text,word);
}

static bool stopped_at(lexer*lex,const char**stop,size_t stop_count){
	size_t i;
	if(peek(lex)->type==TOK_RP||peek(lex)->type==TOK_EOF)return true;
	for(i=0;i<stop_count;i++)if(word_is(lex,stop[i]))return true;
	return false;
}

static node*parse_and_or(lexer*lex){
	node*left=sh_parse_pipeline(lex);
	if(!left)return NULL;
	while(peek(lex)->type==TOK_AND||peek(lex)->type==TOK_OR){
		tok_type operator=take(lex)->type;
		node*right=sh_parse_pipeline(lex);
		node*combined=new_node(operator==TOK_AND?NODE_AND:NODE_OR);
		if(!right||!combined)return NULL;
		combined->a=left;
		combined->b=right;
		left=combined;
	}
	return left;
}

node*sh_parse_list(lexer*lex,const char**stop,size_t stop_count){
	node*root=NULL;
	while(peek(lex)->type==TOK_NL)take(lex);
	while(!stopped_at(lex,stop,stop_count)){
		bool asynchronous=false;
		node*command=parse_and_or(lex);
		node*combined;
		if(!command)return NULL;
		if(peek(lex)->type==TOK_AMP){
			take(lex);
			combined=new_node(NODE_BG);
			if(!combined)return NULL;
			combined->a=command;
			command=combined;
			asynchronous=true;
		}
		if(root){
			combined=new_node(NODE_SEQ);
			if(!combined)return NULL;
			combined->a=root;
			combined->b=command;
			root=combined;
		}else root=command;
		if(asynchronous){
			while(peek(lex)->type==TOK_NL)take(lex);
			continue;
		}
		if(peek(lex)->type==TOK_SEMI||peek(lex)->type==TOK_NL){
			take(lex);
			while(peek(lex)->type==TOK_NL)take(lex);
			continue;
		}
		if(!stopped_at(lex,stop,stop_count)){
			lex->error="expected command separator";
			return NULL;
		}
	}
	return root;
}

node*sh_parse(lexer*lex){
	return sh_parse_list(lex,NULL,0);
}

void sh_free_node(node*command){
	redir*entry,*next;
	size_t i;
	if(!command)return;
	sh_free_node(command->a);
	sh_free_node(command->b);
	sh_free_node(command->c);
	for(i=0;i<command->count;i++)sh_free_node(command->items[i]);
	for(i=0;i<command->word_count;i++)free(command->words[i]);
	for(i=0;i<command->value_count;i++)free(command->values[i]);
	for(entry=command->redirs;entry;entry=next){
		next=entry->next;
		free(entry->word);
		free(entry);
	}
	free(command->items);
	free(command->words);
	free(command->name);
	free(command->values);
	free(command);
}
