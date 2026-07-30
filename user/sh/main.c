/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A compact POSIX-style command interpreter with interactive job control.
 */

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

#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))

typedef enum tok_type{
	TOK_EOF,TOK_WORD,TOK_NL,TOK_SEMI,TOK_AMP,TOK_AND,TOK_OR,TOK_PIPE,
	TOK_LP,TOK_RP,TOK_IN,TOK_OUT,TOK_APPEND,TOK_DUPIN,TOK_DUPOUT
}tok_type;
typedef struct token{ tok_type type;char*text;int io; }token;
typedef struct lexer{ token*t;size_t n,cap,pos;const char*error; }lexer;

typedef enum node_type{
	NODE_SIMPLE,NODE_SEQ,NODE_AND,NODE_OR,NODE_PIPE,NODE_BG,NODE_SUBSHELL,
	NODE_GROUP,NODE_NOT,NODE_IF,NODE_WHILE,NODE_UNTIL,NODE_FOR
}node_type;
typedef struct redir{ int fd;tok_type type;char*word;struct redir*next; }redir;
typedef struct node node;
struct node{
	node_type type;
	node*a,*b,*c;
	node**items;size_t count;
	char**words;size_t nwords;
	redir*redirs;
	char*name;
	char**values;size_t nvalues;
};

typedef struct variable{ char*name,*value;bool exported; }variable;
typedef struct job{ int id;pid_t pgid,last_pid;char*command;bool stopped; }job;

static variable vars[128];static size_t nvars;
static job jobs[32];static size_t njobs;static int next_job=1;
static int last_status;static pid_t shell_pid,shell_pgid;
static bool interactive;static struct termios shell_termios;
static char**shell_argv;static int shell_argc;
static bool in_subshell;
static bool should_exit;static int exit_status;
extern char**environ;

static int fdprintf(int fd,const char*fmt,...){
	va_list va;char*s=NULL;int n;
	va_start(va,fmt);n=(int)vasprintf(&s,fmt,va);va_end(va);
	if(s){write(fd,s,(size_t)n);free(s);}return n;
}

static void*grow_array(void*p,size_t*cap,size_t need,size_t size){
	void*n;size_t use=*cap?*cap:8;
	while(use<need)use*=2;
	if(use==*cap)return p;
	if(!(n=realloc(p,use*size)))return NULL;
	*cap=use;return n;
}

static bool name_ok(const char*s,size_t n){
	size_t i;if(!n||!((s[0]>='a'&&s[0]<='z')||(s[0]>='A'&&s[0]<='Z')||s[0]=='_'))return false;
	for(i=1;i<n;i++)if(!((s[i]>='a'&&s[i]<='z')||(s[i]>='A'&&s[i]<='Z')||(s[i]>='0'&&s[i]<='9')||s[i]=='_'))return false;
	return true;
}

static variable*find_var(const char*name){size_t i;for(i=0;i<nvars;i++)if(!strcmp(vars[i].name,name))return &vars[i];return NULL;}
static const char*get_var(const char*name){variable*v=find_var(name);return v?v->value:"";}
static int set_var(const char*name,const char*value,bool exported){
	variable*v=find_var(name);char*n;
	if(!v){if(nvars>=ARRAY_SIZE(vars))return -1;v=&vars[nvars++];v->name=strdup(name);v->value=NULL;v->exported=false;if(!v->name)return -1;}
	if(!(n=strdup(value?:"")))return -1;
	free(v->value);v->value=n;if(exported)v->exported=true;return 0;
}
static void unset_var(const char*name){size_t i;for(i=0;i<nvars;i++)if(!strcmp(vars[i].name,name)){free(vars[i].name);free(vars[i].value);vars[i]=vars[--nvars];return;}}

static int add_token(lexer*l,tok_type type,const char*s,size_t n,int io){
	token*t;if(!(t=grow_array(l->t,&l->cap,l->n+1,sizeof(*t))))return -1;l->t=t;
	t=&l->t[l->n++];t->type=type;t->io=io;t->text=NULL;
	if(s){if(!(t->text=malloc(n+1)))return -1;memcpy(t->text,s,n);t->text[n]=0;}return 0;
}

static bool opchar(char c){return c=='\n'||c==';'||c=='&'||c=='|'||c=='('||c==')'||c=='<'||c=='>';}

static int lex_script(lexer*l,const char*s){
	size_t i=0,start;char quote;
	memzero(l,sizeof(*l));
	while(s[i]){
		while(s[i]==' '||s[i]=='\t'||s[i]=='\r')i++;
		if(!s[i])break;
		if(s[i]=='#'){while(s[i]&&s[i]!='\n')i++;continue;}
		if(s[i]=='\n'){if(add_token(l,TOK_NL,NULL,0,-1)<0)return -1;i++;continue;}
		if(s[i]==';'){if(add_token(l,TOK_SEMI,NULL,0,-1)<0)return -1;i++;continue;}
		if(s[i]=='('||s[i]==')'){if(add_token(l,s[i]=='('?TOK_LP:TOK_RP,NULL,0,-1)<0)return -1;i++;continue;}
		if(s[i]=='&'){tok_type t=s[i+1]=='&'?TOK_AND:TOK_AMP;if(add_token(l,t,NULL,0,-1)<0)return -1;i+=t==TOK_AND?2:1;continue;}
		if(s[i]=='|'){tok_type t=s[i+1]=='|'?TOK_OR:TOK_PIPE;if(add_token(l,t,NULL,0,-1)<0)return -1;i+=t==TOK_OR?2:1;continue;}
		/* An adjacent decimal prefix is an IO number, as in 2>>file. */
		int io=-1;start=i;
		while(s[i]>='0'&&s[i]<='9')i++;
		if(i>start&&(s[i]=='<'||s[i]=='>'))io=atoi(s+start);else i=start;
		if(s[i]=='<'||s[i]=='>'){
			bool out=s[i]=='>';tok_type t=out?TOK_OUT:TOK_IN;i++;
			if(s[i]==(out?'>':'<')){t=out?TOK_APPEND:TOK_IN;i++;}
			else if(s[i]=='&'){t=out?TOK_DUPOUT:TOK_DUPIN;i++;}
			if(add_token(l,t,NULL,0,io)<0)return -1;
			continue;
		}
		start=i;quote=0;
		while(s[i]){
			if(quote){
				if(s[i]==quote){quote=0;i++;continue;}
				if(quote=='"'&&s[i]=='\\'&&s[i+1])i+=2;else i++;
				continue;
			}
			if(s[i]=='\''||s[i]=='"'){quote=s[i++];continue;}
			if(s[i]=='\\'&&s[i+1]){i+=2;continue;}
			if(s[i]==' '||s[i]=='\t'||s[i]=='\r'||opchar(s[i]))break;
			i++;
		}
		if(quote){l->error="unterminated quote";return -1;}
		if(i==start){l->error="invalid token";return -1;}
		if(add_token(l,TOK_WORD,s+start,i-start,-1)<0)return -1;
	}
	return add_token(l,TOK_EOF,NULL,0,-1);
}

