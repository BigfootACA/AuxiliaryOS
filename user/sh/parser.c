/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Recursive-descent parser and AST ownership. */
#include"sh.h"

static token*peek(lexer*lex){
	return &lex->tokens[lex->position];
}

static token*take(lexer*lex){
	return &lex->tokens[lex->position++];
}

static bool word_is(lexer*lex,const char*word){
	token*current=peek(lex);
	return current->type==TOK_WORD&&!strcmp(current->text,word);
}

static node*new_node(node_type type){
	node*command=zalloc(sizeof(*command));
	if(command)command->type=type;
	return command;
}

static node*parse_command(lexer*lex);

static bool function_start(lexer*lex){
	size_t position=lex->position;
	const char*name;
	if(position+2>=lex->count||lex->tokens[position].type!=TOK_WORD||
	   lex->tokens[position+1].type!=TOK_LP||
	   lex->tokens[position+2].type!=TOK_RP)return false;
	name=lex->tokens[position].text;
	return !strcmp(name,":")||sh_name_ok(name,strlen(name));
}

static bool compound_start(lexer*lex){
	return peek(lex)->type==TOK_LP||word_is(lex,"{")||
		word_is(lex,"if")||word_is(lex,"while")||
		word_is(lex,"until")||word_is(lex,"for");
}

static node*parse_function(lexer*lex){
	node*command=new_node(NODE_FUNCTION);
	if(!command)return NULL;
	command->name=strdup(take(lex)->text);
	take(lex);
	take(lex);
	while(peek(lex)->type==TOK_NL)take(lex);
	if(!compound_start(lex)){
		lex->error="expected function body";
		return NULL;
	}
	command->a=parse_command(lex);
	return command->a?command:NULL;
}

static bool is_redirection(tok_type type){
	return type==TOK_IN||type==TOK_OUT||type==TOK_APPEND||
		type==TOK_DUPIN||type==TOK_DUPOUT;
}

static int append_redirection(lexer*lex,redir***tail){
	redir*entry;
	tok_type type=peek(lex)->type;
	int io=peek(lex)->io;
	take(lex);
	if(peek(lex)->type!=TOK_WORD){
		lex->error="redirection requires a word";
		return -1;
	}
	if(!(entry=zalloc(sizeof(*entry))))return -1;
	entry->type=type;
	entry->fd=io>=0?io:(type==TOK_IN||type==TOK_DUPIN?0:1);
	entry->word=strdup(take(lex)->text);
	**tail=entry;
	*tail=&entry->next;
	return 0;
}

static node*parse_simple(lexer*lex){
	node*command=new_node(NODE_SIMPLE);
	redir**tail;
	size_t capacity=0;
	if(!command)return NULL;
	tail=&command->redirs;
	while(true){
		token*current=peek(lex);
		if(current->type==TOK_WORD){
			char**words=sh_grow_array(
				command->words,&capacity,command->word_count+1,sizeof(*words)
			);
			if(!words)return NULL;
			command->words=words;
			command->words[command->word_count++]=strdup(take(lex)->text);
			continue;
		}
		if(is_redirection(current->type)){
			if(append_redirection(lex,&tail)<0)return NULL;
			continue;
		}
		break;
	}
	if(!command->word_count&&!command->redirs){
		lex->error="expected command";
		return NULL;
	}
	return command;
}

static node*parse_if_tail(lexer*lex){
	const char*then_stop[]={"then"};
	const char*body_stop[]={"elif","else","fi"};
	node*command=new_node(NODE_IF);
	if(!command)return NULL;
	command->a=sh_parse_list(lex,then_stop,SH_ARRAY_SIZE(then_stop));
	if(!word_is(lex,"then")){
		lex->error="expected then";
		return NULL;
	}
	take(lex);
	command->b=sh_parse_list(lex,body_stop,SH_ARRAY_SIZE(body_stop));
	if(word_is(lex,"elif")){
		take(lex);
		command->c=parse_if_tail(lex);
		return command;
	}
	if(word_is(lex,"else")){
		const char*fi_stop[]={"fi"};
		take(lex);
		command->c=sh_parse_list(lex,fi_stop,SH_ARRAY_SIZE(fi_stop));
	}
	if(!word_is(lex,"fi")){
		lex->error="expected fi";
		return NULL;
	}
	take(lex);
	return command;
}

