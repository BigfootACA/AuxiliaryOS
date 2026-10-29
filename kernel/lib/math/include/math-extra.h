/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef SCRIPT_MATH_EXTRA_H
#define SCRIPT_MATH_EXTRA_H
#include<math.h>
#include<alloca.h>
typedef float float_t;
typedef double double_t;
#define FLT_EVAL_METHOD __FLT_EVAL_METHOD__
#ifndef __FP_FAST_FMA
#define __FP_FAST_FMA 0
#endif
#if __FP_FAST_FMA
#define FP_FAST_FMA 1
#endif
#define hidden __attribute__((visibility("hidden")))
extern double exp(double);
extern double exp2(double);
extern double expm1(double);
extern double log(double);
extern double log2(double);
extern double log10(double);
extern double log1p(double);
extern double sinh(double);
extern double cosh(double);
extern double tanh(double);
extern double asinh(double);
extern double acosh(double);
extern double atanh(double);
extern double cbrt(double);
extern double hypot(double,double);
extern double trunc(double);
extern double rint(double);
extern double nearbyint(double);
extern double frexp(double,int*);
extern double ldexp(double,int);
extern double scalbn(double,int);
extern double copysign(double,double);
extern double fmax(double,double);
extern double fmin(double,double);
extern double modf(double,double*);
extern long lrint(double);
extern double fma(double,double,double);
extern double nan(const char*);
#endif
