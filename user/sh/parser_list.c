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
	if(peek(lex)->type==TOK_RP||peek(lex)->type==TOK_EOF||
	   (stop_count&&peek(lex)->type==TOK_DSEMI))return true;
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

static redir*clone_redirections(const redir*source){
	redir*root=NULL;
	redir**tail=&root;
	while(source){
		redir*copy=zalloc(sizeof(*copy));
		if(!copy)goto fail;
		copy->fd=source->fd;
		copy->type=source->type;
		copy->heredoc_quoted=source->heredoc_quoted;
		if(source->word&&!(copy->word=strdup(source->word))){
			free(copy);
			goto fail;
		}
		if(source->heredoc&&!(copy->heredoc=strdup(source->heredoc))){
			free(copy->word);
			free(copy);
			goto fail;
		}
		*tail=copy;
		tail=&copy->next;
		source=source->next;
	}
	return root;
	fail:
	while(root){
		redir*next=root->next;
		free(root->word);
		free(root->heredoc);
		free(root);
		root=next;
	}
	return NULL;
}

node*sh_clone_node(const node*command){
	node*copy;
	size_t i;
	if(!command)return NULL;
	if(!(copy=zalloc(sizeof(*copy))))return NULL;
	copy->type=command->type;
	if(command->a&&!(copy->a=sh_clone_node(command->a)))goto fail;
	if(command->b&&!(copy->b=sh_clone_node(command->b)))goto fail;
	if(command->c&&!(copy->c=sh_clone_node(command->c)))goto fail;
	copy->count=command->count;
	if(copy->count){
		if(!(copy->items=zalloc(copy->count*sizeof(*copy->items))))goto fail;
		for(i=0;i<copy->count;i++)
			if(!(copy->items[i]=sh_clone_node(command->items[i])))goto fail;
	}
	copy->word_count=command->word_count;
	if(copy->word_count){
		if(!(copy->words=zalloc(copy->word_count*sizeof(*copy->words))))goto fail;
		for(i=0;i<copy->word_count;i++)
			if(!(copy->words[i]=strdup(command->words[i])))goto fail;
	}
	if(command->redirs&&!(copy->redirs=clone_redirections(command->redirs)))
		goto fail;
	if(command->name&&!(copy->name=strdup(command->name)))goto fail;
	copy->value_count=command->value_count;
	if(copy->value_count){
		if(!(copy->values=zalloc(copy->value_count*sizeof(*copy->values))))
			goto fail;
		for(i=0;i<copy->value_count;i++)
			if(!(copy->values[i]=strdup(command->values[i])))goto fail;
	}
	return copy;
	fail:
	sh_free_node(copy);
	return NULL;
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
		free(entry->heredoc);
		free(entry);
	}
	free(command->items);
	free(command->words);
	free(command->name);
	free(command->values);
	free(command);
}