static token*peek(lexer*l){return &l->t[l->pos];}
static token*take(lexer*l){return &l->t[l->pos++];}
static bool word_is(lexer*l,const char*s){token*t=peek(l);return t->type==TOK_WORD&&!strcmp(t->text,s);}
static node*new_node(node_type type){node*n=zalloc(sizeof(*n));if(n)n->type=type;return n;}

static bool stopped_at(lexer*l,const char**stop,size_t nstop){size_t i;if(peek(l)->type==TOK_RP||peek(l)->type==TOK_EOF)return true;for(i=0;i<nstop;i++)if(word_is(l,stop[i]))return true;return false;}
static node*parse_list(lexer*l,const char**stop,size_t nstop);

static node*parse_simple(lexer*l){
	node*n=new_node(NODE_SIMPLE);size_t cap=0;redir**tail;if(!n)return NULL;tail=&n->redirs;
	while(1){
		token*t=peek(l);
		if(t->type==TOK_WORD){
			char**w=grow_array(n->words,&cap,n->nwords+1,sizeof(*w));if(!w)return NULL;n->words=w;n->words[n->nwords++]=strdup(take(l)->text);continue;
		}
		if(t->type==TOK_IN||t->type==TOK_OUT||t->type==TOK_APPEND||t->type==TOK_DUPIN||t->type==TOK_DUPOUT){
			redir*r=zalloc(sizeof(*r));tok_type type=t->type;int io=t->io;take(l);
			if(peek(l)->type!=TOK_WORD){l->error="redirection requires a word";free(r);return NULL;}
			r->type=type;r->fd=io>=0?io:(type==TOK_IN||type==TOK_DUPIN?0:1);r->word=strdup(take(l)->text);*tail=r;tail=&r->next;continue;
		}
		break;
	}
	if(!n->nwords&&!n->redirs){l->error="expected command";return NULL;}return n;
}

static node*parse_if_tail(lexer*l){
	const char*then_stop[]={"then"},*body_stop[]={"elif","else","fi"};node*n=new_node(NODE_IF);
	if(!n)return NULL;
	n->a=parse_list(l,then_stop,1);if(!word_is(l,"then")){l->error="expected then";return NULL;}take(l);
	n->b=parse_list(l,body_stop,3);
	if(word_is(l,"elif")){take(l);n->c=parse_if_tail(l);return n;}
	if(word_is(l,"else")){const char*fi_stop[]={"fi"};take(l);n->c=parse_list(l,fi_stop,1);}
	if(!word_is(l,"fi")){l->error="expected fi";return NULL;}take(l);return n;
}

static node*parse_command(lexer*l){
	if(word_is(l,"if")){take(l);return parse_if_tail(l);}
	if(word_is(l,"while")||word_is(l,"until")){
		bool until=word_is(l,"until");const char*do_stop[]={"do"},*done_stop[]={"done"};node*n=new_node(until?NODE_UNTIL:NODE_WHILE);take(l);
		n->a=parse_list(l,do_stop,1);if(!word_is(l,"do")){l->error="expected do";return NULL;}take(l);n->b=parse_list(l,done_stop,1);if(!word_is(l,"done")){l->error="expected done";return NULL;}take(l);return n;
	}
	if(word_is(l,"for")){
		node*n=new_node(NODE_FOR);size_t cap=0;take(l);if(peek(l)->type!=TOK_WORD){l->error="expected for variable";return NULL;}n->name=strdup(take(l)->text);
		while(peek(l)->type==TOK_NL)take(l);
		if(word_is(l,"in")){take(l);while(peek(l)->type==TOK_WORD){char**v=grow_array(n->values,&cap,n->nvalues+1,sizeof(*v));if(!v)return NULL;n->values=v;n->values[n->nvalues++]=strdup(take(l)->text);}}
		if(peek(l)->type==TOK_SEMI||peek(l)->type==TOK_NL)take(l);
		while(peek(l)->type==TOK_NL)take(l);
		if(!word_is(l,"do")){l->error="expected do";return NULL;}take(l);const char*done_stop[]={"done"};n->a=parse_list(l,done_stop,1);if(!word_is(l,"done")){l->error="expected done";return NULL;}take(l);return n;
	}
	if(word_is(l,"{")){
		const char*end[]={"}"};node*n=new_node(NODE_GROUP);take(l);
		n->a=parse_list(l,end,1);if(!word_is(l,"}")){l->error="expected }";return NULL;}take(l);return n;
	}
	if(peek(l)->type==TOK_LP){const char*none[]={NULL};node*n=new_node(NODE_SUBSHELL);take(l);n->a=parse_list(l,none,0);if(peek(l)->type!=TOK_RP){l->error="expected )";return NULL;}take(l);return n;}
	return parse_simple(l);
}

static int parse_trailing_redirs(lexer*l,node*n){
	redir**tail=&n->redirs;while(*tail)tail=&(*tail)->next;
	while(1){
		token*t=peek(l);redir*r;tok_type type;int io;
		if(t->type!=TOK_IN&&t->type!=TOK_OUT&&t->type!=TOK_APPEND&&t->type!=TOK_DUPIN&&t->type!=TOK_DUPOUT)return 0;
		type=t->type;io=t->io;take(l);if(peek(l)->type!=TOK_WORD){l->error="redirection requires a word";return -1;}
		if(!(r=zalloc(sizeof(*r))))return -1;
		r->type=type;r->fd=io>=0?io:(type==TOK_IN||type==TOK_DUPIN?0:1);r->word=strdup(take(l)->text);*tail=r;tail=&r->next;
	}
}

