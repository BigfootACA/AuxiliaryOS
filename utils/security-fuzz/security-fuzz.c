/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Host fuzzing for the security parsers that take untrusted bytes: POSIX
 * ACL xattrs, xattr names and IPCBUS policy paths. The seed corpus is
 * mutated deterministically so a failure can be replayed with the same
 * iteration count.
 */
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/ipc/ipcbus-name.h>
#include<kernel/task/perm-acl.h>

#define ACL_BUFFER 2048U
#define PATH_BUFFER (IPCBUS_PATH_MAX+4U)
#define NAME_BUFFER (IPCBUS_NAME_MAX+4U)

static uint64_t random_state=UINT64_C(0x6a09e667f3bcc909);
static uint64_t checks,failures;
static uint64_t accepted_acls,accepted_paths,matched_xattrs;

static uint32_t random_u32(void){
	random_state^=random_state<<13;
	random_state^=random_state>>7;
	random_state^=random_state<<17;
	return (uint32_t)(random_state>>32);
}

static size_t random_below(size_t limit){
	return limit?random_u32()%limit:0;
}

static void fail(const char*what){
	if(failures<16)fprintf(stderr,"FAIL: %s\n",what);
	failures++;
}

static void check(bool ok,const char*what){
	checks++;
	if(!ok)fail(what);
}

static void mutate(uint8_t*buf,size_t*len,size_t cap){
	for(unsigned n=1+random_below(8);n;n--)switch(random_below(5)){
		case 0:
			if(*len)buf[random_below(*len)]^=(uint8_t)(1U<<random_below(8));
		break;
		case 1:
			if(*len)buf[random_below(*len)]=(uint8_t)random_u32();
		break;
		case 2:
			if(*len<cap){
				size_t at=random_below(*len+1);
				memmove(buf+at+1,buf+at,*len-at);
				buf[at]=(uint8_t)random_u32();
				(*len)++;
			}
		break;
		case 3:
			if(*len){
				size_t at=random_below(*len);
				memmove(buf+at,buf+at+1,*len-at-1);
				(*len)--;
			}
		break;
		default:*len=random_below(*len+1);break;
	}
}

static size_t acl_seed(uint8_t*buf,size_t cap){
	static const struct posix_acl_xattr_entry entries[]={
		{ACL_OTHER,0,ACL_UNDEFINED_ID},
		{ACL_GROUP,ACL_READ,60},
		{ACL_USER,ACL_READ|ACL_WRITE,1002},
		{ACL_MASK,ACL_READ|ACL_WRITE,ACL_UNDEFINED_ID},
		{ACL_GROUP_OBJ,ACL_READ,ACL_UNDEFINED_ID},
		{ACL_USER_OBJ,ACL_READ|ACL_WRITE,ACL_UNDEFINED_ID},
	};
	struct posix_acl_xattr_header header={POSIX_ACL_XATTR_VERSION};
	size_t size=posix_acl_xattr_size(sizeof(entries)/sizeof(entries[0]));
	if(size>cap)return 0;
	memcpy(buf,&header,sizeof(header));
	memcpy(buf+sizeof(header),entries,sizeof(entries));
	return size;
}

static bool acl_has_mask(const perm_acl*acl){
	for(uint32_t i=0;i<acl->count;i++)if(acl->ent[i].e_tag==ACL_MASK)return true;
	return false;
}

