/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_INTC_GIC_V5_H
#define _KERNEL_DRIVERS_INTC_GIC_V5_H

#include<kernel/core/irq.h>

#define GICV5_HWIRQ_ID_MASK   0x00ffffffU
#define GICV5_HWIRQ_TYPE_MASK 0xe0000000U
#define GICV5_HWIRQ_TYPE_PPI  0x20000000U
#define GICV5_HWIRQ_TYPE_LPI  0x40000000U
#define GICV5_HWIRQ_TYPE_SPI  0x60000000U
#define GICV5_HWIRQ(type,id)  ((uint32_t)(type)|((uint32_t)(id)&GICV5_HWIRQ_ID_MASK))

#define GICV5_SYSREG(op0,op1,crn,crm,op2) \
	(((op0)<<19)|((op1)<<16)|((crn)<<12)|((crm)<<8)|((op2)<<5))
#define GICV5_OP_GIC_CDAFF  GICV5_SYSREG(1,0,12,1,3)
#define GICV5_OP_GIC_CDDI   GICV5_SYSREG(1,0,12,2,0)
#define GICV5_OP_GIC_CDDIS  GICV5_SYSREG(1,0,12,1,0)
#define GICV5_OP_GIC_CDHM   GICV5_SYSREG(1,0,12,2,1)
#define GICV5_OP_GIC_CDEN   GICV5_SYSREG(1,0,12,1,1)
#define GICV5_OP_GIC_CDPEND GICV5_SYSREG(1,0,12,1,4)
#define GICV5_OP_GIC_CDEOI  GICV5_SYSREG(1,0,12,1,7)
#define GICV5_OP_GIC_CDPRI  GICV5_SYSREG(1,0,12,1,2)
#define GICV5_OP_GICR_CDIA  GICV5_SYSREG(1,0,12,3,0)

#define GICV5_SYS_ICC_IDR0_EL1  GICV5_SYSREG(3,0,12,10,2)
#define GICV5_SYS_ICC_ICSR_EL1  GICV5_SYSREG(3,0,12,10,4)
#define GICV5_SYS_ICC_IAFFIDR_EL1 GICV5_SYSREG(3,0,12,10,5)
#define GICV5_SYS_ICC_PPI_HMR0_EL1 GICV5_SYSREG(3,0,12,10,0)
#define GICV5_SYS_ICC_PPI_HMR1_EL1 GICV5_SYSREG(3,0,12,10,1)
#define GICV5_SYS_ICC_PPI_ENABLER0_EL1 GICV5_SYSREG(3,0,12,10,6)
#define GICV5_SYS_ICC_PPI_ENABLER1_EL1 GICV5_SYSREG(3,0,12,10,7)
#define GICV5_SYS_ICC_PPI_CACTIVER0_EL1 GICV5_SYSREG(3,0,12,13,0)
#define GICV5_SYS_ICC_PPI_CACTIVER1_EL1 GICV5_SYSREG(3,0,12,13,1)
#define GICV5_SYS_ICC_PPI_SACTIVER0_EL1 GICV5_SYSREG(3,0,12,13,2)
#define GICV5_SYS_ICC_PPI_SACTIVER1_EL1 GICV5_SYSREG(3,0,12,13,3)
#define GICV5_SYS_ICC_PPI_CPENDR0_EL1 GICV5_SYSREG(3,0,12,13,4)
#define GICV5_SYS_ICC_PPI_CPENDR1_EL1 GICV5_SYSREG(3,0,12,13,5)
#define GICV5_SYS_ICC_PPI_SPENDR0_EL1 GICV5_SYSREG(3,0,12,13,6)
#define GICV5_SYS_ICC_PPI_SPENDR1_EL1 GICV5_SYSREG(3,0,12,13,7)
#define GICV5_SYS_ICC_PPI_PRIORITYR0_EL1 GICV5_SYSREG(3,0,12,14,0)
#define GICV5_SYS_ICC_PPI_PRIORITYR1_EL1 GICV5_SYSREG(3,0,12,14,1)
#define GICV5_SYS_ICC_PPI_PRIORITYR2_EL1 GICV5_SYSREG(3,0,12,14,2)
#define GICV5_SYS_ICC_PPI_PRIORITYR3_EL1 GICV5_SYSREG(3,0,12,14,3)
#define GICV5_SYS_ICC_PPI_PRIORITYR4_EL1 GICV5_SYSREG(3,0,12,14,4)
#define GICV5_SYS_ICC_PPI_PRIORITYR5_EL1 GICV5_SYSREG(3,0,12,14,5)
#define GICV5_SYS_ICC_PPI_PRIORITYR6_EL1 GICV5_SYSREG(3,0,12,14,6)
#define GICV5_SYS_ICC_PPI_PRIORITYR7_EL1 GICV5_SYSREG(3,0,12,14,7)
#define GICV5_SYS_ICC_PPI_PRIORITYR8_EL1 GICV5_SYSREG(3,0,12,15,0)
#define GICV5_SYS_ICC_PPI_PRIORITYR9_EL1 GICV5_SYSREG(3,0,12,15,1)
#define GICV5_SYS_ICC_PPI_PRIORITYR10_EL1 GICV5_SYSREG(3,0,12,15,2)
#define GICV5_SYS_ICC_PPI_PRIORITYR11_EL1 GICV5_SYSREG(3,0,12,15,3)
#define GICV5_SYS_ICC_PPI_PRIORITYR12_EL1 GICV5_SYSREG(3,0,12,15,4)
#define GICV5_SYS_ICC_PPI_PRIORITYR13_EL1 GICV5_SYSREG(3,0,12,15,5)
#define GICV5_SYS_ICC_PPI_PRIORITYR14_EL1 GICV5_SYSREG(3,0,12,15,6)
#define GICV5_SYS_ICC_PPI_PRIORITYR15_EL1 GICV5_SYSREG(3,0,12,15,7)
#define GICV5_SYS_ICC_CR0_EL1 GICV5_SYSREG(3,1,12,0,1)
#define GICV5_SYS_ICC_PCR_EL1 GICV5_SYSREG(3,1,12,0,2)
#define GICV5_ICC_CR0_EN BIT(0)
#define GICV5_ICC_PCR_PRIORITY_MASK 0x1fU
#define GICV5_GSB_SYS_INSN (0xd5000000U|GICV5_SYSREG(1,0,12,0,0)|31U)
#define GICV5_GSB_ACK_INSN (0xd5000000U|GICV5_SYSREG(1,0,12,0,1)|31U)