static node*parse_pipeline(lexer*l){
	bool invert=false;node*first,*p;size_t cap=0;
	while(word_is(l,"!"))take(l),invert=!invert;
	first=parse_command(l);if(!first||parse_trailing_redirs(l,first)<0)return NULL;
	if(peek(l)->type!=TOK_PIPE){
		if(invert){p=new_node(NODE_NOT);if(!p)return NULL;p->a=first;return p;}
		return first;
	}
	p=new_node(NODE_PIPE);if(!p)return NULL;
	while(1){node**v=grow_array(p->items,&cap,p->count+1,sizeof(*v));if(!v)return NULL;p->items=v;p->items[p->count++]=first;if(peek(l)->type!=TOK_PIPE)break;take(l);first=parse_command(l);if(!first||parse_trailing_redirs(l,first)<0)return NULL;}
	if(invert){first=new_node(NODE_NOT);if(!first)return NULL;first->a=p;return first;}
	return p;
}
static node*parse_andor(lexer*l){node*n=parse_pipeline(l);if(!n)return NULL;while(peek(l)->type==TOK_AND||peek(l)->type==TOK_OR){tok_type t=take(l)->type;node*r=parse_pipeline(l),*x=new_node(t==TOK_AND?NODE_AND:NODE_OR);if(!r||!x)return NULL;x->a=n;x->b=r;n=x;}return n;}
static node*parse_list(lexer*l,const char**stop,size_t nstop){
	node*root=NULL;while(peek(l)->type==TOK_NL)take(l);
	while(!stopped_at(l,stop,nstop)){
		bool async=false;node*n=parse_andor(l),*x;if(!n)return NULL;
		if(peek(l)->type==TOK_AMP){take(l);x=new_node(NODE_BG);x->a=n;n=x;async=true;}
		if(root){x=new_node(NODE_SEQ);x->a=root;x->b=n;root=x;}else root=n;
		if(async){while(peek(l)->type==TOK_NL)take(l);continue;}
		if(peek(l)->type==TOK_SEMI||peek(l)->type==TOK_NL){take(l);while(peek(l)->type==TOK_NL)take(l);continue;}
		if(!stopped_at(l,stop,nstop)){l->error="expected command separator";return NULL;}
	}
	return root;
}

static void append_text(char**out,size_t*len,size_t*cap,const char*s,size_t n){char*p=grow_array(*out,cap,*len+n+1,1);if(!p)return;*out=p;memcpy(p+*len,s,n);*len+=n;p[*len]=0;}
static void append_num(char**out,size_t*len,size_t*cap,long long v){char b[32];snprintf(b,sizeof(b),"%lld",v);append_text(out,len,cap,b,strlen(b));}

static char*expand_word(const char*raw){
	char*out=NULL;size_t len=0,cap=0,i=0;char quote=0;
	if(raw[0]=='~'&&(raw[1]==0||raw[1]=='/')){const char*h=get_var("HOME");append_text(&out,&len,&cap,h,strlen(h));i=1;}
	for(;raw[i];i++){
		char c=raw[i];
		if(quote=='\''){if(c=='\'')quote=0;else append_text(&out,&len,&cap,&c,1);continue;}
		if(c=='\''){quote=c;continue;}if(c=='"'){quote=quote?0:'"';continue;}
		if(c=='\\'&&raw[i+1]){c=raw[++i];append_text(&out,&len,&cap,&c,1);continue;}
		if(c!='$'){append_text(&out,&len,&cap,&c,1);continue;}
		c=raw[++i];if(!c){append_text(&out,&len,&cap,"$",1);break;}
		if(c=='?'){append_num(&out,&len,&cap,last_status);continue;}if(c=='$'){append_num(&out,&len,&cap,shell_pid);continue;}if(c=='#'){append_num(&out,&len,&cap,shell_argc);continue;}
		if(c>='0'&&c<='9'){int n=c-'0';const char*v=n==0?get_var("0"):(n<=shell_argc?shell_argv[n-1]:"");append_text(&out,&len,&cap,v,strlen(v));continue;}
		if(c=='@'||c=='*'){int n;for(n=0;n<shell_argc;n++){if(n)append_text(&out,&len,&cap," ",1);append_text(&out,&len,&cap,shell_argv[n],strlen(shell_argv[n]));}continue;}
		if(c=='{'){
			size_t st=++i,n,at=0;char expr[256],name[128],op=0;bool colon=false,use;variable*var;char*x=NULL;
			while(raw[i]&&raw[i]!='}')i++;
			if(raw[i]!='}')continue;
			n=MIN(i-st,sizeof(expr)-1);memcpy(expr,raw+st,n);expr[n]=0;
			if(!strcmp(expr,"?")){append_num(&out,&len,&cap,last_status);continue;}if(!strcmp(expr,"$")){append_num(&out,&len,&cap,shell_pid);continue;}if(!strcmp(expr,"#")){append_num(&out,&len,&cap,shell_argc);continue;}
			if(expr[0]>='0'&&expr[0]<='9'&&!expr[1]){int p=expr[0]-'0';const char*v=p==0?get_var("0"):(p<=shell_argc?shell_argv[p-1]:"");append_text(&out,&len,&cap,v,strlen(v));continue;}
			if(expr[0]=='#'&&name_ok(expr+1,strlen(expr+1))){const char*v=get_var(expr+1);append_num(&out,&len,&cap,(long long)strlen(v));continue;}
			while(expr[at]&&((expr[at]>='a'&&expr[at]<='z')||(expr[at]>='A'&&expr[at]<='Z')||(expr[at]>='0'&&expr[at]<='9')||expr[at]=='_'))at++;
			if(at>=sizeof(name))at=sizeof(name)-1;
			memcpy(name,expr,at);name[at]=0;
			if(expr[at]==':'&&expr[at+1]&&strchr("-+=?",expr[at+1]))colon=true,op=expr[at+1],at+=2;else if(expr[at]&&strchr("-+=?",expr[at]))op=expr[at++];
			var=find_var(name);use=!var||(colon&&!var->value[0]);
			if(!op){const char*v=var?var->value:"";append_text(&out,&len,&cap,v,strlen(v));continue;}
			if(op=='+'){if(!use)x=expand_word(expr+at);else x=strdup("");}
			else if(use){x=expand_word(expr+at);if(op=='=')set_var(name,x,false);if(op=='?')fdprintf(2,"sh: %s: %s\n",name,*x?x:"parameter is unset");}
			else x=strdup(var->value);
			if(x){append_text(&out,&len,&cap,x,strlen(x));free(x);}continue;
		}
		if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'){
			char name[128];size_t n=0;name[n++]=c;while(raw[i+1]&&n<sizeof(name)-1){char x=raw[i+1];if(!((x>='a'&&x<='z')||(x>='A'&&x<='Z')||(x>='0'&&x<='9')||x=='_'))break;name[n++]=x;i++;}name[n]=0;const char*v=get_var(name);append_text(&out,&len,&cap,v,strlen(v));continue;
		}
		append_text(&out,&len,&cap,"$",1);append_text(&out,&len,&cap,&c,1);
	}
	if(!out)out=strdup("");
	return out;
}

