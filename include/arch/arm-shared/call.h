#ifndef _ARM_SHARED_CALL_H
#define _ARM_SHARED_CALL_H
typedef enum arm_call_method arm_call_method;
enum arm_call_method{
	arm_call_method_unknown,
	arm_call_method_svc,
	arm_call_method_smc,
	arm_call_method_hvc,
};
#define HAVE_arm_call_method
extern const char*arm_call_method_to_string(arm_call_method method,const char*def);
extern const char*arm_call_method_to_short_string(arm_call_method method,const char*def);
#if defined(HAVE_bool)
extern bool arm_short_string_to_call_method(arm_call_method*method,const char*val);
#endif
#endif
