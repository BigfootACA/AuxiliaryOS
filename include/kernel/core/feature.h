#ifndef _KERNEL_FEATURE_H
#define _KERNEL_FEATURE_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct cpu_feature cpu_feature;
typedef enum cpu_feature_status cpu_feature_status;
typedef struct cpu_feature_info cpu_feature_info;
typedef int(*cpu_feature_func)(cpu_feature*feat);

enum cpu_feature_status{
	CPU_FEAT_NOT_SUPPORTED = 0,
	CPU_FEAT_ENABLED       = 1,
	CPU_FEAT_DISABLED      = 2,
	CPU_FEAT_BROKEN        = 3,
};

struct cpu_feature_info{
	const char*id;
	const char*name;
	const char*desc;
	cpu_feature_status default_status;
	cpu_feature_func check_func;
	cpu_feature_func enable_func;
};

#if defined(HAVE_bool)
extern bool cpu_feature_is_available_by_id(const char*id);
extern cpu_feature_status cpu_feature_get_status_by_id(const char*id);
extern cpu_feature*cpu_feature_lookup_by_id(const char*id);
extern void cpu_feature_set_supported_by_id(const char*id);
extern void cpu_feature_set_unsupported_by_id(const char*id);

extern bool cpu_feature_is_available(cpu_feature*feat);
extern const char*cpu_feature_get_id(cpu_feature*feat);
extern const char*cpu_feature_get_name(cpu_feature*feat);
extern const char*cpu_feature_get_description(cpu_feature*feat);
extern cpu_feature_status cpu_feature_recheck(cpu_feature*feat);
extern cpu_feature_status cpu_feature_get_status(cpu_feature*feat);
extern bool cpu_feature_set_status(cpu_feature*feat,cpu_feature_status status);
extern void cpu_feature_set_supported(cpu_feature*feat);
extern void cpu_feature_set_unsupported(cpu_feature*feat);
extern const cpu_feature_info*cpu_feature_get_info(cpu_feature*feat);
extern cpu_feature*cpu_feature_add(const cpu_feature_info*info);
extern void cpu_feature_recheck_all(void);
extern void cpu_feature_init(void);
#endif
#if defined(INITDATA)&&defined(HAVE_initdata_type)
#define REGISTER_CPU_FEATURE(_key) \
	static const struct cpu_feature_info cpu_feature_##_key;\
	INITDATA(cpu_feature_##_key,INITDATA_CPU_FEATURE,&cpu_feature_##_key);\
	static const struct cpu_feature_info cpu_feature_##_key=
#define REGISTER_CPU_FEATURE_CHECKER(_func) \
	INITDATA(cpu_feature_checker_##_func,INITDATA_CPU_FEATURE_CHECK,_func)
#endif
#ifdef __cplusplus
}
#endif
#endif