static bool has_quote(const char*s){for(;*s;s++)if(*s=='\''||*s=='"'||*s=='\\')return true;return false;}
static int add_arg(char***argv,size_t*argc,size_t*cap,char*s){char**v=grow_array(*argv,cap,*argc+2,sizeof(*v));if(!v)return -1;*argv=v;v[(*argc)++]=s;v[*argc]=NULL;return 0;}
static void free_argv(char**v);

static char**expand_argv(node*n,size_t*argc,size_t*assigns){
	char**v=NULL;size_t cap=0,i;*argc=*assigns=0;
	for(i=0;i<n->nwords;i++){
		char*raw=n->words[i],*eq=strchr(raw,'='),*x;
		if(i==*assigns&&eq&&name_ok(raw,(size_t)(eq-raw)))(*assigns)++;
		if(i>=*assigns&&(!strcmp(raw,"$@")||!strcmp(raw,"\"$@\""))){int p;for(p=0;p<shell_argc;p++)if(add_arg(&v,argc,&cap,strdup(shell_argv[p]))<0){free_argv(v);return NULL;}continue;}
		x=expand_word(raw);
		if(!has_quote(raw)&&i>=*assigns){char*p=x,*part;while((part=strsep(&p," \t\n")))if(*part)add_arg(&v,argc,&cap,strdup(part));free(x);}else add_arg(&v,argc,&cap,x);
	}
	if(!v)v=zalloc(sizeof(*v));
	return v;
}

static void free_argv(char**v){size_t i;if(!v)return;for(i=0;v[i];i++)free(v[i]);free(v);}
static int set_positional(int argc,char*const argv[]){
	char**v;int i;
	if(argc<0)return -1;
	if(!(v=zalloc(((size_t)argc+1)*sizeof(*v))))return -1;
	for(i=0;i<argc;i++)if(!(v[i]=strdup(argv[i]))){free_argv(v);return -1;}
	free_argv(shell_argv);shell_argv=v;shell_argc=argc;return 0;
}
static int shift_positional(int count){
	int i;if(count<0||count>shell_argc)return -1;
	for(i=0;i<count;i++)free(shell_argv[i]);
	memmove(shell_argv,shell_argv+count,(size_t)(shell_argc-count+1)*sizeof(*shell_argv));
	shell_argc-=count;return 0;
}
static void apply_assignments(char**argv,size_t count,bool exported){size_t i;for(i=0;i<count;i++){char*eq=strchr(argv[i],'=');if(!eq)continue;*eq=0;set_var(argv[i],eq+1,exported);*eq='=';}}

static int apply_redirs(redir*r,int saved[10]){
	for(;r;r=r->next){int fd,n;char*w=expand_word(r->word);if(r->fd<0||r->fd>=10){free(w);return -1;}if(saved&&saved[r->fd]==-2)saved[r->fd]=dup(r->fd);
		if(r->type==TOK_DUPIN||r->type==TOK_DUPOUT){if(!strcmp(w,"-")){close(r->fd);free(w);continue;}n=atoi(w);if(dup2(n,r->fd)<0){free(w);return -1;}free(w);continue;}
		fd=open(w,r->type==TOK_IN?O_RDONLY:(O_WRONLY|O_CREAT|(r->type==TOK_APPEND?O_APPEND:O_TRUNC)),0666);if(fd<0){fdprintf(2,"sh: %s: %s\n",w,strerror(errno));free(w);return -1;}free(w);if(dup2(fd,r->fd)<0){close(fd);return -1;}if(fd!=r->fd)close(fd);
	}return 0;
}
static void restore_redirs(int saved[10]){int i;for(i=0;i<10;i++)if(saved[i]!=-2){if(saved[i]>=0){dup2(saved[i],i);close(saved[i]);}else close(i);}}

static char**build_env(void){char**e=zalloc((nvars+1)*sizeof(*e));size_t i,n=0;if(!e)return NULL;for(i=0;i<nvars;i++)if(vars[i].exported){size_t len=strlen(vars[i].name)+strlen(vars[i].value)+2;e[n]=malloc(len);if(e[n])snprintf(e[n++],len,"%s=%s",vars[i].name,vars[i].value);}return e;}
static void free_env(char**e){free_argv(e);}

static int exec_external(const char*file,char*const argv[],char*const env[]){
	char path[1024];const char*p,*end;size_t n;
	if(strchr(file,'/'))return execve(file,argv,env);
	p=get_var("PATH");if(!*p)p="/bin:/sbin";
	while(1){
		end=strchrnul(p,':');n=(size_t)(end-p);
		if(n==0){p=".";n=1;}
		if(n+strlen(file)+2<sizeof(path)){
			memcpy(path,p,n);path[n]='/';strlcpy(path+n+1,file,sizeof(path)-n-1);
			execve(path,argv,env);
		}
		if(!*end)break;
		p=end+1;
	}
	errno=ENOENT;return -1;
}

static int execute(node*n,bool child);
static int eval_text(const char*text);
static char*read_file(const char*path);

static int builtin_test(int argc,char**argv){
	bool r=false;if(argc>0&&!strcmp(argv[0],"[")){if(argc<2||strcmp(argv[argc-1],"]")){fdprintf(2,"sh: [: missing ]\n");return 2;}argc--;}
	if(argc<=1)return 1;
	if(argc==2)r=argv[1][0]!=0;
	else if(argc==3){if(!strcmp(argv[1],"!"))r=argv[2][0]==0;else if(!strcmp(argv[1],"-n"))r=argv[2][0]!=0;else if(!strcmp(argv[1],"-z"))r=argv[2][0]==0;else if(!strcmp(argv[1],"-e")){struct stat st;r=stat(argv[2],&st)==0;}else if(!strcmp(argv[1],"-d")){struct stat st;r=stat(argv[2],&st)==0&&S_ISDIR(st.st_mode);}else if(!strcmp(argv[1],"-f")){struct stat st;r=stat(argv[2],&st)==0&&S_ISREG(st.st_mode);}else if(!strcmp(argv[1],"-L")){struct stat st;r=lstat(argv[2],&st)==0&&S_ISLNK(st.st_mode);}}
	else if(argc==4){if(!strcmp(argv[2],"="))r=!strcmp(argv[1],argv[3]);else if(!strcmp(argv[2],"!="))r=strcmp(argv[1],argv[3])!=0;else if(!strcmp(argv[2],"-eq"))r=atoll(argv[1])==atoll(argv[3]);else if(!strcmp(argv[2],"-ne"))r=atoll(argv[1])!=atoll(argv[3]);else if(!strcmp(argv[2],"-lt"))r=atoll(argv[1])<atoll(argv[3]);else if(!strcmp(argv[2],"-le"))r=atoll(argv[1])<=atoll(argv[3]);else if(!strcmp(argv[2],"-gt"))r=atoll(argv[1])>atoll(argv[3]);else if(!strcmp(argv[2],"-ge"))r=atoll(argv[1])>=atoll(argv[3]);}
	return r?0:1;
}

