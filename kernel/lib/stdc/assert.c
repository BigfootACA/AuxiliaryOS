#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<value.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>

static bool assert_panic=true;
REGISTER_EARLY_CMDLINE(assert){
	.key="assert=",
	.type=cmd_cb_bool,
	.target.boolean=&assert_panic,
	.val_len=sizeof(assert_panic),
};

weak_func void __assert_fail(const char*expr,const char*file,int line,const char*func){
	static bool in_assert=false;
	if(unlikely(in_assert))cpu_freeze();
	in_assert=true;
	log_alert("assert failed at %s@%s:%d",file,func,line);
	log_alert("expression: %s",expr);
	void(*notify)(const char*,...)=
		assert_panic?panic:warning;
	notify("Kernel space assert failed");
	in_assert=false;
}
