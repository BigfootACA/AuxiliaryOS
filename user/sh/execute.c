/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* AST execution, process creation and pipelines. */
#include"sh.h"

enum loop_control{
	LOOP_CONTROL_NONE,
	LOOP_CONTROL_BREAK,
	LOOP_CONTROL_CONTINUE,
	LOOP_CONTROL_PROPAGATE,
};

static enum loop_control loop_control(void){
	sh_flow_kind flow=sh_flow;
	if(flow==SH_FLOW_NONE)return LOOP_CONTROL_NONE;
	if(sh_flow_level>1&&sh_loop_depth>1){
		sh_flow_level--;
		return LOOP_CONTROL_PROPAGATE;
	}
	sh_flow=SH_FLOW_NONE;
	sh_flow_level=0;
	return flow==SH_FLOW_BREAK?
		LOOP_CONTROL_BREAK:LOOP_CONTROL_CONTINUE;
}

static int run_function(shell_function*function,int argc,char**argv){
	char**saved_argv=sh_argv;
	int saved_argc=sh_argc;
	node*body=sh_clone_node(function->body);
	int status;
	if(!body)return 1;
	sh_argv=NULL;
	sh_argc=0;
	if(sh_set_positional(argc>1?argc-1:0,argc>1?argv+1:NULL)<0){
		sh_argv=saved_argv;
		sh_argc=saved_argc;
		sh_free_node(body);
		return 1;
	}
	status=sh_execute(body,false);
	sh_free_argv(sh_argv);
	sh_argv=saved_argv;
	sh_argc=saved_argc;
	sh_free_node(body);
	return status;
}

static int run_simple_child(node*command,char**argv,size_t argc,size_t assignments){
	bool found=false;
	shell_function*function;
	char**env;
	int error,status;
	sh_apply_assignments(argv,assignments,true);
	if(sh_apply_redirs(command->redirs,NULL)<0)return 1;
	if(argc==assignments)return sh_subst_ran?sh_subst_status:0;
	if((function=sh_find_function(argv[assignments])))
		return run_function(
			function,(int)(argc-assignments),argv+assignments
		);
	status=sh_builtin(
		(int)(argc-assignments),argv+assignments,sh_in_subshell,&found
	);
	if(found)return status;
	env=sh_build_env();
	sh_exec_external(argv[assignments],argv+assignments,env);
	error=errno;
	sh_fdprintf(2,"sh: %s: %s\n",argv[assignments],strerror(error));
	sh_free_env(env);
	return error==ENOENT?127:126;
}

static int run_parent_builtin(
	node*command,char**argv,size_t argc,size_t assignments
){
	bool found=false;
	shell_function*function;
	int saved[10];
	int status;
	int i;
	for(i=0;i<10;i++)saved[i]=SH_FD_UNSAVED;
	sh_apply_assignments(argv,assignments,false);
	if(sh_apply_redirs(command->redirs,saved)<0)status=1;
	else if(argc==assignments)status=sh_subst_ran?sh_subst_status:0;
	else if((function=sh_find_function(argv[assignments])))
		status=run_function(
			function,(int)(argc-assignments),argv+assignments
		);
	else status=sh_builtin(
		(int)(argc-assignments),argv+assignments,sh_in_subshell,&found
	);
	sh_restore_redirs(saved);
	return status;
}

static int parent_setpgid(pid_t pid,pid_t pgid){
	if(setpgid(pid,pgid)==0||errno==EACCES||errno==ESRCH)return 0;
	return -1;
}

static int fail_children(const char*operation,const pid_t*children,size_t count){
	int error=errno;

	sh_terminate_children(children,count);
	sh_fdprintf(2,"sh: %s: %s\n",operation,strerror(error));
	errno=error;
	return 1;
}

static int run_simple(node*command,bool child){
	size_t argc,assignments;
	char**argv=sh_expand_argv(command,&argc,&assignments);
	shell_function*function;
	pid_t pid;
	int status;
	if(!argv)return 1;
	if(argc==assignments){
		status=child?run_simple_child(command,argv,argc,assignments):
			run_parent_builtin(command,argv,argc,assignments);
		sh_free_argv(argv);
		return status;
	}
	if(child){
		status=run_simple_child(command,argv,argc,assignments);
		sh_free_argv(argv);
		return status;
	}
	function=argc>assignments?sh_find_function(argv[assignments]):NULL;
	if(argc==assignments||function||sh_builtin_name(argv[assignments])){
		status=run_parent_builtin(command,argv,argc,assignments);
		sh_free_argv(argv);
		return status;
	}
	pid=fork();
	if(pid==0){
		if(sh_interactive&&!sh_in_subshell&&setpgid(0,0)<0)_exit(1);
		sh_in_subshell=true;
		sh_child_signals();
		exit(run_simple_child(command,argv,argc,assignments));
	}
	if(pid<0){
		sh_free_argv(argv);
		return 1;
	}
	if(!sh_interactive||sh_in_subshell)status=sh_wait_one(pid);
	else{
		if(parent_setpgid(pid,pid)<0)status=fail_children("setpgid",&pid,1);
		else status=sh_wait_foreground(pid,pid,argv[assignments],&pid,1);
	}
	sh_free_argv(argv);
	return status;
}