static bool builtin_name(const char*s){
	static const char*names[]={":","true","false","cd","pwd","echo","export","unset","set","shift","read","test","[","jobs","fg","bg","wait","exit","exec",".","source"};
	size_t i;for(i=0;i<ARRAY_SIZE(names);i++)if(!strcmp(s,names[i]))return true;return false;
}

static int read_line_fd(int fd,char*buf,size_t len){size_t n=0;char c;ssize_t r;while(n+1<len&&(r=read(fd,&c,1))>0){if(c=='\n')break;buf[n++]=c;}buf[n]=0;return n||r>0?0:-1;}

static void reap_jobs(void){
	size_t i=0;while(i<njobs){int st;pid_t p;bool live=false,stopped=false;while((p=waitpid(-jobs[i].pgid,&st,WNOHANG|WUNTRACED))>0){if(WIFSTOPPED(st))stopped=true;}if(p==0)live=true;if(errno==EINTR)live=true;if(stopped)jobs[i].stopped=true;if(!live&&p<0&&errno==ECHILD){fdprintf(1,"[%d] Done\t%s\n",jobs[i].id,jobs[i].command);free(jobs[i].command);jobs[i]=jobs[--njobs];continue;}i++;}
}
static void add_job(pid_t pgid,pid_t last_pid,const char*cmd,bool stopped){if(njobs>=ARRAY_SIZE(jobs))return;jobs[njobs]=(job){.id=next_job++,.pgid=pgid,.last_pid=last_pid,.command=strdup(cmd?:"command"),.stopped=stopped};fdprintf(1,"[%d] %lld\n",jobs[njobs].id,pgid);njobs++;}

static int wait_foreground(pid_t pgid,pid_t last_pid,const char*cmd){
	int st=0,status=0;pid_t p;bool stopped=false;if(interactive)tcsetpgrp(0,pgid);
	while(1){p=waitpid(-pgid,&st,WUNTRACED);if(p<0){if(errno==EINTR)continue;if(errno==ECHILD)break;status=1;break;}if(WIFSTOPPED(st)){stopped=true;status=128+WSTOPSIG(st);break;}if(p==last_pid){if(WIFEXITED(st))status=WEXITSTATUS(st);else if(WIFSIGNALED(st))status=128+WTERMSIG(st);}}
	if(interactive){tcsetpgrp(0,shell_pgid);tcsetattr(0,TCSANOW,&shell_termios);}if(stopped)add_job(pgid,last_pid,cmd,true);return status;
}

static int wait_one(pid_t pid){
	int st;pid_t p;do p=waitpid(pid,&st,0);while(p<0&&errno==EINTR);
	if(p<0)return 1;
	if(WIFEXITED(st))return WEXITSTATUS(st);
	if(WIFSIGNALED(st))return 128+WTERMSIG(st);
	return 128+WSTOPSIG(st);
}

static int wait_group(pid_t pgid,pid_t last_pid,bool*stopped){
	int st,status=0;pid_t p;*stopped=false;
	while(1){
		p=waitpid(-pgid,&st,WUNTRACED);
		if(p<0){if(errno==EINTR)continue;if(errno==ECHILD)break;return 1;}
		if(WIFSTOPPED(st)){*stopped=true;return 128+WSTOPSIG(st);}
		if(p==last_pid){if(WIFEXITED(st))status=WEXITSTATUS(st);else if(WIFSIGNALED(st))status=128+WTERMSIG(st);}
	}
	return status;
}

