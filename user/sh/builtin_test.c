/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* POSIX test and [ builtin. */
#include"sh.h"
#include<limits.h>

static bool unary(const char*operator,const char*operand,bool*known){
	struct stat info;
	char*end;
	long fd;
	*known=true;
	if(!strcmp(operator,"-n"))return operand[0]!=0;
	if(!strcmp(operator,"-z"))return operand[0]==0;
	if(!strcmp(operator,"-t")){
		if(!operand[0])return false;
		errno=0;
		fd=strtol(operand,&end,10);
		return !errno&&!*end&&fd>=0&&(long)(int)fd==fd&&isatty((int)fd);
	}
	if(!strcmp(operator,"-L")||!strcmp(operator,"-h"))
		return lstat(operand,&info)==0&&S_ISLNK(info.st_mode);
	if(!strcmp(operator,"-r"))return faccessat(
		AT_FDCWD,operand,R_OK,AT_EACCESS)==0;
	if(!strcmp(operator,"-w"))return faccessat(
		AT_FDCWD,operand,W_OK,AT_EACCESS)==0;
	if(!strcmp(operator,"-x"))return faccessat(
		AT_FDCWD,operand,X_OK,AT_EACCESS)==0;
	if(strcmp(operator,"-b")&&strcmp(operator,"-c")&&strcmp(operator,"-d")&&
		strcmp(operator,"-e")&&strcmp(operator,"-f")&&strcmp(operator,"-g")&&
		strcmp(operator,"-p")&&strcmp(operator,"-s")&&strcmp(operator,"-S")&&
		strcmp(operator,"-u")&&strcmp(operator,"-k")&&strcmp(operator,"-O")&&
		strcmp(operator,"-G")){
		*known=false;
		return false;
	}
	if(stat(operand,&info)<0)return false;
	if(!strcmp(operator,"-b"))return S_ISBLK(info.st_mode);
	if(!strcmp(operator,"-c"))return S_ISCHR(info.st_mode);
	if(!strcmp(operator,"-d"))return S_ISDIR(info.st_mode);
	if(!strcmp(operator,"-e"))return true;
	if(!strcmp(operator,"-f"))return S_ISREG(info.st_mode);
	if(!strcmp(operator,"-g"))return info.st_mode&S_ISGID;
	if(!strcmp(operator,"-p"))return S_ISFIFO(info.st_mode);
	if(!strcmp(operator,"-s"))return info.st_size>0;
	if(!strcmp(operator,"-S"))return S_ISSOCK(info.st_mode);
	if(!strcmp(operator,"-u"))return info.st_mode&S_ISUID;
	if(!strcmp(operator,"-k"))return info.st_mode&S_ISVTX;
	if(!strcmp(operator,"-O"))return info.st_uid==geteuid();
	if(!strcmp(operator,"-G"))return info.st_gid==getegid();
	*known=false;
	return false;
}

static bool parse_integer(const char*text,long long*value){
	char*end;
	const char*start=text;
	while(*start==' '||*start=='\t'||*start=='\n')start++;
	if(*start=='+'||*start=='-'){
		if(start[1]<'0'||start[1]>'9')return false;
	}else if(*start<'0'||*start>'9')return false;
	errno=0;
	*value=strtoll(start,&end,10);
	if(errno==ERANGE)return false;
	while(*end==' '||*end=='\t'||*end=='\n')end++;
	return !*end;
}

static bool binary(
	const char*left,const char*operator,const char*right,bool*known,bool*bad
){
	long long a=0,b=0;
	struct stat first,second;
	*known=true;
	if(!strcmp(operator,"=")||!strcmp(operator,"=="))
		return !strcmp(left,right);
	if(!strcmp(operator,"!="))return strcmp(left,right)!=0;
	if(!strcmp(operator,"-ef"))
		return stat(left,&first)==0&&stat(right,&second)==0&&
			first.st_dev==second.st_dev&&first.st_ino==second.st_ino;
	if(!strcmp(operator,"-nt")||!strcmp(operator,"-ot")){
		bool have_left=stat(left,&first)==0,have_right=stat(right,&second)==0;
		bool newer=operator[1]=='n';
		if(newer)return have_left&&(!have_right||first.st_mtime>second.st_mtime);
		return have_right&&(!have_left||first.st_mtime<second.st_mtime);
	}
	if(!strcmp(operator,"-a"))return left[0]&&right[0];
	if(!strcmp(operator,"-o"))return left[0]||right[0];
	if(strcmp(operator,"-eq")&&strcmp(operator,"-ne")&&
	   strcmp(operator,"-lt")&&strcmp(operator,"-le")&&
	   strcmp(operator,"-gt")&&strcmp(operator,"-ge")){
		*known=false;
		return false;
	}
	if(!parse_integer(left,&a)||!parse_integer(right,&b)){
		sh_fdprintf(
			2,"sh: test: %s: integer expression expected\n",
			parse_integer(left,&a)?right:left
		);
		*bad=true;
		return false;
	}
	if(!strcmp(operator,"-eq"))return a==b;
	if(!strcmp(operator,"-ne"))return a!=b;
	if(!strcmp(operator,"-lt"))return a<b;
	if(!strcmp(operator,"-le"))return a<=b;
	if(!strcmp(operator,"-gt"))return a>b;
	if(!strcmp(operator,"-ge"))return a>=b;
	*known=false;
	return false;
}

typedef struct test_parser{
	char**argv;
	int position;
	int end;
	bool error;
	bool reported;
}test_parser;

static bool parse_or(test_parser*parser);

static bool parse_primary(test_parser*parser){
	char**argv=parser->argv;
	int at=parser->position,left=parser->end-at;
	bool known,bad=false,result;
	if(left<=0){
		parser->error=true;
		return false;
	}
	if(!strcmp(argv[at],"(")&&left>1){
		parser->position++;
		result=parse_or(parser);
		if(parser->position>=parser->end||strcmp(argv[parser->position],")"))
			parser->error=true;
		else parser->position++;
		return result;
	}
	if(!strcmp(argv[at],"!")&&left>1){
		parser->position++;
		return !parse_primary(parser);
	}
	// -a and -o are joined by parse_and and parse_or, never primaries
	if(left>=3&&strcmp(argv[at+1],"-a")&&strcmp(argv[at+1],"-o")){
		result=binary(argv[at],argv[at+1],argv[at+2],&known,&bad);
		if(bad){
			parser->error=parser->reported=true;
			return false;
		}
		if(known){
			parser->position+=3;
			return result;
		}
	}
	if(left>=2){
		result=unary(argv[at],argv[at+1],&known);
		if(known){
			parser->position+=2;
			return result;
		}
	}
	parser->position++;
	return argv[at][0]!=0;
}

static bool parse_and(test_parser*parser){
	bool result=parse_primary(parser),next;
	while(!parser->error&&parser->position<parser->end&&
	      !strcmp(parser->argv[parser->position],"-a")){
		parser->position++;
		next=parse_primary(parser);
		result=result&&next;
	}
	return result;
}

static bool parse_or(test_parser*parser){
	bool result=parse_and(parser),next;
	while(!parser->error&&parser->position<parser->end&&
	      !strcmp(parser->argv[parser->position],"-o")){
		parser->position++;
		next=parse_and(parser);
		result=result||next;
	}
	return result;
}

/* the POSIX rules for one to four operands, then the general grammar */
static bool evaluate(char**v,int n,test_parser*parser){
	bool known,bad=false,result;
	if(n==0)return false;
	if(n==1)return v[0][0]!=0;
	if(n==2){
		if(!strcmp(v[0],"!"))return !v[1][0];
		result=unary(v[0],v[1],&known);
		if(!known)parser->error=true;
		return result;
	}
	if(n==3){
		result=binary(v[0],v[1],v[2],&known,&bad);
		if(bad){
			parser->error=parser->reported=true;
			return false;
		}
		if(known)return result;
		if(!strcmp(v[0],"!"))return !evaluate(v+1,2,parser);
		if(!strcmp(v[0],"(")&&!strcmp(v[2],")"))
			return evaluate(v+1,1,parser);
		parser->error=true;
		return false;
	}
	if(n==4){
		if(!strcmp(v[0],"!"))return !evaluate(v+1,3,parser);
		if(!strcmp(v[0],"(")&&!strcmp(v[3],")"))
			return evaluate(v+1,2,parser);
	}
	parser->argv=v;
	parser->position=0;
	parser->end=n;
	result=parse_or(parser);
	if(parser->position<n)parser->error=true;
	return result;
}

int sh_builtin_test(int argc,char**argv){
	test_parser parser={argv,1,argc,false,false};
	bool result;
	if(argc>0&&!strcmp(argv[0],"[")){
		if(argc<2||strcmp(argv[argc-1],"]")){
			sh_fdprintf(2,"sh: [: missing ]\n");
			return 2;
		}
		argc--;
	}
	if(argc<=1)return 1;
	result=evaluate(argv+1,argc-1,&parser);
	if(parser.error){
		if(!parser.reported)sh_fdprintf(2,"sh: %s: syntax error\n",argv[0]);
		return 2;
	}
	return result?0:1;
}
