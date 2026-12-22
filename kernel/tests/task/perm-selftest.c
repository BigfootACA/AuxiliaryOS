/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Unix permissions and POSIX access control lists, the rule files and
 * IPCBUS objects are both checked by: the permission bits, a list's named
 * users and groups under its mask, root, a list in its extended attribute
 * form and back, and what a new file takes from its folder's default list.
 */
#define TAG "perm-test"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/perm.h>
#include<kernel/ns/capable.h>

#define RWX (PERM_READ|PERM_WRITE|PERM_EXEC)

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static perm_cred user(uint32_t uid,uint32_t gid,uint32_t group){
	perm_cred cred={.uid=uid,.gid=gid};
	if(group){
		cred.groups[0]=group;
		cred.ngroups=1;
	}
	return cred;
}

typedef struct posix_acl_xattr_entry entry;

// n entries in their extended attribute form, with version
static size_t encode(const entry*ent,size_t n,uint32_t version,uint8_t*buf){
	struct posix_acl_xattr_header h={.a_version=version};
	memcpy(buf,&h,sizeof(h));
	memcpy(buf+sizeof(h),ent,n*sizeof(*ent));
	return posix_acl_xattr_size(n);
}

static int parse(const entry*ent,size_t n,perm_acl**out){
	uint8_t buf[posix_acl_xattr_size(16)];
	return perm_acl_parse(buf,encode(ent,n,POSIX_ACL_XATTR_VERSION,buf),out);
}

static void test_mode(void){
	perm_cred root = { .caps = NS_CAP_FULL }, owner = user(1000, 100, 0),
		  member = user(1001, 200, 100), other = user(1004, 300, 0);
	perm_cred limited = { .uid = 0, .gid = 0 };

	security_subject_capture(NULL,&root.security);
	limited.security=root.security;
	check(perm_check(&limited, 1000, 100, 0600, NULL, PERM_READ) == EACCES,
	      "root without capabilities follows DAC");
	check(!perm_check(&limited, 0, 100, 0600, NULL, PERM_READ),
	      "root without capabilities can use its owner permissions");
	limited.uid = 1001;
	limited.caps = 1ULL << NS_CAP_DAC_READ_SEARCH;
	check(!perm_check(&limited, 1000, 100, 0000, NULL, PERM_READ),
	      "DAC read capability permits reading another user's file");
	check(perm_check(&limited, 1000, 100, 0000, NULL, PERM_WRITE) == EACCES,
	      "DAC read capability does not permit writing");
	check(perm_check(&limited, 1000, 100, 0000, NULL,
			 PERM_EXEC | PERM_RUN) == EACCES,
	      "DAC read capability does not permit executing files");
	check(perm_check(&limited, 1000, 100, 0000, NULL, PERM_EXEC) == EACCES,
	      "DAC read capability does not permit file execute checks");
	check(!perm_check(&limited, 1000, 100, 0000, NULL,
			  PERM_EXEC | PERM_DIRECTORY),
	      "DAC read capability permits directory search");
	limited.caps = 1ULL << NS_CAP_DAC_OVERRIDE;
	check(!perm_check(&limited, 1000, 100, 0000, NULL,
			  PERM_READ | PERM_WRITE),
	      "DAC override capability permits read and write");
	check(perm_check(&limited, 1000, 100, 0000, NULL,
			 PERM_EXEC | PERM_RUN) == EACCES,
	      "DAC override does not execute files without an execute bit");
	check(!perm_check(&limited, 1000, 100, 0010, NULL,
			  PERM_EXEC | PERM_RUN),
	      "DAC override permits executing a file with an execute bit");
	check(!perm_check(&owner,1000,100,0640,NULL,PERM_READ|PERM_WRITE),"the owner goes by the owner bits");
	check(perm_check(&owner,1000,100,0040,NULL,PERM_READ)==EACCES,"even where the group may and the owner may not");
	check(!perm_check(&member,1000,100,0640,NULL,PERM_READ)&&perm_check(&member,1000,100,0640,NULL,PERM_WRITE)==EACCES,
		"a member of the group, by a supplementary group, goes by the group bits");
	check(perm_check(&other,1000,100,0640,NULL,PERM_READ)==EACCES&&!perm_check(&other,1000,100,0604,NULL,PERM_READ),
		"anyone else goes by the other bits");
	check(!perm_check(&root, 1000, 100, 0, NULL, RWX | PERM_DIRECTORY),
	      "root may search directories");
	check(perm_check(&root,1000,100,0644,NULL,PERM_EXEC|PERM_RUN)==EACCES&&!perm_check(&root,1000,100,0610,NULL,PERM_EXEC|PERM_RUN),
		"but runs only what someone may execute");
	check(perm_is_owner(&owner,1000)&&!perm_is_owner(&member,1000)&&perm_is_owner(&root,1000),"the owner and root change permissions");
	check(perm_may_chgrp(&member,100)&&!perm_may_chgrp(&member,300)&&perm_may_chgrp(&root,300),"an owner gives only to a group it is in");
	limited.uid=0;
	limited.caps=0;
	check(!perm_is_owner(&limited,1000),"uid zero without CAP_FOWNER is not owner");
	limited.uid=1001;
	limited.caps=1ULL<<NS_CAP_FOWNER;
	check(perm_is_owner(&limited,1000),"CAP_FOWNER permits ACL changes");
}