#if defined(__aarch64__)
#define gicv5_read_s(r) ({\
	uint64_t __v; \
	register uint64_t __x0 __asm__("x0"); \
	asm volatile(".inst 0xd5200000 | %1":"=r"(__x0):"i"(r)); \
	__v=__x0;__v;})

#define gicv5_write_s(v,r) do{\
	uint64_t __v=(uint64_t)(v); \
	register uint64_t __x0 __asm__("x0")=__v; \
	asm volatile(".inst 0xd5000000 | %0"::"i"(r),"r"(__x0));\
}while(0)
#define gicv5_gic_write(v,op) gicv5_write_s((v),GICV5_OP_GIC_##op)
#define gicv5_gicr_read(op) gicv5_read_s(GICV5_OP_GICR_##op)
#define gicv5_gsb_sys() asm volatile(".inst %0"::"i"(GICV5_GSB_SYS_INSN):"memory")
#define gicv5_gsb_ack() asm volatile(".inst %0"::"i"(GICV5_GSB_ACK_INSN):"memory")
#else
#define gicv5_read_s(r) (0ULL)
#define gicv5_write_s(v,r) do{\
	(void)(v),(void)(r);\
}while(0)
#define gicv5_gic_write(v,op) do{\
	(void)(v);\
}while(0)
#define gicv5_gicr_read(op) (0ULL)
#define gicv5_gsb_sys() do{\
}while(0)
#define gicv5_gsb_ack() do{\
}while(0)
#endif

extern int gic_v5_irs_cpu_to_iaffid(unsigned cpu_index,uint16_t*out);
extern int gic_v5_irs_register_cpu(unsigned cpu_index);
extern int gic_v5_irs_set_spi_type(uint32_t hwirq,irq_type type);
extern int gic_v5_irs_spi_valid(uint32_t hwirq);
extern unsigned gic_v5_irs_lpi_bits(void);

#endif
