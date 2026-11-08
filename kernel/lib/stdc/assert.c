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
#include<kernel/soc/cpu.h>

static bool assert_panic=true;
REGISTER_EARLY_CMDLINE(assert){
	.key="assert=",
	.type=cmd_cb_bool,
	.target.boolean=&assert_panic,
	.val_len=sizeof(assert_panic),
};

weak_func void __assert_fail(const char*expr,const char*file,int line,const char*func){
	static bool in_assert[CPU_MAX_COUNT];
	static bool in_assert_fallback;
	uintn_t cpu=cpu_get_number();
	bool*active=cpu<CPU_MAX_COUNT?&in_assert[cpu]:&in_assert_fallback;
	if(unlikely(*active))cpu_freeze();
	*active=true;
	log_alert("assert failed at %s@%s:%d",file,func,line);
	log_alert("expression: %s",expr);
	void(*notify)(const char*,...)=
		assert_panic?panic:warning;
	notify("Kernel space assert failed");
	*active=false;
}
