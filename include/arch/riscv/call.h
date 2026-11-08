#ifndef _RISCV_CALL_H
#define _RISCV_CALL_H
typedef struct{unsigned long eid,fid,a0,a1,a2,a3,a4,a5;unsigned long error,value;}riscv_sbi_call;
extern riscv_sbi_call arch_sbi_call(riscv_sbi_call call);
#define RISCV_SBI_EXT_TIMER 0x54494d45
#define RISCV_SBI_EXT_IPI 0x73504949
#define RISCV_SBI_EXT_RFENCE 0x52464e43
#define RISCV_SBI_EXT_HSM 0x48534d
#define RISCV_SBI_EXT_BASE 0x10
#define RISCV_SBI_EXT_SRST 0x53525354
#define RISCV_SBI_BASE_GET_SPEC_VERSION 0
#define RISCV_SBI_BASE_PROBE_EXT 3
#define RISCV_SBI_SPEC_MAJOR_SHIFT 24
#define RISCV_SBI_SPEC_MINOR_MASK 0xffffff
#define RISCV_SBI_SPEC_VERSION(major,minor) \
	(((major)<<RISCV_SBI_SPEC_MAJOR_SHIFT)|(minor))
#define RISCV_SBI_SPEC_0_3 RISCV_SBI_SPEC_VERSION(0,3)
#define RISCV_SBI_SRST_RESET 0
#define RISCV_SBI_SRST_SHUTDOWN 0
#define RISCV_SBI_SRST_COLD_REBOOT 1
#define RISCV_SBI_SRST_WARM_REBOOT 2
#define RISCV_SBI_TIMER_SET 0
#define RISCV_SBI_SUCCESS 0
#define RISCV_SBI_ERR_FAILURE -1
#endif
