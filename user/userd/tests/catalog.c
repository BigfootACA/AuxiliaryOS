/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../internal.h"
#include<errno.h>
#include<stdbool.h>

extern void ktest_check(bool ok,const char*what);

void test_user_catalog(void){
	struct user_catalog c={.rev=1};
	int r=user_catalog_add(&c,0,"Personal");
	ktest_check(!r&&c.count==1&&c.domains[0].id==1&&!c.domains[0].quiet,
		"catalog creates a full domain");
	if(r)return;
	c.domains[0].ino=11;c.domains[0].state=DOMAIN_READY;
	r=user_catalog_add(&c,1,"Work");
	ktest_check(!r&&c.count==2&&c.domains[1].parent==1&&c.domains[1].quiet&&
		user_catalog_valid(&c),"new work domain starts quiet under its full parent");
	ktest_check(user_catalog_add(&c,0,"Busy")==-EBUSY,"one catalog mutation at a time");
	c.domains[1].state=DOMAIN_READY;c.domains[1].ino=12;
	ktest_check(user_catalog_add(&c,1,"Other")==-EEXIST&&
		user_catalog_add(&c,2,"Nested")==-EINVAL&&user_catalog_add(&c,77,"Missing")==-ENOENT&&
		c.high==2&&c.count==2,"invalid work relationships do not allocate identities");
	ktest_check(user_catalog_add(&c,0,"../name")==-EINVAL&&user_catalog_add(&c,0,"")==-EINVAL&&
		user_catalog_add(&c,0,"a\xe2\x80\xae" "b")==-EINVAL&&user_catalog_add(&c,0,"\xc0\xaf")==-EINVAL,
		"catalog rejects path, bidi and malformed labels");
	ktest_check(!user_catalog_add(&c,0,"使用者")&&c.domains[2].id==3,
		"catalog accepts a UTF-8 label and a distinct full domain");
	c.domains[2].state=DOMAIN_READY;c.domains[2].ino=13;
	r=user_catalog_add(&c,0,"Personal");
	c.domains[3].state=DOMAIN_READY;c.domains[3].ino=14;
	ktest_check(!r&&!user_catalog_add(&c,0,"Fourth"),"duplicate labels do not alias identities");
	c.domains[4].state=DOMAIN_READY;c.domains[4].ino=15;
	ktest_check(
		user_catalog_add(&c,0,"Excess")==-ENOSPC&&c.high==5,
		"labels are not identities and the full domain limit is enforced");
	c.count=0;c.high=USER_SERIAL_MAX;
	ktest_check(user_catalog_add(&c,0,"Retired")==-ENOSPC&&!c.count,
		"retired serials are never recycled");
}
