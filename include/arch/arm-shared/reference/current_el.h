/*
 *
 * Copyright (C) 2013-2023 Arm Limited or its affiliates. All rights reserved.
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * From Arm(C) Architecture Reference Manual for A-profile architecture
 * ARM DDI 0487J.a ID042523
 *
 */

#ifndef _ARM_REFERENCE_CURRENT_EL_H
#define _ARM_REFERENCE_CURRENT_EL_H
#ifndef _ASM_FILE
typedef enum current_el_val current_el_val;
typedef union current_el_data current_el_data;

enum current_el_val{
	CURR_EL0 = 0, // 0b000 EL0
	CURR_EL1 = 1, // 0b001 EL1
	CURR_EL2 = 2, // 0b010 EL2
	CURR_EL3 = 3, // 0b010 EL3
};

#if defined(HAVE_uint64_t)&&defined(cdecl_attr_packed)

/*
 * C5.2.2 CurrentEL, Current Exception Level
 * The CurrentEL characteristics are:
 * Purpose
 *     Holds the current Exception level.
 * Configurations
 *     There are no configuration notes.
 * Attributes
 *     CurrentEL is a 64-bit register
 */
union current_el_data{
	struct{
		/*
		 * Bits [1:0]
		 * Reserved, RES0
		 */
		uint64_t RES0_1:2;

		/*
		 * EL, bits [3:2]
		 *     Current Exception level.
		 *     0b00 EL0.
		 *     0b01 EL1.
		 *     0b10 EL2.
		 *     0b11 EL3.
		 *     When the HCR_EL2.NV bit is 1, EL1 read accesses to the CurrentEL register return the value of
		 *     0b10 in this field.
		 *     The reset behavior of this field is:
		 *     - On a Warm reset:
		 *       - When the highest implemented Exception level is EL1, this field resets to 1.
		 *       - When the highest implemented Exception level is EL2, this field resets to 2.
		 *       - Otherwise, this field resets to 3.
		 */
		current_el_val EL:2;

		/*
		 * Bits [63:4]
		 *     Reserved, RES0.
		 */
		uint64_t RES0_2:60;
	}cdecl_attr_packed;
	uint64_t value;
}cdecl_attr_packed;
#define HAVE_current_el_data
#if defined(static_assert)
static_assert(sizeof(current_el_data)==sizeof(uint64_t),"current_el_data size mismatch");
#endif
#endif

#if defined(HAVE_current_el_data)
extern current_el_data cpu_real_el;
#if defined(header_func)
header_func force_inline current_el_data arm_read_current_el(void){
	register uint64_t val;
	asm volatile("mrs %0, CurrentEL":"=r"(val));
	return (current_el_data)val;
}
#endif
#endif
#endif

#define CURRENT_EL_BIT_LEN      2
#define CURRENT_EL_BIT_OFF      2
#define CURRENT_EL_BIT_VAL_EL0  0
#define CURRENT_EL_BIT_VAL_EL1  1
#define CURRENT_EL_BIT_VAL_EL2  2
#define CURRENT_EL_BIT_VAL_EL3  3

#endif
