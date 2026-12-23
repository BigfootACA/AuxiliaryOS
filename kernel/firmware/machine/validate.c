/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Structural checks, fitting and selection of machine descriptions
 * (docs/design/machine-description.md sections 4.1, 5.1 and 6.1). Shared by the
 * kernel and the build-time checker, so it uses only libfdt and libc.
 */

#ifndef MACHINE_DESCRIPTION_HOST
#include<defines.h>
#endif
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/firmware/machine-description.h>

#define FAIL(...) do{if(error&&error_size)snprintf(error,error_size,__VA_ARGS__);return EINVAL;}while(0)

static bool is_match(const char*name){return !strncmp(name,"match-",6);}

/* Every NUL-terminated string of a list is non-empty and at most 255 bytes. */
static bool string_list(const char*p,int len){
	if(!p||len<=0||p[len-1])return false;
	for(int at=0;at<len;){
		size_t n=strnlen(p+at,(size_t)(len-at));
		if(!n||n>MACHINE_DESCRIPTION_MAX_STRING)return false;
		at+=(int)n+1;
	}
	return true;
}

static bool string_property(const char*name){
	size_t n=strlen(name);
	return !strcmp(name,"compatible")||!strcmp(name,"model")||!strcmp(name,"match")||
		!strcmp(name,"target-compatible")||!strcmp(name,"target-path")||!strcmp(name,"status")||
		(n>5&&!strcmp(name+n-5,"-node"));
}

/*
 * The smbios section keeps its own schema, which uses phandles between tables
 * and numeric fields such as status. Phandles and string rules apply to every
 * other section, so no node a consumer can look up carries a phandle.
 */
static int check_properties(const void*blob,int node,const char*path,bool smbios,bool table,char*error,size_t error_size){
	int prop;
	fdt_for_each_property_offset(prop,blob,node){
		const char*name;
		int len;
		const void*value=fdt_getprop_by_offset(blob,prop,&name,&len);
		if((!value&&len<0)||!name)FAIL("%s: unreadable property",path);
		if(len>(int)MACHINE_DESCRIPTION_MAX_VALUE)FAIL("%s/%s: value longer than %u bytes",path,name,MACHINE_DESCRIPTION_MAX_VALUE);
		if(smbios){
			/* SMBIOS phandles only name tables, the direct children of /smbios. */
			if(!table&&(!strcmp(name,"phandle")||!strcmp(name,"linux,phandle")))
				FAIL("%s: only /smbios/table@N nodes carry phandles",path);
			continue;
		}
		if(!strcmp(name,"phandle")||!strcmp(name,"linux,phandle"))FAIL("%s: phandles are not allowed outside smbios",path);
		if(string_property(name)&&!string_list(value,len))FAIL("%s/%s: not a valid string",path,name);
	}
	return 0;
}

static int check_entry(const void*blob,int entry,char*error,size_t error_size){
	const char*name=fdt_get_name(blob,entry,NULL);
	if(!name)FAIL("unnamed devices entry");
	bool by_compatible=fdt_getprop(blob,entry,"target-compatible",NULL)!=NULL;
	bool by_path=fdt_getprop(blob,entry,"target-path",NULL)!=NULL;
	const char*match=fdt_getprop(blob,entry,"match",NULL);
	if(by_compatible==by_path)FAIL("devices/%s: needs exactly one of target-compatible and target-path",name);
	if(by_compatible&&!match)FAIL("devices/%s: target-compatible requires match",name);
	if(match){
		if(!is_match(match))FAIL("devices/%s: match must name a match-* node",name);
		int node=fdt_subnode_offset(blob,0,match);
		if(node<0)FAIL("devices/%s: match %s does not exist",name,match);
	}
	return 0;
}

