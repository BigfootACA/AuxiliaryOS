#ifndef _MATH_H
#define _MATH_H

#define INFINITY (__builtin_inff())
#define NAN (__builtin_nanf(""))
#define HUGE_VAL (__builtin_huge_val())
#define HUGE_VALF (__builtin_huge_valf())
#define HUGE_VALL (__builtin_huge_vall())

#define isfinite(value) __builtin_isfinite(value)
#define isinf(value) __builtin_isinf_sign(value)
#define isnan(value) __builtin_isnan(value)
#define signbit(value) __builtin_signbit(value)
#define fabs(value) __builtin_fabs(value)
#define fabsf(value) __builtin_fabsf(value)
#define fabsl(value) __builtin_fabsl(value)

extern double floor(double value);
extern float floorf(float value);
extern long double floorl(long double value);
extern double ceil(double value);
extern float ceilf(float value);
extern double round(double value);
extern float roundf(float value);
extern long double roundl(long double value);
extern double sqrt(double value);
extern float sqrtf(float value);
extern double fmod(double x,double y);
extern float fmodf(float x,float y);
extern double pow(double x,double y);
extern float powf(float x,float y);
extern double cos(double x);
extern float cosf(float x);
extern double acos(double x);
extern float acosf(float x);
extern double sin(double x);
extern float sinf(float x);
extern double tan(double x);
extern float tanf(float x);
extern double asin(double x);
extern float asinf(float x);
extern double atan(double x);
extern float atanf(float x);
extern double atan2(double y,double x);
extern float atan2f(float y,float x);

#endif
