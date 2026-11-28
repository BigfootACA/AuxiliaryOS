#ifndef _KERNEL_DRIVER_PSCI_H
#define _KERNEL_DRIVER_PSCI_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
typedef struct psci_ctx psci_ctx;
typedef enum psci_ret psci_ret;
#define PSCI_0_2_FN_BASE                        0x84000000
#define PSCI_0_2_FN(n)                          (PSCI_0_2_FN_BASE+(n))
#define PSCI_0_2_64BIT                          0x40000000
#define PSCI_0_2_FN64_BASE                      (PSCI_0_2_FN_BASE+PSCI_0_2_64BIT)
#define PSCI_0_2_FN64(n)                        (PSCI_0_2_FN64_BASE+(n))
#define PSCI_0_2_FN_PSCI_VERSION                PSCI_0_2_FN(0)
#define PSCI_0_2_FN_CPU_SUSPEND                 PSCI_0_2_FN(1)
#define PSCI_0_2_FN_CPU_OFF                     PSCI_0_2_FN(2)
#define PSCI_0_2_FN_CPU_ON                      PSCI_0_2_FN(3)
#define PSCI_0_2_FN_AFFINITY_INFO               PSCI_0_2_FN(4)
#define PSCI_0_2_FN_MIGRATE                     PSCI_0_2_FN(5)
#define PSCI_0_2_FN_MIGRATE_INFO_TYPE           PSCI_0_2_FN(6)
#define PSCI_0_2_FN_MIGRATE_INFO_UP_CPU         PSCI_0_2_FN(7)
#define PSCI_0_2_FN_SYSTEM_OFF                  PSCI_0_2_FN(8)
#define PSCI_0_2_FN_SYSTEM_RESET                PSCI_0_2_FN(9)
#define PSCI_0_2_FN64_CPU_SUSPEND               PSCI_0_2_FN64(1)
#define PSCI_0_2_FN64_CPU_ON                    PSCI_0_2_FN64(3)
#define PSCI_0_2_FN64_AFFINITY_INFO             PSCI_0_2_FN64(4)
#define PSCI_0_2_FN64_MIGRATE                   PSCI_0_2_FN64(5)
#define PSCI_0_2_FN64_MIGRATE_INFO_UP_CPU       PSCI_0_2_FN64(7)
#define PSCI_1_0_FN_PSCI_FEATURES               PSCI_0_2_FN(10)
#define PSCI_1_0_FN_SYSTEM_SUSPEND              PSCI_0_2_FN(14)
#define PSCI_1_0_FN_SET_SUSPEND_MODE            PSCI_0_2_FN(15)
#define PSCI_1_1_FN_SYSTEM_RESET2               PSCI_0_2_FN(18)
#define PSCI_1_0_FN64_SYSTEM_SUSPEND            PSCI_0_2_FN64(14)
#define PSCI_1_1_FN64_SYSTEM_RESET2             PSCI_0_2_FN64(18)
#define PSCI_0_2_POWER_STATE_ID_MASK            0xffff
#define PSCI_0_2_POWER_STATE_ID_SHIFT           0
#define PSCI_0_2_POWER_STATE_TYPE_SHIFT         16
#define PSCI_0_2_POWER_STATE_TYPE_MASK          (0x1 << PSCI_0_2_POWER_STATE_TYPE_SHIFT)
#define PSCI_0_2_POWER_STATE_AFFL_SHIFT         24
#define PSCI_0_2_POWER_STATE_AFFL_MASK          (0x3 << PSCI_0_2_POWER_STATE_AFFL_SHIFT)
#define PSCI_1_0_EXT_POWER_STATE_ID_MASK        0xfffffff
#define PSCI_1_0_EXT_POWER_STATE_ID_SHIFT       0
#define PSCI_1_0_EXT_POWER_STATE_TYPE_SHIFT     30
#define PSCI_1_0_EXT_POWER_STATE_TYPE_MASK      (0x1<<PSCI_1_0_EXT_POWER_STATE_TYPE_SHIFT)
#define PSCI_0_2_AFFINITY_LEVEL_ON              0
#define PSCI_0_2_AFFINITY_LEVEL_OFF             1
#define PSCI_0_2_AFFINITY_LEVEL_ON_PENDING      2
#define PSCI_0_2_TOS_UP_MIGRATE                 0
#define PSCI_0_2_TOS_UP_NO_MIGRATE              1
#define PSCI_0_2_TOS_MP                         2
#define PSCI_VERSION_MAJOR_SHIFT                16
#define PSCI_VERSION_MINOR_MASK                 ((1U<<PSCI_VERSION_MAJOR_SHIFT)-1)
#define PSCI_VERSION_MAJOR_MASK                 ~PSCI_VERSION_MINOR_MASK
#define PSCI_VERSION_MAJOR(ver)                 (((ver)&PSCI_VERSION_MAJOR_MASK)>>PSCI_VERSION_MAJOR_SHIFT)
#define PSCI_VERSION_MINOR(ver)                 ((ver)&PSCI_VERSION_MINOR_MASK)
#define PSCI_VERSION(maj,min)                   ((((maj)<<PSCI_VERSION_MAJOR_SHIFT)&PSCI_VERSION_MAJOR_MASK)|((min)&PSCI_VERSION_MINOR_MASK))
#define PSCI_1_0_FEATURES_CPU_SUSPEND_PF_SHIFT  1
#define PSCI_1_0_FEATURES_CPU_SUSPEND_PF_MASK   (0x1<<PSCI_1_0_FEATURES_CPU_SUSPEND_PF_SHIFT)
#define PSCI_1_0_OS_INITIATED                   1
#define PSCI_1_0_SUSPEND_MODE_PC                0
#define PSCI_1_0_SUSPEND_MODE_OSI               1
#define PSCI_RET_SUCCESS                        0
#define PSCI_RET_NOT_SUPPORTED                  -1
#define PSCI_RET_INVALID_PARAMS                 -2
#define PSCI_RET_DENIED                         -3
#define PSCI_RET_ALREADY_ON                     -4
#define PSCI_RET_ON_PENDING                     -5
#define PSCI_RET_INTERNAL_FAILURE               -6
#define PSCI_RET_NOT_PRESENT                    -7
#define PSCI_RET_DISABLED                       -8
#define PSCI_RET_INVALID_ADDRESS                -9
#if defined(INTN_MIN)
enum psci_ret{
	psci_ret_success          = PSCI_RET_SUCCESS,
	psci_ret_not_supported    = PSCI_RET_NOT_SUPPORTED,
	psci_ret_invalid_params   = PSCI_RET_INVALID_PARAMS,
	psci_ret_denied           = PSCI_RET_DENIED,
	psci_ret_already_on       = PSCI_RET_ALREADY_ON,
	psci_ret_on_pending       = PSCI_RET_ON_PENDING,
	psci_ret_internal_failure = PSCI_RET_INTERNAL_FAILURE,
	psci_ret_not_present      = PSCI_RET_NOT_PRESENT,
	psci_ret_disabled         = PSCI_RET_DISABLED,
	psci_ret_invalid_address  = PSCI_RET_INVALID_ADDRESS,
	psci_ret_unknown          = INTN_MIN,
};
#define HAVE_psci_ret
#endif
#if defined(HAVE_uint32_t)
extern uint32_t psci_get_version(psci_ctx*psci);
extern psci_ret psci_features(psci_ctx*psci,uint32_t func_id);
extern psci_ret psci_cpu_suspend(psci_ctx*psci,uint32_t state,void*entry);
extern psci_ret psci_cpu_off(psci_ctx*psci,uint32_t state);
extern psci_ret psci_cpu_on(psci_ctx*psci,uint64_t cpu,void*entry);
extern psci_ret psci_migrate(psci_ctx*psci,uint32_t cpu);
extern uint32_t psci_affinity_info(psci_ctx*psci,uint64_t target,uint32_t low_level);
extern uint32_t psci_migrate_info_type(psci_ctx*psci);
#endif
#if defined(HAVE_uint64_t)
extern uint64_t psci_func_call(psci_ctx*psci,uint64_t id,uint64_t a0,uint64_t a1,uint64_t a2);
extern uint64_t psci_migrate_info_up_cpu(psci_ctx*psci);
#endif
#if defined(HAVE_uintn_t)
extern int psci_sys_suspend(psci_ctx*psci,void*entry,uintn_t context);
#if defined(__aarch64__)
extern void arm64_psci_suspend_entry(void);
extern void arm64_psci_suspend_resume(void);
extern uint64_t arm64_psci_system_suspend(
	psci_ctx*psci,uint64_t function,void*entry,uintn_t context
);
#endif
#endif
extern psci_ret psci_sys_cold_reset(psci_ctx*psci);
extern psci_ret psci_sys_warm_reset(psci_ctx*psci);
extern psci_ret psci_sys_power_off(psci_ctx*psci);
extern const char*psci_ret_to_string(psci_ret ret,const char*def);
extern const char*psci_ret_to_short_string(psci_ret ret,const char*def);
extern int psci_ret_to_errno(psci_ret ret,int def);
#if defined(HAVE_bool)
extern bool psci_short_string_to_ret(psci_ret*ret,const char*val);
extern psci_ret psci_set_osi_mode(psci_ctx*psci,bool enable);
#if defined(header_func)&&defined(HAVE_psci_ret)
header_func bool psci_have_feature(psci_ctx*psci,uint32_t func_id){
	return psci_features(psci,func_id)!=psci_ret_not_supported;
}
#endif
#endif
#if defined(static_assert)&&defined(HAVE_intn_t)
static_assert(sizeof(psci_ret)==sizeof(intn_t),"psci_ret size mismatch");
#endif
#if WORD_SIZE==8
#define PSCI_FN_NATIVE(version,name) PSCI_##version##_FN64_##name
#elif WORD_SIZE==4
#define PSCI_FN_NATIVE(version,name) PSCI_##version##_FN_##name
#endif
#endif