int machine_description_validate(const void*blob,size_t size,char*error,size_t error_size){
	if(error&&error_size)*error=0;
	if(!blob||size<sizeof(struct fdt_header))FAIL("truncated description");
	if(size>MACHINE_DESCRIPTION_MAX_SIZE)FAIL("description larger than %u bytes",MACHINE_DESCRIPTION_MAX_SIZE);
	if(fdt_check_full(blob,size))FAIL("not a valid FDT");
	/* Before version 17, libfdt names a node only if it holds a '/': every name must be readable. */
	if(fdt_version(blob)<17)FAIL("FDT version %u is older than 17",(unsigned)fdt_version(blob));
	bool legacy=!fdt_node_check_compatible(blob,0,MACHINE_DESCRIPTION_LEGACY_COMPATIBLE);
	if(!legacy&&fdt_node_check_compatible(blob,0,MACHINE_DESCRIPTION_COMPATIBLE))
		FAIL("root compatible is neither %s nor %s",MACHINE_DESCRIPTION_COMPATIBLE,MACHINE_DESCRIPTION_LEGACY_COMPATIBLE);
	/* Every node: depth, phandles, value and string limits. */
	int depth=0,node=0,smbios=fdt_subnode_offset(blob,0,"smbios");
	char path[256];
	bool in_smbios=false;
	/* fdt_next_node() leaves the root with depth -1 rather than an error. */
	for(;node>=0&&depth>=0;node=fdt_next_node(blob,node,&depth)){
		if(depth>MACHINE_DESCRIPTION_MAX_DEPTH)FAIL("node deeper than %u levels",MACHINE_DESCRIPTION_MAX_DEPTH);
		if(depth<=1)in_smbios=smbios>=0&&node==smbios;
		if(fdt_get_path(blob,node,path,sizeof(path)))snprintf(path,sizeof(path),"(node %d)",node);
		/* An SMBIOS table is a direct child of /smbios named table@N. */
		const char*name=fdt_get_name(blob,node,NULL);
		bool table=in_smbios&&depth==2&&name&&!strncmp(name,"table@",6)&&name[6];
		int r=check_properties(blob,node,path,in_smbios,table,error,error_size);
		if(r)return r;
	}
	if(node<0&&node!=-FDT_ERR_NOTFOUND)FAIL("not a valid FDT");
	/* Root sections. */
	unsigned matches=0;
	int child;
	fdt_for_each_subnode(child,blob,0){
		const char*name=fdt_get_name(blob,child,NULL);
		if(!name)FAIL("unnamed section");
		if(is_match(name)){
			int prop;
			bool any=false;
			if(fdt_first_subnode(blob,child)>=0)FAIL("%s: match nodes have no subnodes",name);
			fdt_for_each_property_offset(prop,blob,child)any=true;
			if(!any)FAIL("%s: empty match node",name);
			matches++;
		}else if(strcmp(name,"smbios")&&strcmp(name,"bluetooth")&&
			(legacy||(strcmp(name,"machine")&&strcmp(name,"devices"))))
			FAIL("unknown section /%s",name);
	}
	if(matches>MACHINE_DESCRIPTION_MAX_MATCHES)FAIL("more than %u match-* nodes",MACHINE_DESCRIPTION_MAX_MATCHES);
	if(!matches&&!fdt_getprop(blob,0,"fallback",NULL))FAIL("needs a match-* node or fallback");
	int devices=legacy?-1:fdt_subnode_offset(blob,0,"devices");
	if(devices>=0){
		unsigned count=0;
		fdt_for_each_subnode(child,blob,devices){
			if(++count>MACHINE_DESCRIPTION_MAX_DEVICES)FAIL("more than %u devices entries",MACHINE_DESCRIPTION_MAX_DEVICES);
			int r=check_entry(blob,child,error,error_size);
			if(r)return r;
		}
	}
	return 0;
}