static int run_pipeline(node*command,bool background){
	bool grouped=sh_interactive&&!sh_in_subshell;
	pid_t pgid=grouped?0:getpgrp();
	pid_t*children=NULL;
	pid_t pid,last=0;
	int pipes[2]={-1,-1};
	int previous=-1;
	int status=0;
	size_t i,started=0;

	if(!(children=malloc(
		command->count*sizeof(*children)
	)))return 1;
	for(i=0;i<command->count;i++){
		if(i+1<command->count&&pipe(pipes)<0)goto fail;
		pid=fork();
		if(pid==0){
			if(grouped){
				if(!pgid)pgid=getpid();
				if(setpgid(0,pgid)<0)_exit(1);
			}
			sh_in_subshell=true;
			sh_child_signals();
			if(previous>=0){
				if(dup2(previous,0)<0)_exit(1);
				close(previous);
			}
			if(i+1<command->count){
				close(pipes[0]);
				if(dup2(pipes[1],1)<0)_exit(1);
				close(pipes[1]);
			}
			exit(sh_execute(command->items[i],true));
		}
		if(pid<0)goto fail;
		last=pid;
		children[started++]=pid;
		if(!pgid)pgid=pid;
		if(grouped&&parent_setpgid(pid,pgid)<0)goto fail;
		if(previous>=0){
			close(previous);
			previous=-1;
		}
		if(i+1<command->count){
			close(pipes[1]);
			pipes[1]=-1;
			previous=pipes[0];
			pipes[0]=-1;
		}
	}
	if(background){
		status=sh_add_job(grouped?pgid:0,last,"pipeline",children,command->count);
		free(children);
		if(status<0)return 1;
		sh_last_background_pid=last;
		return 0;
	}
	if(!grouped){
		for(i=0;i<command->count;i++){
			int current=sh_wait_one(children[i]);
			if(children[i]==last)status=current;
		}
		free(children);
		return status;
	}
	status=sh_wait_foreground(pgid,last,"pipeline",children,command->count);
	free(children);
	return status;
fail:{
	int error=errno;

	if(previous>=0)close(previous);
	if(pipes[0]>=0)close(pipes[0]);
	if(pipes[1]>=0)close(pipes[1]);
	errno=error;
	status=fail_children("pipeline",children,started);
	free(children);
	return status;
}
}

static int run_background(node*command){
	bool grouped=sh_interactive&&!sh_in_subshell;
	pid_t pid;
	if(command->a&&command->a->type==NODE_PIPE)
		return run_pipeline(command->a,true);
	pid=fork();
	if(pid==0){
		if(grouped&&setpgid(0,0)<0)_exit(1);
		sh_in_subshell=true;
		sh_child_signals();
		exit(sh_execute(command->a,true));
	}
	if(pid<0)return 1;
	if(grouped&&parent_setpgid(pid,pid)<0)return fail_children("setpgid",&pid,1);
	if(sh_add_job(grouped?pid:0,pid,"background",&pid,1)<0)return 1;
	sh_last_background_pid=pid;
	return 0;
}

static int run_subshell(node*command){
	pid_t pid=fork();
	if(pid==0){
		if(sh_interactive&&!sh_in_subshell&&setpgid(0,0)<0)_exit(1);
		sh_in_subshell=true;
		sh_child_signals();
		exit(sh_execute(command->a,false));
	}
	if(pid<0)return 1;
	if(!sh_interactive||sh_in_subshell)return sh_wait_one(pid);
	if(parent_setpgid(pid,pid)<0)return fail_children("setpgid",&pid,1);
	return sh_wait_foreground(pid,pid,"subshell",&pid,1);
}

