/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* Parse and evaluate one complete shell input. */
#include"sh.h"

int sh_eval(const char*text){
	lexer lex;
	node*command;
	int status;
	if(sh_lex(&lex,text)<0){
		sh_fdprintf(2,"sh: %s\n",lex.error?:"lexer error");
		sh_free_lexer(&lex);
		return 2;
	}
	command=sh_parse(&lex);
	if(lex.error){
		sh_fdprintf(2,"sh: %s\n",lex.error);
		sh_free_node(command);
		sh_free_lexer(&lex);
		return 2;
	}
	status=sh_execute(command,false);
	sh_last_status=status;
	sh_free_node(command);
	sh_free_lexer(&lex);
	return status;
}