int machine_description_fit(const void*blob,size_t size,const void*root,const char*board,
	struct machine_description_selection*fitted){
	int node,best=INT_MAX;
	size_t count=0;
	bool any=false,fitted_by_board=false;
	/* The whole structure is checked before any property is read. */
	if(!blob||size<sizeof(struct fdt_header)||fdt_check_header(blob)||fdt_totalsize(blob)>size||
		fdt_check_full(blob,fdt_totalsize(blob)))return EINVAL;
	if(root&&fdt_check_header(root))return EINVAL;
	if(fdt_version(blob)<17)return EINVAL;
	if(fitted)memset(fitted,0,sizeof(*fitted));
	fdt_for_each_subnode(node,blob,0){
		const char*name=fdt_get_name(blob,node,NULL);
		int prop,score=INT_MAX-1;
		bool fits=root!=NULL,has_board=false;
		if(!name)return EINVAL;
		if(!is_match(name))continue;
		any=true;
		fdt_for_each_property_offset(prop,blob,node){
			int len,other;
			const char*key=NULL;
			const char*p=fdt_getprop_by_offset(blob,prop,&key,&len);
			if(!p||!key||len<0)return EINVAL;
			const void*q=root?fdt_getprop(root,0,key,&other):NULL;
			if(!strcmp(key,"compatible")){
				if(!string_list(p,len))return EINVAL;
				for(int at=0;at<len;at+=(int)strlen(p+at)+1){
					int index=root?fdt_stringlist_search(root,0,key,p+at):-1;
					if(index<0)fits=false;
					else if(index<score)score=index;
				}
			}else if(!strcmp(key,"board")){
				if(has_board||len<2||strnlen(p,len)!=(size_t)len-1) return EINVAL;
				has_board=true;
				if(!board||strcmp(p,board))fits=false;
			}else if(!q||len!=other||memcmp(p,q,(size_t)len))fits=false;
		}
		if(!board&&has_board)fits=false;
		if(!fits)continue;
		if(score<best)best=score;
		if(fitted&&count<MACHINE_DESCRIPTION_MAX_MATCHES)fitted->fitted[count]=name;
		if(has_board)fitted_by_board=true;
		count++;
	}
	if(!count&&(any||!fdt_getprop(blob,0,"fallback",NULL)))return ENOENT;
	if(fitted){
		fitted->blob=blob;
		fitted->rank=best;
		fitted->fallback=fdt_getprop(blob,0,"fallback",NULL)!=NULL;
		fitted->by_board=fitted_by_board;
		fitted->fitted_count=count<MACHINE_DESCRIPTION_MAX_MATCHES?count:MACHINE_DESCRIPTION_MAX_MATCHES;
	}
	return 0;
}

int machine_description_select(const void*data,size_t size,const void*root,const char*board,
	struct machine_description_selection*out,machine_description_rejected rejected){
	const unsigned char*p=data;
	struct machine_description_selection best={0},current;
	bool found=false;
	char reason[160];
	if(!out||(!data&&size))return EINVAL;
	while(size>=sizeof(struct fdt_header)){
		if(fdt_check_header(p))return found?(*out=best,0):EINVAL;
		size_t n=fdt_totalsize(p),padded=(n+7)&~(size_t)7;
		if(n<sizeof(struct fdt_header)||n>size)return found?(*out=best,0):EINVAL;
		/* Validation comes first: a malformed description is never parsed further. */
		if(machine_description_validate(p,n,reason,sizeof(reason))){
			if(rejected)rejected(p,reason);
		}else if(!machine_description_fit(p,n,root,board,&current)){
			if(!current.fallback){
				if(!found||best.fallback||
					(current.by_board&&!best.by_board)||
					(current.by_board==best.by_board&&current.rank<best.rank)){
					best=current;
					found=true;
				}
			}else if(!found||(best.fallback&&current.rank<best.rank)){
				best=current;
				found=true;
			}
		}
		if(padded>=size)break;
		p+=padded,size-=padded;
	}
	if(!found)return ENOENT;
	*out=best;
	return 0;
}