static node*parse_loop(lexer*lex,bool until){
	const char*do_stop[]={"do"};
	const char*done_stop[]={"done"};
	node*command=new_node(until?NODE_UNTIL:NODE_WHILE);
	if(!command)return NULL;
	take(lex);
	command->a=sh_parse_list(lex,do_stop,SH_ARRAY_SIZE(do_stop));
	if(!word_is(lex,"do")){
		lex->error="expected do";
		return NULL;
	}
	take(lex);
	command->b=sh_parse_list(lex,done_stop,SH_ARRAY_SIZE(done_stop));
	if(!word_is(lex,"done")){
		lex->error="expected done";
		return NULL;
	}
	take(lex);
	return command;
}

static node*parse_for(lexer*lex){
	const char*done_stop[]={"done"};
	node*command=new_node(NODE_FOR);
	size_t capacity=0;
	if(!command)return NULL;
	take(lex);
	if(peek(lex)->type!=TOK_WORD){
		lex->error="expected for variable";
		return NULL;
	}
	command->name=strdup(take(lex)->text);
	while(peek(lex)->type==TOK_NL)take(lex);
	if(word_is(lex,"in")){
		take(lex);
		while(peek(lex)->type==TOK_WORD){
			char**values=sh_grow_array(
				command->values,&capacity,command->value_count+1,sizeof(*values)
			);
			if(!values)return NULL;
			command->values=values;
			command->values[command->value_count++]=strdup(take(lex)->text);
		}
	}
	if(peek(lex)->type==TOK_SEMI||peek(lex)->type==TOK_NL)take(lex);
	while(peek(lex)->type==TOK_NL)take(lex);
	if(!word_is(lex,"do")){
		lex->error="expected do";
		return NULL;
	}
	take(lex);
	command->a=sh_parse_list(lex,done_stop,SH_ARRAY_SIZE(done_stop));
	if(!word_is(lex,"done")){
		lex->error="expected done";
		return NULL;
	}
	take(lex);
	return command;
}

static node*parse_command(lexer*lex){
	if(word_is(lex,"if")){
		take(lex);
		return parse_if_tail(lex);
	}
	if(word_is(lex,"while"))return parse_loop(lex,false);
	if(word_is(lex,"until"))return parse_loop(lex,true);
	if(word_is(lex,"for"))return parse_for(lex);
	if(function_start(lex))return parse_function(lex);
	if(word_is(lex,"{")){
		const char*end[]={"}"};
		node*command=new_node(NODE_GROUP);
		if(!command)return NULL;
		take(lex);
		command->a=sh_parse_list(lex,end,SH_ARRAY_SIZE(end));
		if(!word_is(lex,"}")){
			lex->error="expected }";
			return NULL;
		}
		take(lex);
		return command;
	}
	if(peek(lex)->type==TOK_LP){
		node*command=new_node(NODE_SUBSHELL);
		if(!command)return NULL;
		take(lex);
		command->a=sh_parse_list(lex,NULL,0);
		if(peek(lex)->type!=TOK_RP){
			lex->error="expected )";
			return NULL;
		}
		take(lex);
		return command;
	}
	return parse_simple(lex);
}

static int parse_trailing_redirs(lexer*lex,node*command){
	redir**tail=&command->redirs;
	while(*tail)tail=&(*tail)->next;
	while(is_redirection(peek(lex)->type))
		if(append_redirection(lex,&tail)<0)return -1;
	return 0;
}

node*sh_parse_pipeline(lexer*lex){
	bool invert=false;
	node*first,*pipeline;
	node*redir_target;
	size_t capacity=0;
	while(word_is(lex,"!")){
		take(lex);
		invert=!invert;
	}
	first=parse_command(lex);
	if(!first)return NULL;
	redir_target=first->type==NODE_FUNCTION?first->a:first;
	if(parse_trailing_redirs(lex,redir_target)<0)return NULL;
	if(peek(lex)->type!=TOK_PIPE){
		if(!invert)return first;
		pipeline=new_node(NODE_NOT);
		if(pipeline)pipeline->a=first;
		return pipeline;
	}
	pipeline=new_node(NODE_PIPE);
	if(!pipeline)return NULL;
	while(true){
		node**items=sh_grow_array(
			pipeline->items,&capacity,pipeline->count+1,sizeof(*items)
		);
		if(!items)return NULL;
		pipeline->items=items;
		pipeline->items[pipeline->count++]=first;
		if(peek(lex)->type!=TOK_PIPE)break;
		take(lex);
		first=parse_command(lex);
		if(!first)return NULL;
		redir_target=first->type==NODE_FUNCTION?first->a:first;
		if(parse_trailing_redirs(lex,redir_target)<0)return NULL;
	}
	if(invert){
		first=new_node(NODE_NOT);
		if(first)first->a=pipeline;
		return first;
	}
	return pipeline;
}
