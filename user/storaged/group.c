/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The groups of the system, as /etc/group holds them: a name and the
 * number it stands for.
 */

#include"storaged-private.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

/*
 * The number a group is known by, read out of /etc/group. A group that is
 * not there has no number, and the caller is told so rather than given
 * one that means nothing.
 */
bool storaged_group_id(const char*name,gid_t*gid){
	FILE*file;
	char line[256];
	bool found=false;
	if(!name||!name[0]||!gid){errno=EINVAL;return false;}
	if(!(file=fopen("/etc/group","r")))return false;
	while(fgets(line,sizeof(line),file)){
		char*fields[4];
		size_t count=0;
		char*at=line,*end;
		/* The line ends at its newline, or at the end of the file. */
		if((end=strchr(at,'\n')))*end=0;
		if(!*at||*at=='#')continue;
		/* name:password:number:members */
		fields[count++]=at;
		for(char*p=at;*p&&count<4U;p++)if(*p==':'){
			*p=0;
			fields[count++]=p+1;
		}
		if(count<3U)continue;
		if(strcmp(fields[0],name))continue;
		{
			char*stop=NULL;
			unsigned long value;
			if(fields[2][0]<'0'||fields[2][0]>'9')break;
			errno=0;
			value=strtoul(fields[2],&stop,10);
			if(errno||!stop||*stop)break;
			*gid=(gid_t)value;
			found=true;
		}
		break;
	}
	fclose(file);
	return found;
}