static int builtin(int argc,char**argv,bool child,bool*found){
	int i,st=0;char path[2048];*found=true;if(argc==0)return 0;
	if(!strcmp(argv[0],":")||!strcmp(argv[0],"true"))return 0;
	if(!strcmp(argv[0],"false"))return 1;
	if(!strcmp(argv[0],"cd")){const char*p=argc>1?argv[1]:get_var("HOME");if(!getcwd(path,sizeof(path)))path[0]=0;if(!strcmp(p,"-"))p=get_var("OLDPWD");if(chdir(p)<0){fdprintf(2,"sh: cd: %s: %s\n",p,strerror(errno));return 1;}set_var("OLDPWD",path,true);if(getcwd(path,sizeof(path))){set_var("PWD",path,true);if(argc>1&&!strcmp(argv[1],"-"))puts(path);}return 0;}
	if(!strcmp(argv[0],"pwd")){if(!getcwd(path,sizeof(path))){fdprintf(2,"sh: pwd: %s\n",strerror(errno));return 1;}puts(path);return 0;}
	if(!strcmp(argv[0],"echo")){bool nl=true;i=1;if(i<argc&&!strcmp(argv[i],"-n"))nl=false,i++;for(;i<argc;i++){if(i>(nl?1:2))putchar(' ');put(argv[i]);}if(nl)putchar('\n');return 0;}
	if(!strcmp(argv[0],"export")){for(i=1;i<argc;i++){char*eq=strchr(argv[i],'=');if(eq){*eq=0;set_var(argv[i],eq+1,true);*eq='=';}else{variable*v=find_var(argv[i]);if(v)v->exported=true;else set_var(argv[i],"",true);}}return 0;}
	if(!strcmp(argv[0],"unset")){for(i=1;i<argc;i++)unset_var(argv[i]);return 0;}
	if(!strcmp(argv[0],"set")){if(argc>=2&&!strcmp(argv[1],"--"))return set_positional(argc-2,argv+2)<0?1:0;for(i=0;i<(int)nvars;i++)printf("%s=%s\n",vars[i].name,vars[i].value);return 0;}
	if(!strcmp(argv[0],"shift")){i=argc>1?atoi(argv[1]):1;return shift_positional(i)<0?1:0;}
	if(!strcmp(argv[0],"read")){char b[2048];if(read_line_fd(0,b,sizeof(b))<0)return 1;set_var(argc>1?argv[1]:"REPLY",b,false);return 0;}
	if(!strcmp(argv[0],"test")||!strcmp(argv[0],"["))return builtin_test(argc,argv);
	if(!strcmp(argv[0],"jobs")){reap_jobs();for(i=0;i<(int)njobs;i++)fdprintf(1,"[%d] %s\t%s\n",jobs[i].id,jobs[i].stopped?"Stopped":"Running",jobs[i].command);return 0;}
	if(!strcmp(argv[0],"fg")||!strcmp(argv[0],"bg")){job*j=NULL;int id=argc>1?atoi(argv[1]+(argv[1][0]=='%'?1:0)):0;for(i=(int)njobs-1;i>=0;i--)if(!id||jobs[i].id==id){j=&jobs[i];break;}if(!j){fdprintf(2,"sh: no such job\n");return 1;}kill(-j->pgid,SIGCONT);j->stopped=false;if(argv[0][0]=='b')return 0;pid_t pg=j->pgid,last=j->last_pid;char*cmd=strdup(j->command);size_t idx=(size_t)(j-jobs);free(j->command);jobs[idx]=jobs[--njobs];st=wait_foreground(pg,last,cmd);free(cmd);return st;}
	if(!strcmp(argv[0],"wait")){
		pid_t p;if(argc>1&&argv[1][0]=='%'){bool stopped;int id=atoi(argv[1]+1);for(i=0;i<(int)njobs;i++)if(jobs[i].id==id)break;if(i==(int)njobs)return 127;st=wait_group(jobs[i].pgid,jobs[i].last_pid,&stopped);if(!stopped){free(jobs[i].command);jobs[i]=jobs[--njobs];}return st;}
		if(argc==1){while(njobs){bool stopped;st=wait_group(jobs[njobs-1].pgid,jobs[njobs-1].last_pid,&stopped);if(stopped)return st;free(jobs[njobs-1].command);njobs--;}return st;}
		p=(pid_t)atoll(argv[1]);do p=waitpid(p,&st,0);while(p<0&&errno==EINTR);if(p<0)return 127;return WIFEXITED(st)?WEXITSTATUS(st):(WIFSIGNALED(st)?128+WTERMSIG(st):0);
	}
	if(!strcmp(argv[0],"exit")){st=argc>1?atoi(argv[1]):last_status;if(child)exit(st);should_exit=true;exit_status=st;return st;}
	if(!strcmp(argv[0],"exec")){if(argc<2)return 0;char**env=build_env();exec_external(argv[1],argv+1,env);fdprintf(2,"sh: %s: %s\n",argv[1],strerror(errno));free_env(env);return 126;}
	if(!strcmp(argv[0],".")||!strcmp(argv[0],"source")){char*text;if(argc<2)return 2;if(!(text=read_file(argv[1])))return 1;st=eval_text(text);free(text);return st;}
	*found=false;return 0;
}

static void child_signals(void){signal(SIGINT,SIG_DFL);signal(SIGQUIT,SIG_DFL);signal(SIGTSTP,SIG_DFL);signal(SIGTTIN,SIG_DFL);signal(SIGTTOU,SIG_DFL);signal(SIGCHLD,SIG_DFL);}

static int run_simple(node*n,bool child){
	size_t argc,assigns;char**argv=expand_argv(n,&argc,&assigns);bool found=false;int st,saved[10],i;
	if(!argv)return 1;
	if(child){apply_assignments(argv,assigns,true);if(apply_redirs(n->redirs,NULL)<0){free_argv(argv);return 1;}st=builtin((int)(argc-assigns),argv+assigns,in_subshell,&found);if(found){free_argv(argv);return st;}if(argc==assigns){free_argv(argv);return 0;}char**env=build_env();exec_external(argv[assigns],argv+assigns,env);st=errno;fdprintf(2,"sh: %s: %s\n",argv[assigns],strerror(st));free_env(env);free_argv(argv);return st==ENOENT?127:126;}
	for(i=0;i<10;i++)saved[i]=-2;
	if(argc==assigns||builtin_name(argv[assigns])){
		apply_assignments(argv,assigns,false);
		if(apply_redirs(n->redirs,saved)<0)st=1;
		else if(argc==assigns)st=0;
		else st=builtin((int)(argc-assigns),argv+assigns,in_subshell,&found);
		restore_redirs(saved);free_argv(argv);return st;
	}
	pid_t pid=fork();if(pid==0){if(!in_subshell)setpgid(0,0);in_subshell=true;child_signals();st=run_simple(n,true);exit(st);}if(pid<0){free_argv(argv);return 1;}if(in_subshell)st=wait_one(pid);else{setpgid(pid,pid);st=wait_foreground(pid,pid,argv[assigns]);}free_argv(argv);return st;
}

static int run_pipeline(node*n,bool background){
	int pipes[2],prev=-1,st=0;pid_t pgid=in_subshell?getpgrp():0,pid,last=0,*children=NULL;size_t i;
	if(in_subshell&&!(children=malloc(n->count*sizeof(*children))))return 1;
	for(i=0;i<n->count;i++){
		if(i+1<n->count&&pipe(pipes)<0){free(children);return 1;}
		pid=fork();if(pid==0){if(!in_subshell){if(!pgid)pgid=getpid();setpgid(0,pgid);}in_subshell=true;child_signals();if(prev>=0){dup2(prev,0);close(prev);}if(i+1<n->count){close(pipes[0]);dup2(pipes[1],1);close(pipes[1]);}exit(execute(n->items[i],true));}
		if(pid<0){free(children);return 1;}
		last=pid;if(in_subshell)children[i]=pid;
		if(!pgid)pgid=pid;
		if(!in_subshell)setpgid(pid,pgid);
		if(prev>=0)close(prev);
		if(i+1<n->count){close(pipes[1]);prev=pipes[0];}
	}
	if(background){if(!in_subshell)add_job(pgid,last,"pipeline",false);free(children);return 0;}
	if(in_subshell){for(i=0;i<n->count;i++){int one=wait_one(children[i]);if(children[i]==last)st=one;}free(children);return st;}
	return wait_foreground(pgid,last,"pipeline");
}

