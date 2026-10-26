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
		word_is(lex,"until")||word_is(lex,"for")||word_is(lex,"case");
}

static node*parse_function(lexer*lex){
	node*command=new_node(NODE_FUNCTION);
	if(!command)return NULL;
	if(!(command->name=strdup(take(lex)->text))){
		lex->error="out of memory";
		goto fail;
	}
	take(lex);
	take(lex);
	while(peek(lex)->type==TOK_NL)take(lex);
	if(!compound_start(lex)){
		lex->error="expected function body";
		goto fail;
	}
	if(!(command->a=parse_command(lex)))goto fail;
	return command;
	fail:
	sh_free_node(command);
	return NULL;
}

static bool is_redirection(tok_type type){
	return type==TOK_IN||type==TOK_OUT||type==TOK_APPEND||
		type==TOK_DUPIN||type==TOK_DUPOUT||
		type==TOK_HEREDOC||type==TOK_HEREDOC_STRIP;
}

static int append_redirection(lexer*lex,redir***tail){
	redir*entry;
	token*operator=peek(lex);
	tok_type type=operator->type;
	int io=operator->io;
	take(lex);
	if(peek(lex)->type!=TOK_WORD){
		lex->error="redirection requires a word";
		return -1;
	}
	if(!(entry=zalloc(sizeof(*entry))))return -1;
	entry->type=type==TOK_HEREDOC||type==TOK_HEREDOC_STRIP?TOK_IN:type;
	entry->fd=io>=0?io:(type==TOK_IN||type==TOK_DUPIN||
		type==TOK_HEREDOC||type==TOK_HEREDOC_STRIP?0:1);
	if(!(entry->word=strdup(take(lex)->text)))goto fail;
	if(type==TOK_HEREDOC||type==TOK_HEREDOC_STRIP){
		if(!operator->heredoc){
			lex->error="missing here-document";
			goto fail;
		}
		if(!(entry->heredoc=strdup(operator->heredoc)))goto fail;
		entry->heredoc_quoted=operator->heredoc_quoted;
	}
	**tail=entry;
	*tail=&entry->next;
	return 0;
	fail:
	free(entry->word);
	free(entry->heredoc);
	free(entry);
	return -1;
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
			char*word;
			char**words=sh_grow_array(
				command->words,&capacity,command->word_count+1,sizeof(*words)
			);
			if(!words){
				lex->error="out of memory";
				goto fail;
			}
			command->words=words;
			if(!(word=strdup(current->text))){
				lex->error="out of memory";
				goto fail;
			}
			take(lex);
			command->words[command->word_count++]=word;
			continue;
		}
		if(is_redirection(current->type)){
			if(append_redirection(lex,&tail)<0)goto fail;
			continue;
		}
		break;
	}
	if(!command->word_count&&!command->redirs){
		lex->error="expected command";
		goto fail;
	}
	return command;
	fail:
	sh_free_node(command);
	return NULL;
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
		goto fail;
	}
	if(!(command->name=strdup(peek(lex)->text))){
		lex->error="out of memory";
		goto fail;
	}
	take(lex);
	while(peek(lex)->type==TOK_NL)take(lex);
	if(word_is(lex,"in")){
		take(lex);
		while(peek(lex)->type==TOK_WORD){
			char*value;
			char**values=sh_grow_array(
				command->values,&capacity,command->value_count+1,sizeof(*values)
			);
			if(!values){
				lex->error="out of memory";
				goto fail;
			}
			command->values=values;
			if(!(value=strdup(peek(lex)->text))){
				lex->error="out of memory";
				goto fail;
			}
			take(lex);
			command->values[command->value_count++]=value;
		}
	}
	if(peek(lex)->type==TOK_SEMI||peek(lex)->type==TOK_NL)take(lex);
	while(peek(lex)->type==TOK_NL)take(lex);
	if(!word_is(lex,"do")){
		lex->error="expected do";
		goto fail;
	}
	take(lex);
	if(!(command->a=sh_parse_list(lex,done_stop,SH_ARRAY_SIZE(done_stop))))
		goto fail;
	if(!word_is(lex,"done")){
		lex->error="expected done";
		goto fail;
	}
	take(lex);
	return command;
	fail:
	sh_free_node(command);
	return NULL;
}

static node*parse_case(lexer*lex){
	const char*esac_stop[]={"esac"};
	node*command=new_node(NODE_CASE);
	size_t capacity=0;
	if(!command)return NULL;
	take(lex);
	if(peek(lex)->type!=TOK_WORD){
		lex->error="expected case word";
		goto fail;
	}
	if(!(command->name=strdup(take(lex)->text)))goto fail;
	while(peek(lex)->type==TOK_NL)take(lex);
	if(!word_is(lex,"in")){
		lex->error="expected in";
		goto fail;
	}
	take(lex);
	while(peek(lex)->type==TOK_NL)take(lex);
	while(!word_is(lex,"esac")){
		node*item;
		char**patterns_list;
		node**items;
		size_t patterns=0,pattern_capacity=0;
		if(peek(lex)->type==TOK_EOF){
			lex->error="expected esac";
			goto fail;
		}
		item=new_node(NODE_CASE_ITEM);
		if(!item)goto fail;
		if(peek(lex)->type==TOK_LP)take(lex);
		while(true){
			if(peek(lex)->type!=TOK_WORD){
				lex->error="expected case pattern";
				sh_free_node(item);
				goto fail;
			}
			patterns_list=sh_grow_array(
				item->words,&pattern_capacity,patterns+1,sizeof(*patterns_list)
			);
			if(!patterns_list){
				sh_free_node(item);
				goto fail;
			}
			item->words=patterns_list;
			if(!(item->words[patterns]=strdup(take(lex)->text))){
				sh_free_node(item);
				goto fail;
			}
			item->word_count=++patterns;
			if(peek(lex)->type!=TOK_PIPE)break;
			take(lex);
		}
		if(peek(lex)->type!=TOK_RP){
			lex->error="expected )";
			sh_free_node(item);
			goto fail;
		}
		take(lex);
		item->a=sh_parse_list(lex,esac_stop,SH_ARRAY_SIZE(esac_stop));
		items=sh_grow_array(
			command->items,&capacity,command->count+1,sizeof(*items)
		);
		if(lex->error||!items){
			sh_free_node(item);
			goto fail;
		}
		command->items=items;
		command->items[command->count++]=item;
		if(word_is(lex,"esac"))break;
		if(peek(lex)->type!=TOK_DSEMI){
			lex->error="expected ;;";
			goto fail;
		}
		take(lex);
		while(peek(lex)->type==TOK_NL)take(lex);
	}
	take(lex);
	return command;
	fail:
	sh_free_node(command);
	return NULL;
}

static node*parse_command(lexer*lex){
	if(word_is(lex,"if")){
		take(lex);
		return parse_if_tail(lex);
	}
	if(word_is(lex,"while"))return parse_loop(lex,false);
	if(word_is(lex,"until"))return parse_loop(lex,true);
	if(word_is(lex,"for"))return parse_for(lex);
	if(word_is(lex,"case"))return parse_case(lex);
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