static void test_list(void){
	static const entry ent[]={
		{ACL_USER_OBJ,PERM_READ|PERM_WRITE,ACL_UNDEFINED_ID},
		{ACL_USER,RWX,1002},
		{ACL_GROUP_OBJ,PERM_READ,ACL_UNDEFINED_ID},
		{ACL_GROUP,PERM_WRITE,60},
		{ACL_MASK,PERM_READ|PERM_WRITE,ACL_UNDEFINED_ID},
		{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	static const entry unsorted[]={
		{ACL_OTHER,0,ACL_UNDEFINED_ID},
		{ACL_GROUP,PERM_WRITE,60},
		{ACL_USER,RWX,1002},
		{ACL_MASK,PERM_READ|PERM_WRITE,ACL_UNDEFINED_ID},
		{ACL_GROUP_OBJ,PERM_READ,ACL_UNDEFINED_ID},
		{ACL_USER_OBJ,PERM_READ|PERM_WRITE,ACL_UNDEFINED_ID},
	};
	perm_cred member=user(1001,200,100),named=user(1002,300,0),grouped=user(1003,300,60),other=user(1004,300,0);
	uint8_t buf[posix_acl_xattr_size(16)];
	perm_acl*acl,*back;
	uint32_t mode;
	int result=parse(unsorted,ARRAY_SIZE(unsorted),&acl);
	check(result==EINVAL,"reject an unsorted ACL");
	if(!result)perm_acl_put(acl);
	if(parse(ent,ARRAY_SIZE(ent),&acl)||!acl){
		check(false,"a valid list is taken");
		return;
	}
	check(acl->ent[0].e_tag==ACL_USER_OBJ&&acl->ent[5].e_tag==ACL_OTHER,"and kept in the order it is checked in");
	check((mode=perm_acl_mode(acl))==0660&&!perm_acl_minimal(acl),"its mask stands for the group bits");
	check(!perm_check(&named,1000,100,mode,acl,PERM_READ|PERM_WRITE),"a named user goes by its entry");
	check(perm_check(&named,1000,100,mode,acl,PERM_EXEC)==EACCES,"under the mask");
	check(!perm_check(&member,1000,100,mode,acl,PERM_READ)&&perm_check(&member,1000,100,mode,acl,PERM_WRITE)==EACCES,
		"the owning group by its entry");
	check(!perm_check(&grouped,1000,100,mode,acl,PERM_WRITE)&&perm_check(&grouped,1000,100,mode,acl,PERM_READ)==EACCES,
		"a named group by its entry, and not by the other bits once it matched");
	check(perm_check(&other,1000,100,mode,acl,PERM_READ)==EACCES,"anyone else by the other entry");
	check(perm_check(&named,1000,100,0600,acl,PERM_READ)==EACCES,"the group bits of a mode are the mask");
	check(perm_acl_size(acl)==posix_acl_xattr_size(6),"its attribute is as long as its entries");
	mode=0640;
	perm_acl_write(acl,&mode,buf);
	check(!perm_acl_parse(buf,perm_acl_size(acl),&back)&&back&&perm_acl_mode(back)==0640,"written back, it says what the mode does");
	perm_acl_put(back);
	perm_acl_put(acl);
}

static void test_invalid(void){
	static const entry no_mask[]={
		{ACL_USER_OBJ,RWX,ACL_UNDEFINED_ID},{ACL_USER,RWX,5},{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	static const entry twice[]={
		{ACL_USER_OBJ,RWX,ACL_UNDEFINED_ID},{ACL_USER,RWX,5},{ACL_USER,0,5},{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
		{ACL_MASK,RWX,ACL_UNDEFINED_ID},{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	static const entry descending[]={
		{ACL_USER_OBJ,RWX,ACL_UNDEFINED_ID},{ACL_USER,RWX,9},{ACL_USER,0,5},
		{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},{ACL_GROUP,RWX,9},{ACL_GROUP,0,5},
		{ACL_MASK,RWX,ACL_UNDEFINED_ID},{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	static const entry no_other[]={{ACL_USER_OBJ,RWX,ACL_UNDEFINED_ID},{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID}};
	static const entry bad_perm[]={
		{ACL_USER_OBJ,8,ACL_UNDEFINED_ID},{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	static const entry minimal[]={
		{ACL_USER_OBJ,RWX,ACL_UNDEFINED_ID},{ACL_GROUP_OBJ,PERM_READ,ACL_UNDEFINED_ID},{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	uint8_t buf[posix_acl_xattr_size(4)];
	perm_acl*acl=NULL;
	check(parse(no_mask,ARRAY_SIZE(no_mask),&acl)==EINVAL,"named entries need a mask");
	check(!parse(twice,ARRAY_SIZE(twice),&acl)&&acl,"duplicate named IDs are accepted");
	perm_acl_put(acl);
	check(!parse(descending,ARRAY_SIZE(descending),&acl)&&acl,"descending named user and group IDs are accepted");
	perm_acl_put(acl);
	check(parse(no_other,ARRAY_SIZE(no_other),&acl)==EINVAL,"the base entries are all there");
	check(parse(bad_perm,ARRAY_SIZE(bad_perm),&acl)==EINVAL,"permissions are read, write and execute");
	check(perm_acl_parse(buf,encode(minimal,ARRAY_SIZE(minimal),1,buf),&acl)==EINVAL,"of the version the attribute has");
	check(perm_acl_parse(buf,encode(minimal,0,POSIX_ACL_XATTR_VERSION,buf),&acl)==0&&!acl,"a header alone is no list");
	check(!parse(minimal,ARRAY_SIZE(minimal),&acl)&&acl&&perm_acl_minimal(acl)&&perm_acl_mode(acl)==0740,
		"the base entries alone say a mode");
	perm_acl_put(acl);
}

static void test_inherit(void){
	static const entry dflt[]={
		{ACL_USER_OBJ,RWX,ACL_UNDEFINED_ID},{ACL_GROUP_OBJ,PERM_READ|PERM_EXEC,ACL_UNDEFINED_ID},{ACL_GROUP,RWX,60},
		{ACL_MASK,RWX,ACL_UNDEFINED_ID},{ACL_OTHER,PERM_READ|PERM_EXEC,ACL_UNDEFINED_ID},
	};
	static const entry plain[]={
		{ACL_USER_OBJ,RWX,ACL_UNDEFINED_ID},{ACL_GROUP_OBJ,PERM_READ|PERM_EXEC,ACL_UNDEFINED_ID},{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	perm_acl*def,*access=NULL;
	uint32_t mode=0666;
	if(!parse(dflt,ARRAY_SIZE(dflt),&def)&&def){
		check(!perm_acl_inherit(def,&mode,&access)&&access&&mode==0664,"a new file's mode is narrowed by the default list");
		check(access&&!perm_check(&(perm_cred){.uid=1,.gid=60},0,0,mode,access,PERM_WRITE),"and it takes the named entries");
		perm_acl_put(access);
		perm_acl_put(def);
	}else check(false,"a default list is taken");
	mode=0777;
	if(!parse(plain,ARRAY_SIZE(plain),&def)&&def){
		check(!perm_acl_inherit(def,&mode,&access)&&!access&&mode==0750,"one of the base entries alone only narrows the mode");
		perm_acl_put(def);
	}else check(false,"a plain default list is taken");
}

static void test_service_principal(void){
	static const entry acl_entries[]={
		{ACL_USER_OBJ,PERM_READ,ACL_UNDEFINED_ID},
		{ACL_USER,PERM_READ,ACL_USER_SERVICE_CAPABILITY},
		{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
		{ACL_MASK,PERM_READ,ACL_UNDEFINED_ID},
		{ACL_OTHER,0,ACL_UNDEFINED_ID},
	};
	perm_acl *acl=NULL;
	perm_cred capable={.uid=1001,.gid=1001,.role=AUX_ROLE_SERVICE,
		.service_grants=AUX_SERVICE_GRANT_APP_EVENTS},other={.uid=1001,
		.gid=1001,.role=AUX_ROLE_SERVICE},override={.uid=1002,.gid=1002,
		.caps=UINT64_C(1)<<NS_CAP_DAC_OVERRIDE};
	strlcpy(capable.role_unit,"app-events",sizeof(capable.role_unit));
	strlcpy(other.role_unit,"pkgd",sizeof(other.role_unit));
	check(!parse(acl_entries,ARRAY_SIZE(acl_entries),&acl)&&acl&&
		!perm_check(&capable,1,1,040,acl,PERM_READ)&&
		perm_check(&other,1,1,040,acl,PERM_READ)==EACCES&&
		!perm_check(&override,1,1,040,acl,PERM_WRITE),
		"the app-events service capability receives the named app ACL");
	perm_acl_put(acl);
}

static void test_task_scope(void){
	task*user=zalloc(sizeof(*user));
	perm_cred cred={.kernel=true};

	if(!user){check(false,"allocate a synthetic task for credential scope");return;}
	user->scope=TASK_USER;
	perm_cred_task(&cred,user);
	check(!cred.kernel,"a user task without an mm is not a kernel credential");
	user->scope=TASK_KERN;
	perm_cred_task(&cred,user);
	check(cred.kernel,"a kernel task is a kernel credential");
	free(user);
}

static int perm_selftest(void){
	passed=failed=0;
	test_mode();
	test_list();
	test_invalid();
	test_inherit();
	test_service_principal();
	test_task_scope();
	log_info("perm self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(perm,"perm","Unix permission and access control list self test",perm_selftest,SELFTEST_DEFAULT);