static int execute_for(node*command){
	size_t i,j;
	int status=0;
	bool stop=false;
	enum loop_control control;
	sh_loop_depth++;
	if(command->value_count)for(i=0;
		i<command->value_count&&!sh_should_exit&&!stop;i++
	){
		size_t count;
		char**values=sh_expand_fields(command->values[i],&count);
		if(!values){
			status=1;
			break;
		}
		for(j=0;j<count&&!sh_should_exit&&!stop;j++){
			sh_set_var(command->name,values[j],false);
			status=sh_execute(command->a,false);
			control=loop_control();
			if(control==LOOP_CONTROL_BREAK||
			   control==LOOP_CONTROL_PROPAGATE)stop=true;
		}
		sh_free_argv(values);
	}else for(i=0;i<(size_t)sh_argc&&!sh_should_exit&&!stop;i++){
		sh_set_var(command->name,sh_argv[i],false);
		status=sh_execute(command->a,false);
		control=loop_control();
		if(control==LOOP_CONTROL_BREAK||
		   control==LOOP_CONTROL_PROPAGATE)stop=true;
	}
	sh_loop_depth--;
	return status;
}

static int execute_loop(node*command,bool until){
	enum loop_control control;
	int condition,status=0;
	sh_loop_depth++;
	while(!sh_should_exit){
		condition=sh_execute(command->a,false);
		control=loop_control();
		if(control==LOOP_CONTROL_CONTINUE)continue;
		if(control!=LOOP_CONTROL_NONE)break;
		if(until?condition==0:condition!=0)break;
		status=sh_execute(command->b,false);
		control=loop_control();
		if(control==LOOP_CONTROL_CONTINUE)continue;
		if(control!=LOOP_CONTROL_NONE)break;
	}
	sh_loop_depth--;
	return status;
}

static int execute_case(node*command){
	char*word=sh_expand_word(command->name);
	int status=0;
	size_t i,j;
	if(!word)return 1;
	for(i=0;i<command->count;i++){
		node*item=command->items[i];
		bool matched=false;
		for(j=0;j<item->word_count;j++){
			unsigned char*marks=NULL;
			char*pattern=sh_expand_pattern_word(item->words[j],&marks);
			if(!pattern){
				status=1;
				goto done;
			}
			matched=sh_pattern_match(pattern,marks,0,strlen(pattern),word);
			free(pattern);
			free(marks);
			if(matched)break;
		}
		if(matched){
			status=sh_execute(item->a,false);
			break;
		}
	}
	done:
	free(word);
	return status;
}

static int execute_inner(node*command,bool child){
	int saved[10];
	redir*redirs;
	int status=0;
	int i;
	if(!command)return 0;
	if(command->type!=NODE_SIMPLE&&command->redirs){
		for(i=0;i<10;i++)saved[i]=SH_FD_UNSAVED;
		redirs=command->redirs;
		command->redirs=NULL;
		if(sh_apply_redirs(redirs,saved)<0)status=1;
		else status=sh_execute(command,child);
		sh_restore_redirs(saved);
		command->redirs=redirs;
		return status;
	}
	switch(command->type){
		case NODE_SIMPLE:return run_simple(command,child);
		case NODE_SEQ:
			status=sh_execute(command->a,false);
			if(!sh_should_exit&&sh_flow==SH_FLOW_NONE)
				status=sh_execute(command->b,false);
			return status;
		case NODE_AND:
			status=sh_execute(command->a,false);
			if(sh_should_exit||sh_flow!=SH_FLOW_NONE)return status;
			return status==0?sh_execute(command->b,false):status;
		case NODE_OR:
			status=sh_execute(command->a,false);
			if(sh_should_exit||sh_flow!=SH_FLOW_NONE)return status;
			return status!=0?sh_execute(command->b,false):status;
		case NODE_PIPE:return run_pipeline(command,false);
		case NODE_BG:return run_background(command);
		case NODE_SUBSHELL:return run_subshell(command);
		case NODE_GROUP:return sh_execute(command->a,false);
		case NODE_NOT:
			status=sh_execute(command->a,false);
			return sh_flow!=SH_FLOW_NONE?status:status==0?1:0;
		case NODE_IF:
			status=sh_execute(command->a,false);
			if(sh_flow!=SH_FLOW_NONE)return status;
			return status==0?sh_execute(command->b,false):
				sh_execute(command->c,false);
		case NODE_WHILE:return execute_loop(command,false);
		case NODE_UNTIL:return execute_loop(command,true);
		case NODE_FOR:return execute_for(command);
		case NODE_CASE:return execute_case(command);
		case NODE_CASE_ITEM:return 0;
		case NODE_FUNCTION:
			return sh_set_function(command->name,command->a)<0?1:0;
	}
	return status;
}

int sh_execute(node*command,bool child){
	int status=execute_inner(command,child);
	sh_last_status=status;
	return status;
}
