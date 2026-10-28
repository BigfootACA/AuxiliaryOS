#ifndef _RISCV_CALL_H
#define _RISCV_CALL_H
typedef struct{unsigned long eid,fid,a0,a1,a2,a3,a4,a5;unsigned long error,value;}riscv_sbi_call;
extern riscv_sbi_call arch_sbi_call(riscv_sbi_call call);
#define RISCV_SBI_EXT_TIMER 0x54494d45
#define RISCV_SBI_EXT_IPI 0x73504949
#define RISCV_SBI_EXT_RFENCE 0x52464e43
#define RISCV_SBI_EXT_HSM 0x48534d
#define RISCV_SBI_TIMER_SET 0
#define RISCV_SBI_SUCCESS 0
#endif
