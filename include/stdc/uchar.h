#ifndef _UCHAR_H
#define _UCHAR_H
#ifdef __cplusplus
extern "C"{
#endif
typedef unsigned short char16_t;
typedef unsigned char32_t;
#if defined(HAVE_mbstate_t)&&defined(HAVE_size_t)
extern size_t c16rtomb(char*,char16_t,mbstate_t*);
extern size_t mbrtoc16(char16_t*,const char*,size_t,mbstate_t*);
extern size_t c32rtomb(char*,char32_t,mbstate_t*);
extern size_t mbrtoc32(char32_t*,const char*,size_t,mbstate_t*);
#endif
#ifdef __cplusplus
}
#endif
#endif