static int execute_inner(node*n,bool child){
	int st=0;if(!n)return 0;
	if(n->type!=NODE_SIMPLE&&n->redirs){redir*r=n->redirs;int saved[10],i;for(i=0;i<10;i++)saved[i]=-2;n->redirs=NULL;if(apply_redirs(r,saved)<0)st=1;else st=execute(n,child);restore_redirs(saved);n->redirs=r;return st;}
	switch(n->type){
		case NODE_SIMPLE:return run_simple(n,child);
		case NODE_SEQ:st=execute(n->a,false);if(!should_exit)st=execute(n->b,false);return st;
		case NODE_AND:st=execute(n->a,false);return st==0?execute(n->b,false):st;
		case NODE_OR:st=execute(n->a,false);return st!=0?execute(n->b,false):st;
		case NODE_PIPE:return run_pipeline(n,false);
		case NODE_BG:if(n->a&&n->a->type==NODE_PIPE)return run_pipeline(n->a,true);else{pid_t pid=fork();if(pid==0){if(!in_subshell)setpgid(0,0);in_subshell=true;child_signals();exit(execute(n->a,true));}if(pid<0)return 1;if(!in_subshell){setpgid(pid,pid);add_job(pid,pid,"background",false);}return 0;}
		case NODE_SUBSHELL:{pid_t pid=fork();if(pid==0){if(!in_subshell)setpgid(0,0);in_subshell=true;child_signals();exit(execute(n->a,false));}if(pid<0)return 1;if(in_subshell)return wait_one(pid);setpgid(pid,pid);return wait_foreground(pid,pid,"subshell");}
		case NODE_GROUP:return execute(n->a,false);
		case NODE_NOT:return execute(n->a,false)==0?1:0;
		case NODE_IF:st=execute(n->a,false);return st==0?execute(n->b,false):execute(n->c,false);
		case NODE_WHILE:while((st=execute(n->a,false))==0&&!should_exit)st=execute(n->b,false);return st;
		case NODE_UNTIL:while((st=execute(n->a,false))!=0&&!should_exit)st=execute(n->b,false);return st;
		case NODE_FOR:{size_t i;if(n->nvalues)for(i=0;i<n->nvalues&&!should_exit;i++){char*x=expand_word(n->values[i]);set_var(n->name,x,false);free(x);st=execute(n->a,false);}else for(i=0;i<(size_t)shell_argc&&!should_exit;i++){set_var(n->name,shell_argv[i],false);st=execute(n->a,false);}return st;}
	}
	return st;
}

static int execute(node*n,bool child){int st=execute_inner(n,child);last_status=st;return st;}

static void free_node(node*n){
	redir*r,*next;size_t i;if(!n)return;
	free_node(n->a);free_node(n->b);free_node(n->c);
	for(i=0;i<n->count;i++)free_node(n->items[i]);
	for(i=0;i<n->nwords;i++)free(n->words[i]);
	for(i=0;i<n->nvalues;i++)free(n->values[i]);
	for(r=n->redirs;r;r=next){next=r->next;free(r->word);free(r);}
	free(n->items);free(n->words);free(n->name);free(n->values);free(n);
}

static void free_lexer(lexer*l){size_t i;for(i=0;i<l->n;i++)free(l->t[i].text);free(l->t);}
static int eval_text(const char*text){lexer l;node*n;int st;if(lex_script(&l,text)<0){fdprintf(2,"sh: %s\n",l.error?:"lexer error");free_lexer(&l);return 2;}n=parse_list(&l,NULL,0);if(l.error){fdprintf(2,"sh: %s\n",l.error);free_node(n);free_lexer(&l);return 2;}st=execute(n,false);last_status=st;free_node(n);free_lexer(&l);return st;}

static char*history[64];static size_t history_count;
static void redraw(const char*prompt,const char*buf,size_t len,size_t pos){char esc[32];write(1,"\r\033[2K",5);write(1,prompt,strlen(prompt));write(1,buf,len);if(len>pos){snprintf(esc,sizeof(esc),"\033[%zuD",len-pos);write(1,esc,strlen(esc));}}

struct sh_dirent64{uint64_t ino;int64_t off;uint16_t reclen;uint8_t type;char name[];};

static bool command_position(const char*buf,size_t start){
	while(start&&((buf[start-1]==' ')||(buf[start-1]=='\t')))start--;
	return start==0||strchr(";|&(",buf[start-1])!=NULL;
}

static void complete_line(char*buf,size_t*len,size_t*pos,size_t size,const char*prompt){
	char dir[1024],data[1024];char**matches=NULL;size_t start=*pos,slash=(size_t)-1,leaf,count=0,cap=0,common,i,add;ssize_t got,off;int fd;bool match_dir=false;
	while(start&&buf[start-1]!=' '&&buf[start-1]!='\t'&&!strchr(";|&()<>",buf[start-1]))start--;
	for(i=start;i<*pos;i++){if(buf[i]=='\''||buf[i]=='"'||buf[i]=='\\'){write(1,"\a",1);return;}if(buf[i]=='/')slash=i;}
	if(slash!=(size_t)-1){size_t n=slash-start;if(n==0)strlcpy(dir,"/",sizeof(dir));else{if(n>=sizeof(dir)){write(1,"\a",1);return;}memcpy(dir,buf+start,n);dir[n]=0;}leaf=slash+1;}
	else{strlcpy(dir,command_position(buf,start)?"/bin":".",sizeof(dir));leaf=start;}
	if((fd=open(dir,O_RDONLY|O_DIRECTORY))<0){write(1,"\a",1);return;}
	while((got=getdents64(fd,data,sizeof(data)))>0)for(off=0;off<got;){
		struct sh_dirent64*d=(void*)(data+off);size_t n=strlen(d->name),prefix=*pos-leaf;off+=d->reclen;
		if((!strcmp(d->name,".")||!strcmp(d->name,".."))||n<prefix||memcmp(d->name,buf+leaf,prefix))continue;
		if(count==cap){size_t next=cap?cap*2:16;char**v=realloc(matches,next*sizeof(*v));if(!v)goto out;matches=v;cap=next;}
		if(!(matches[count]=strdup(d->name)))goto out;
		match_dir=d->type==4;count++;
	}
	if(!count){write(1,"\a",1);goto out;}
	common=strlen(matches[0]);for(i=1;i<count;i++){size_t n=0;while(n<common&&matches[0][n]==matches[i][n])n++;common=n;}
	add=common-(*pos-leaf);if(count==1&&match_dir)add++;
	if(*len+add>=size){write(1,"\a",1);goto out;}
	if(add){size_t base=*pos-leaf;memmove(buf+*pos+add,buf+*pos,*len-*pos+1);memcpy(buf+*pos,matches[0]+base,common-base);if(count==1&&match_dir)buf[*pos+add-1]='/';*pos+=add;*len+=add;}
	if(count>1&&add==0){write(1,"\r\n",2);for(i=0;i<count;i++){write(1,matches[i],strlen(matches[i]));write(1,i+1==count?"\r\n":"  ",2);}redraw(prompt,buf,*len,*pos);}
out:
	close(fd);for(i=0;i<count;i++)free(matches[i]);free(matches);
}

