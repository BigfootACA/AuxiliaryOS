/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#ifndef USER_SH_H
#define USER_SH_H

#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdarg.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>
#include<signal.h>
#include<termios.h>
#include<sys/ioctl.h>
#include<sys/stat.h>
#include<sys/wait.h>

#define SH_ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define SH_MAX_VARS 128
#define SH_MAX_FUNCTIONS 64

typedef enum tok_type{
	TOK_EOF,
	TOK_WORD,
	TOK_NL,
	TOK_SEMI,
	TOK_AMP,
	TOK_AND,
	TOK_OR,
	TOK_PIPE,
	TOK_LP,
	TOK_RP,
	TOK_IN,
	TOK_OUT,
	TOK_APPEND,
	TOK_DUPIN,
	TOK_DUPOUT,
	TOK_HEREDOC,
	TOK_HEREDOC_STRIP,
	TOK_DSEMI,
}tok_type;

typedef struct token{
	tok_type type;
	char*text;
	char*heredoc;
	bool heredoc_quoted;
	int io;
}token;

typedef struct lexer{
	token*tokens;
	size_t count;
	size_t capacity;
	size_t position;
	const char*error;
}lexer;

typedef enum node_type{
	NODE_SIMPLE,
	NODE_SEQ,
	NODE_AND,
	NODE_OR,
	NODE_PIPE,
	NODE_BG,
	NODE_SUBSHELL,
	NODE_GROUP,
	NODE_NOT,
	NODE_IF,
	NODE_WHILE,
	NODE_UNTIL,
	NODE_FOR,
	NODE_FUNCTION,
	NODE_CASE,
	NODE_CASE_ITEM,
}node_type;

typedef struct redir{
	int fd;
	tok_type type;
	char*word;
	char*heredoc;
	bool heredoc_quoted;
	struct redir*next;
}redir;

#define SH_FD_UNSAVED -2
#define SH_FD_CLOSED -1
#define SH_FD_SAVE_FAILED -3

typedef struct node node;
struct node{
	node_type type;
	node*a;
	node*b;
	node*c;
	node**items;
	size_t count;
	char**words;
	size_t word_count;
	redir*redirs;
	char*name;
	char**values;
	size_t value_count;
};

typedef struct variable{
	char*name;
	char*value;
	bool exported;
}variable;

typedef struct shell_function{
	char*name;
	node*body;
}shell_function;

typedef enum sh_flow_kind{
	SH_FLOW_NONE,
	SH_FLOW_BREAK,
	SH_FLOW_CONTINUE,
}sh_flow_kind;

extern variable sh_vars[SH_MAX_VARS];
extern size_t sh_var_count;
extern int sh_last_status;
extern pid_t sh_pid;
extern pid_t sh_last_background_pid;
extern pid_t sh_pgid;
extern bool sh_interactive;
extern struct termios sh_termios;
extern char**sh_argv;
extern int sh_argc;
extern bool sh_in_subshell;
extern bool sh_should_exit;
extern int sh_exit_status;
extern bool sh_noglob;
extern bool sh_subst_ran;
extern int sh_subst_status;
extern sh_flow_kind sh_flow;
extern unsigned int sh_flow_level;
extern unsigned int sh_loop_depth;
extern char**environ;

int sh_fdprintf(int fd,const char*fmt,...);
void*sh_grow_array(void*ptr,size_t*capacity,size_t need,size_t size);
bool sh_name_ok(const char*name,size_t length);

variable*sh_find_var(const char*name);
const char*sh_get_var(const char*name);
int sh_set_var(const char*name,const char*value,bool exported);
void sh_unset_var(const char*name);
shell_function*sh_find_function(const char*name);
int sh_set_function(const char*name,const node*body);
void sh_init_vars(char*argv0);
int sh_set_positional(int argc,char*const argv[]);
int sh_shift_positional(int count);
char**sh_build_env(void);
void sh_free_env(char**env);

int sh_lex(lexer*lex,const char*script);
size_t sh_find_substitution_end(const char*script,size_t offset);
size_t sh_find_arithmetic_end(const char*script,size_t offset);
size_t sh_find_backquote_end(const char*script,size_t offset);
void sh_free_lexer(lexer*lex);
node*sh_parse(lexer*lex);
node*sh_parse_list(lexer*lex,const char**stop,size_t stop_count);
node*sh_parse_pipeline(lexer*lex);
node*sh_clone_node(const node*command);
void sh_free_node(node*command);

char*sh_expand_word(const char*raw);
// the expanded pattern word and its quote/split marks
char*sh_expand_pattern_word(const char*raw,unsigned char**marks);
bool sh_pattern_match(const char*text,const unsigned char*marks,
	size_t start,size_t end,const char*value);
bool sh_pattern_has_magic(const char*text,const unsigned char*marks,
	size_t start,size_t end);
bool sh_pattern_starts_dot(const char*text,const unsigned char*marks,
	size_t start,size_t end);
// pathname expansion of an expanded pattern word: 0 and a sorted list
// parse one linux_dirent64 record, advancing *offset past it
bool sh_dirent_name(const char*data,ssize_t got,ssize_t*offset,
	const char**name,size_t*length);
int sh_glob(const char*text,const unsigned char*marks,size_t start,size_t end,
	char***matches,size_t*count);
char**sh_expand_fields(const char*raw,size_t*count);
char*sh_expand_heredoc(const char*raw);
int sh_arith_eval(const char*expression,long long*value,char*error,size_t size);
// the $ expansion at raw[*offset], allocated; *offset left on the last character it took
char*sh_expand_parameter(const char*raw,size_t*offset);
// the jobs the shell has, running or stopped
size_t sh_job_count(void);
char**sh_expand_argv(node*command,size_t*argc,size_t*assignments);
void sh_free_argv(char**argv);
void sh_apply_assignments(char**argv,size_t count,bool exported);

int sh_apply_redirs(redir*redirs,int saved[10]);
void sh_restore_redirs(int saved[10]);
int sh_exec_external(const char*file,char*const argv[],char*const env[]);

bool sh_builtin_name(const char*name);
int sh_builtin(int argc,char**argv,bool child,bool*found);
bool sh_job_builtin_name(const char*name);
int sh_job_builtin(int argc,char**argv);

void sh_reap_jobs(void);
int sh_add_job(pid_t pgid,pid_t last_pid,const char*command,
	const pid_t*children,size_t count);
int sh_wait_foreground(pid_t pgid,pid_t last_pid,const char*command,
	const pid_t*children,size_t count);
void sh_terminate_children(const pid_t*children,size_t count);
int sh_wait_one(pid_t pid);
void sh_child_signals(void);

int sh_execute(node*command,bool child);
int sh_eval(const char*text);
char*sh_read_all(int fd);
char*sh_read_file(const char*path);
int sh_read_line_fd(int fd,char*buf,size_t length);
char*sh_interactive_line(void);
void sh_redraw_line(const char*prompt,const char*buf,size_t length,size_t position);
void sh_complete_line(
	char*buf,size_t*length,size_t*position,size_t size,const char*prompt
);
void sh_init_job_control(void);

#endif
