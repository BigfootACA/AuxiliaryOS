/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

/* POSIX test and [ builtin. */
#include"sh.h"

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
		strcmp(operator,"-u")){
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
	*known=false;
	return false;
}

static bool binary(
	const char*left,const char*operator,const char*right,bool*known
){
	long long a,b;
	*known=true;
	if(!strcmp(operator,"=")||!strcmp(operator,"=="))
		return !strcmp(left,right);
	if(!strcmp(operator,"!="))return strcmp(left,right)!=0;
	a=atoll(left);
	b=atoll(right);
	if(!strcmp(operator,"-eq"))return a==b;
	if(!strcmp(operator,"-ne"))return a!=b;
	if(!strcmp(operator,"-lt"))return a<b;
	if(!strcmp(operator,"-le"))return a<=b;
	if(!strcmp(operator,"-gt"))return a>b;
	if(!strcmp(operator,"-ge"))return a>=b;
	*known=false;
	return false;
}

int sh_builtin_test(int argc,char**argv){
	bool known,result=false;
	if(argc>0&&!strcmp(argv[0],"[")){
		if(argc<2||strcmp(argv[argc-1],"]")){
			sh_fdprintf(2,"sh: [: missing ]\n");
			return 2;
		}
		argc--;
	}
	if(argc<=1)return 1;
	if(argc==2)return argv[1][0]?0:1;
	if(argc==3){
		if(!strcmp(argv[1],"!"))return argv[2][0]?1:0;
		result=unary(argv[1],argv[2],&known);
		return known?(result?0:1):2;
	}
	if(argc==4){
		if(!strcmp(argv[1],"!")){
			result=unary(argv[2],argv[3],&known);
			return known?(result?1:0):2;
		}
		result=binary(argv[1],argv[2],argv[3],&known);
		return known?(result?0:1):2;
	}
	sh_fdprintf(2,"sh: %s: too many arguments\n",argv[0]);
	return 2;
}