static char*interactive_line(void){
	char*buf=malloc(4096);size_t len=0,pos=0,hpos=history_count;const char*prompt=get_var("PS1");struct termios raw=shell_termios;if(!buf)return NULL;buf[0]=0;
	raw.c_lflag&=~(ICANON|ECHO|ISIG);raw.c_cc[VMIN]=1;raw.c_cc[VTIME]=0;tcsetattr(0,TCSANOW,&raw);write(1,prompt,strlen(prompt));
	while(1){unsigned char c;if(read(0,&c,1)<=0){free(buf);tcsetattr(0,TCSANOW,&shell_termios);return NULL;}
		if(c=='\r'||c=='\n'){write(1,"\r\n",2);break;}
		if(c==4&&len==0){free(buf);tcsetattr(0,TCSANOW,&shell_termios);return NULL;}
		if(c==1)pos=0;else if(c==5)pos=len;else if(c==2&&pos)pos--;else if(c==6&&pos<len)pos++;
		else if(c==4&&pos<len){memmove(buf+pos,buf+pos+1,len-pos);len--;}
		else if(c==11){len=pos;buf[len]=0;}else if(c==21){memmove(buf,buf+pos,len-pos);len-=pos;pos=0;buf[len]=0;}
		else if(c==23){while(pos&&buf[pos-1]==' ')memmove(buf+pos-1,buf+pos,len-pos+1),pos--,len--;while(pos&&buf[pos-1]!=' ')memmove(buf+pos-1,buf+pos,len-pos+1),pos--,len--;}
		else if(c==12){write(1,"\033[H\033[2J",7);}
		else if(c==9)complete_line(buf,&len,&pos,4096,prompt);
		else if(c==16&&hpos){hpos--;strlcpy(buf,history[hpos],4096);len=pos=strlen(buf);}
		else if(c==14){if(hpos<history_count)hpos++;if(hpos==history_count)buf[0]=0;else strlcpy(buf,history[hpos],4096);len=pos=strlen(buf);}
		else if((c==127||c==8)&&pos){memmove(buf+pos-1,buf+pos,len-pos+1);pos--;len--;}
		else if(c==27){unsigned char a,b;if(read(0,&a,1)>0&&a=='['&&read(0,&b,1)>0){if(b=='D'&&pos)pos--;else if(b=='C'&&pos<len)pos++;else if(b=='A'&&hpos){hpos--;strlcpy(buf,history[hpos],4096);len=pos=strlen(buf);}else if(b=='B'){if(hpos<history_count)hpos++;if(hpos==history_count)buf[0]=0;else strlcpy(buf,history[hpos],4096);len=pos=strlen(buf);}else if(b=='H')pos=0;else if(b=='F')pos=len;else if(b=='3'){read(0,&a,1);if(pos<len)memmove(buf+pos,buf+pos+1,len-pos),len--;}}}
		else if(c==3){len=pos=0;buf[0]=0;last_status=130;write(1,"^C\r\n",4);write(1,prompt,strlen(prompt));continue;}
		else if(c>=32&&len<4095){memmove(buf+pos+1,buf+pos,len-pos+1);buf[pos++]=(char)c;len++;}
		redraw(prompt,buf,len,pos);
	}
	tcsetattr(0,TCSANOW,&shell_termios);if(len){if(history_count==ARRAY_SIZE(history)){free(history[0]);memmove(history,history+1,(history_count-1)*sizeof(*history));history_count--;}history[history_count++]=strdup(buf);}return buf;
}

static char*read_all_fd(int fd){
	char*b=NULL,*n;size_t used=0,cap=0;ssize_t got;
	while(1){
		if(used+2048+1>cap){size_t next=cap?cap*2:2048;if(!(n=realloc(b,next))){free(b);errno=ENOMEM;return NULL;}b=n;cap=next;}
		got=read(fd,b+used,cap-used-1);if(got<0&&errno==EINTR)continue;if(got<0){free(b);return NULL;}if(got==0)break;used+=(size_t)got;
	}
	if(!b&&!(b=malloc(1)))return NULL;
	b[used]=0;return b;
}

static char*read_file(const char*path){int fd=open(path,O_RDONLY);char*b;if(fd<0)return NULL;b=read_all_fd(fd);close(fd);return b;}

static void init_vars(char*argv0){size_t i;char cwd[2048];set_var("0",argv0,true);set_var("PATH","/bin:/sbin",true);set_var("HOME","/",true);set_var("TERM","linux",true);set_var("PS1","$ ",false);if(getcwd(cwd,sizeof(cwd)))set_var("PWD",cwd,true);if(environ)for(i=0;environ[i];i++){char*e=strdup(environ[i]),*eq=e?strchr(e,'='):NULL;if(eq){*eq=0;set_var(e,eq+1,true);}free(e);}}

static void init_job_control(void){
	if(!interactive)return;
	shell_pid=getpid();if(setsid()<0&&errno!=EPERM)setpgid(0,0);shell_pgid=getpgrp();ioctl(0,TIOCSCTTY,0);tcsetpgrp(0,shell_pgid);tcgetattr(0,&shell_termios);
	signal(SIGINT,SIG_IGN);signal(SIGQUIT,SIG_IGN);signal(SIGTSTP,SIG_IGN);signal(SIGTTIN,SIG_IGN);signal(SIGTTOU,SIG_IGN);
}

int main(int argc,char**argv){
	char*text=NULL,*line;int i=1;init_vars(argv[0]);shell_pid=getpid();interactive=isatty(0);init_job_control();
	if(i<argc&&!strcmp(argv[i],"-c")){if(i+1>=argc)return 2;text=argv[i+1];if(i+2<argc){set_var("0",argv[i+2],true);if(set_positional(argc-i-3,argv+i+3)<0)return 1;}else if(set_positional(0,NULL)<0)return 1;last_status=eval_text(text);return should_exit?exit_status:last_status;}
	if(i<argc){set_var("0",argv[i],true);if(set_positional(argc-i-1,argv+i+1)<0)return 1;text=read_file(argv[i]);if(!text){fdprintf(2,"sh: %s: %s\n",argv[i],strerror(errno));return 127;}last_status=eval_text(text);free(text);return should_exit?exit_status:last_status;}
	if(set_positional(0,NULL)<0)return 1;
	if(!interactive){text=read_all_fd(0);if(!text)return 1;last_status=eval_text(text);free(text);return should_exit?exit_status:last_status;}
	while(!should_exit){reap_jobs();line=interactive_line();if(!line)break;if(*line)last_status=eval_text(line);free(line);}
	putchar('\n');return should_exit?exit_status:last_status;
}
