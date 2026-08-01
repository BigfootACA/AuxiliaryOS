
#ifndef _AARCH64_HYP_H
#define _AARCH64_HYP_H
#define HYP_CALL_DATA_REQ_ID    0x00
#define HYP_CALL_DATA_REQ_ARG0  0x08
#define HYP_CALL_DATA_REQ_ARG1  0x10
#define HYP_CALL_DATA_REQ_ARG2  0x18
#define HYP_CALL_DATA_REQ_ARG3  0x20
#define HYP_CALL_DATA_REQ_ARG4  0x28
#define HYP_CALL_DATA_REQ_ARG5  0x30
#define HYP_CALL_DATA_REQ_ARG6  0x38
#define HYP_CALL_DATA_REQ_ARG7  0x40
#define HYP_CALL_DATA_RES_ERRNO 0x48
#define HYP_CALL_DATA_RES_ARG0  0x50
#define HYP_CALL_DATA_RES_ARG1  0x58
#define HYP_CALL_DATA_RES_ARG2  0x60
#define HYP_CALL_DATA_RES_ARG3  0x68
#define HYP_CALL_ID_NOP         0
#define HYP_CALL_ID_JUMP        1
#define HYP_CALL_ID_JUMP_LIGHT  2
#define HYP_CALL_ID_LAST        3
#ifndef _ASM_FILE
typedef struct hyp_call_data hyp_call_data;
typedef enum hyp_call_id hyp_call_id;
#if defined(UINT64_MAX)
enum hyp_call_id{
	HYP_CALL_NOP         = HYP_CALL_ID_NOP,
	HYP_CALL_JUMP        = HYP_CALL_ID_JUMP,
	HYP_CALL_JUMP_LIGHT  = HYP_CALL_ID_JUMP_LIGHT,
	HYP_CALL_LAST        = HYP_CALL_ID_LAST,
	HYP_CALL_MAX         = UINT64_MAX,
};
#define HAVE_hyp_call_id
#endif
#if defined(HAVE_hyp_call_id)&&defined(HAVE_uint64_t)&&defined(HAVE_int64_t)
struct hyp_call_data{
	struct{
		hyp_call_id id;
		uint64_t arg[8];
	}req;
	struct{
		int64_t error;
		uint64_t arg0;
		uint64_t arg1;
		uint64_t arg2;
		uint64_t arg3;
	}res;
};
#define HAVE_hyp_call_data
#endif
#if defined(HAVE_hyp_call_data)&&defined(static_assert)&&defined(offsetof)
static_assert(offsetof(hyp_call_data,req.id)==HYP_CALL_DATA_REQ_ID,"hyp_call_data.req.id offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[0])==HYP_CALL_DATA_REQ_ARG0,"hyp_call_data.req.arg0 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[1])==HYP_CALL_DATA_REQ_ARG1,"hyp_call_data.req.arg1 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[2])==HYP_CALL_DATA_REQ_ARG2,"hyp_call_data.req.arg2 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[3])==HYP_CALL_DATA_REQ_ARG3,"hyp_call_data.req.arg3 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[4])==HYP_CALL_DATA_REQ_ARG4,"hyp_call_data.req.arg4 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[5])==HYP_CALL_DATA_REQ_ARG5,"hyp_call_data.req.arg5 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[6])==HYP_CALL_DATA_REQ_ARG6,"hyp_call_data.req.arg6 offset mismatch");
static_assert(offsetof(hyp_call_data,req.arg[7])==HYP_CALL_DATA_REQ_ARG7,"hyp_call_data.req.arg7 offset mismatch");
static_assert(offsetof(hyp_call_data,res.error)==HYP_CALL_DATA_RES_ERRNO,"hyp_call_data.res.error offset mismatch");
static_assert(offsetof(hyp_call_data,res.arg0)==HYP_CALL_DATA_RES_ARG0,"hyp_call_data.res.arg0 offset mismatch");
static_assert(offsetof(hyp_call_data,res.arg1)==HYP_CALL_DATA_RES_ARG1,"hyp_call_data.res.arg1 offset mismatch");
static_assert(offsetof(hyp_call_data,res.arg2)==HYP_CALL_DATA_RES_ARG2,"hyp_call_data.res.arg2 offset mismatch");
static_assert(offsetof(hyp_call_data,res.arg3)==HYP_CALL_DATA_RES_ARG3,"hyp_call_data.res.arg3 offset mismatch");
#endif
extern hyp_call_data*hyp_call(hyp_call_data*data);
#if defined(HAVE_uint64_t)&&defined(HAVE_bool)
extern int hyp_call_jump(
	uint64_t target,bool light,
	uint64_t a0,uint64_t a1,uint64_t a2,
	uint64_t a3,uint64_t a4,uint64_t a5
);
extern int hyp_call_jump_virt(
	uint64_t virt_target,bool light,
	uint64_t a0,uint64_t a1,uint64_t a2,
	uint64_t a3,uint64_t a4,uint64_t a5
);
#endif
#endif
#endif