static void acl_mode_regressions(void){
	static const struct posix_acl_xattr_entry no_mask[]={
		{ACL_USER_OBJ,ACL_READ|ACL_WRITE,ACL_UNDEFINED_ID},
		{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
		{ACL_OTHER,ACL_READ,ACL_UNDEFINED_ID},
	};
	static const struct posix_acl_xattr_entry masked[]={
		{ACL_USER_OBJ,0,ACL_UNDEFINED_ID},
		{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
		{ACL_MASK,0,ACL_UNDEFINED_ID},
		{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	uint8_t buf[ACL_BUFFER],written[ACL_BUFFER];
	struct posix_acl_xattr_header header={POSIX_ACL_XATTR_VERSION};
	uint32_t mode;
	perm_acl*acl=NULL,*back=NULL;
	size_t size;

	size=posix_acl_xattr_size(sizeof(no_mask)/sizeof(no_mask[0]));
	memcpy(buf,&header,sizeof(header));
	memcpy(buf+sizeof(header),no_mask,sizeof(no_mask));
	mode=0666;
	check(!perm_acl_parse(buf,size,&acl)&&acl,
		"an ACL without a mask parses");
	if(acl)perm_acl_write(acl,&mode,written);
	check(acl&&!perm_acl_parse(written,perm_acl_size(acl),&back)&&back&&
		perm_acl_mode(back)==0606,
		"an ACL without a mask keeps its group bits when written with a mode");
	perm_acl_put(back);
	perm_acl_put(acl);
	back=NULL;
	acl=NULL;

	size=posix_acl_xattr_size(sizeof(masked)/sizeof(masked[0]));
	memcpy(buf,&header,sizeof(header));
	memcpy(buf+sizeof(header),masked,sizeof(masked));
	mode=0666;
	check(!perm_acl_parse(buf,size,&acl)&&acl,
		"an ACL with a mask parses");
	if(acl)perm_acl_write(acl,&mode,written);
	check(acl&&!perm_acl_parse(written,perm_acl_size(acl),&back)&&back&&
		perm_acl_mode(back)==0666,
		"an ACL with a mask takes its group bits from the mode");
	perm_acl_put(back);
	perm_acl_put(acl);
}

static void fuzz_acl(size_t iterations){
	uint8_t seed[ACL_BUFFER],buf[ACL_BUFFER],written[ACL_BUFFER];
	size_t seed_size=acl_seed(seed,sizeof(seed));
	acl_mode_regressions();
	for(size_t iteration=0;iteration<iterations;iteration++){
		perm_acl*acl=NULL,*back=NULL,*access=NULL;
		size_t size;
		uint32_t mode;
		int result;
		if(random_below(2)){
			size=random_below(sizeof(buf)+1);
			for(size_t i=0;i<size;i++)buf[i]=(uint8_t)random_u32();
		}else{
			size=seed_size;
			memcpy(buf,seed,size);
			mutate(buf,&size,sizeof(buf));
		}
		result=perm_acl_parse(buf,size,&acl);
		check(result==0||result==EINVAL||result==E2BIG||result==ENOMEM,
			"ACL parser returns a defined error");
		if(result){
			check(!acl,"a rejected ACL leaves no list behind");
			continue;
		}
		if(!acl){
			check(size==sizeof(struct posix_acl_xattr_header),
				"an empty ACL is only its header");
			continue;
		}
		accepted_acls++;
		check(acl->count>0&&acl->count<=PERM_ACL_MAX,
			"an accepted ACL has a bounded number of entries");
		check(perm_acl_size(acl)==posix_acl_xattr_size(acl->count),
			"an accepted ACL has its encoded size");
		mode=perm_acl_mode(acl);
		check(!(mode&~0777U),"an ACL mode has only permission bits");
		perm_acl_write(acl,NULL,written);
		check(!perm_acl_parse(written,perm_acl_size(acl),&back)&&back&&
			back->count==acl->count,"an ACL round trips through its xattr form");
		perm_acl_put(back);
		back=NULL;
		mode=(uint32_t)random_u32()&0777U;
		perm_acl_write(acl,&mode,written);
		uint32_t expected=(mode&0700U)|(mode&07U);
		expected|=acl_has_mask(acl)?mode&070U:perm_acl_mode(acl)&070U;
		check(!perm_acl_parse(written,perm_acl_size(acl),&back)&&back&&
			perm_acl_mode(back)==expected,
			"an ACL written with a mode reads back that mode");
		perm_acl_put(back);
		back=NULL;
		mode=(uint32_t)random_u32()&0777U;
		check(!perm_acl_inherit(acl,&mode,&access)&&!(mode&~0777U),
			"an ACL narrows a new file mode to permission bits");
		perm_acl_put(access);
		access=NULL;
		perm_acl_put(acl);
	}
}

static bool name_char(char c){
	return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.';
}

static bool valid_path(const char*path){
	size_t length=strlen(path),depth=0;
	const char*part;
	if(!length||path[0]!='/'||length>=IPCBUS_PATH_MAX)return false;
	if(length==1)return true;
	if(path[length-1]=='/')return false;
	for(part=path+1;;part++){
		const char*slash=strchr(part,'/');
		size_t n=slash?(size_t)(slash-part):strlen(part);
		if(!n)return false;
		if((n==1&&part[0]=='.')||(n==2&&part[0]=='.'&&part[1]=='.'))return false;
		for(size_t i=0;i<n;i++)if(!name_char(part[i]))return false;
		if(++depth>IPCBUS_PATH_DEPTH_MAX)return false;
		if(!slash)break;
		part=slash;
	}
	return true;
}

static bool valid_name(const char*name){
	size_t length=strlen(name);
	if(!length||length>=IPCBUS_NAME_MAX)return false;
	if(!strcmp(name,".")||!strcmp(name,".."))return false;
	for(size_t i=0;i<length;i++)if(!name_char(name[i]))return false;
	return true;
}

static void fuzz_path(size_t iterations){
	static const char*const paths[]={"/","/kernel","/kernel/device","/ktest/policy",
		"/a/b/c","/kernelx","/kernel/","//","/a/../b","/a//b","/a.b-c_d"};
	static const char*const names[]={"_","Ping","kernel","a","..","a/b","/x","x-y.z"};
	uint8_t path[PATH_BUFFER],name[NAME_BUFFER];
	for(size_t iteration=0;iteration<iterations;iteration++){
		size_t path_len,name_len;
		int result;
		if(random_below(2)){
			path_len=random_below(sizeof(path)-1);
			for(size_t i=0;i<path_len;i++)path[i]=(uint8_t)random_u32();
			path[path_len]=0;
		}else{
			const char*seed=paths[random_below(sizeof(paths)/sizeof(paths[0]))];
			path_len=strlen(seed);
			memcpy(path,seed,path_len);
			mutate(path,&path_len,sizeof(path)-1);
			path[path_len]=0;
		}
		if(random_below(2)){
			name_len=random_below(sizeof(name)-1);
			for(size_t i=0;i<name_len;i++)name[i]=(uint8_t)random_u32();
			name[name_len]=0;
		}else{
			const char*seed=names[random_below(sizeof(names)/sizeof(names[0]))];
			name_len=strlen(seed);
			memcpy(name,seed,name_len);
			mutate(name,&name_len,sizeof(name)-1);
			name[name_len]=0;
		}
		result=ipcbus_check_names((const char*)path,(const char*)name);
		check(result==0||result==EINVAL,
			"IPCBUS name parser returns defined results");
		if(!result){
			accepted_paths++;
			check(valid_path((const char*)path),"an accepted IPCBUS path is canonical");
			check(valid_name((const char*)name),"an accepted IPCBUS name is one component");
			check(!ipcbus_check_path((const char*)path),
				"an accepted path is accepted as a prefix");
		}
		result=ipcbus_check_path((const char*)path);
		check(result==0||result==EINVAL,
			"IPCBUS path parser returns defined results");
		if(!result)check(valid_path((const char*)path),
			"an accepted IPCBUS prefix is canonical");
		(void)ipcbus_kernel_name((const char*)path);
	}
}

static void fuzz_xattr_name(size_t iterations){
	static const char*const seeds[]={XATTR_NAME_POSIX_ACL_ACCESS,
		XATTR_NAME_POSIX_ACL_DEFAULT,"","system.posix_acl_access.extra",
		"system.posix_acl_defaultx","security.auxlabel"};
	uint8_t name[NAME_BUFFER];
	for(size_t iteration=0;iteration<iterations;iteration++){
		size_t length;
		int result,expected;
		if(random_below(2)){
			length=random_below(sizeof(name)-1);
			for(size_t i=0;i<length;i++)name[i]=(uint8_t)random_u32();
			name[length]=0;
		}else{
			const char*seed=seeds[random_below(sizeof(seeds)/sizeof(seeds[0]))];
			length=strlen(seed);
			memcpy(name,seed,length);
			mutate(name,&length,sizeof(name)-1);
			name[length]=0;
		}
		expected=!name[0]?-ERANGE:
			!strcmp((const char*)name,XATTR_NAME_POSIX_ACL_ACCESS)?ACL_TYPE_ACCESS:
			!strcmp((const char*)name,XATTR_NAME_POSIX_ACL_DEFAULT)?ACL_TYPE_DEFAULT:0;
		result=perm_acl_xattr_type((const char*)name);
		check(result==expected,"xattr names map to their ACL list only exactly");
		if(result)matched_xattrs++;
	}
}

int main(int argc,char**argv){
	unsigned long iterations=50000;
	char*end=NULL;
	if(argc!=1&&argc!=3){
		fprintf(stderr,"usage: %s [--iterations COUNT]\n",argv[0]);
		return 2;
	}
	if(argc==3){
		if(strcmp(argv[1],"--iterations"))return 2;
		errno=0;
		iterations=strtoul(argv[2],&end,10);
		if(errno||!end||*end||!iterations||iterations>1000000)return 2;
	}
	fuzz_acl(iterations);
	fuzz_path(iterations);
	fuzz_xattr_name(iterations);
	printf("security fuzz: %llu checks, %lu iterations each, %llu failures\n",
		(unsigned long long)checks,iterations,(unsigned long long)failures);
	printf("security fuzz: %llu valid ACLs, %llu valid paths, %llu known xattr names\n",
		(unsigned long long)accepted_acls,(unsigned long long)accepted_paths,
		(unsigned long long)matched_xattrs);
	return failures?1:0;
}
