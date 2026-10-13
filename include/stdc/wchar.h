#ifndef _WCHAR_H
#define _WCHAR_H
#ifdef __cplusplus
extern "C"{
#endif
#undef WEOF
#define WEOF 0xffffffffU
typedef struct mbstate{
	unsigned __opaque1;
	unsigned __opaque2;
}mbstate_t;
typedef int wint_t;
typedef short unsigned int wchar_t;
typedef unsigned long wctype_t;
typedef const int*wctrans_t;
#define HAVE_wint_t
#define HAVE_wchar_t
#define HAVE_wctype_t
#define HAVE_wctrans_t
#define HAVE_mbstate_t
#if defined(HAVE_size_t)
extern wchar_t*wcsncpy(wchar_t*,const wchar_t*,size_t);
extern wchar_t*wcsncat(wchar_t*,const wchar_t*,size_t);
extern int wcsncmp(const wchar_t*,const wchar_t*,size_t);
extern size_t wcsxfrm(wchar_t*,const wchar_t*,size_t);
extern size_t wcscspn(const wchar_t*,const wchar_t*);
extern size_t wcsspn(const wchar_t*,const wchar_t*);
extern size_t wcslen(const wchar_t*);
extern wchar_t*wmemchr(const wchar_t*,wchar_t,size_t);
extern int wmemcmp(const wchar_t*,const wchar_t*,size_t);
extern wchar_t*wmemcpy(wchar_t*,const wchar_t*,size_t);
extern wchar_t*wmemmove(wchar_t*,const wchar_t*,size_t);
extern wchar_t*wmemset(wchar_t*,wchar_t,size_t);
extern size_t wcsnlen(const wchar_t*,size_t);
extern wchar_t*wcpncpy(wchar_t*,const wchar_t*,size_t);
extern int wcsncasecmp(const wchar_t*,const wchar_t*,size_t);
#if defined(HAVE_mbstate_t)
extern int mbsinit(const mbstate_t*);
extern size_t mbrtowc(wchar_t*,const char*,size_t,mbstate_t*);
extern size_t wcrtomb(char*,wchar_t,mbstate_t*);
extern size_t mbrlen(const char*,size_t,mbstate_t*);
extern size_t mbsrtowcs(wchar_t*,const char**,size_t,mbstate_t*);
extern size_t wcsrtombs(char*,const wchar_t**,size_t,mbstate_t*);
extern size_t mbsnrtowcs(wchar_t*,const char**,size_t,size_t,mbstate_t*);
extern size_t wcsnrtombs(char*,const wchar_t**,size_t,size_t,mbstate_t*);
#endif
#endif
extern wchar_t*wcscpy(wchar_t*,const wchar_t*);
extern wchar_t*wcscat(wchar_t*,const wchar_t*);
extern int wcscmp(const wchar_t*,const wchar_t*);
extern int wcscoll(const wchar_t*,const wchar_t*);
extern wchar_t*wcschr(const wchar_t*,wchar_t);
extern wchar_t*wcsrchr(const wchar_t*,wchar_t);
extern wchar_t*wcspbrk(const wchar_t*,const wchar_t*);
extern wchar_t*wcstok(wchar_t*,const wchar_t*,wchar_t**);
extern wchar_t*wcsstr(const wchar_t*,const wchar_t*);
extern wchar_t*wcswcs(const wchar_t*,const wchar_t*);
extern wint_t btowc(int);
extern int wctob(wint_t);
extern float wcstof(const wchar_t*,wchar_t**);
extern double wcstod(const wchar_t*,wchar_t**);
extern long double wcstold(const wchar_t*,wchar_t**);
extern long wcstol(const wchar_t*,wchar_t**,int);
extern unsigned long wcstoul(const wchar_t*,wchar_t**,int);
extern long long wcstoll(const wchar_t*,wchar_t**,int);
extern unsigned long long wcstoull(const wchar_t*,wchar_t**,int);
extern wchar_t*wcsdup(const wchar_t*);
extern wchar_t*wcpcpy(wchar_t*,const wchar_t*);
extern int wcscasecmp(const wchar_t*,const wchar_t*);
#ifdef __cplusplus
}
#endif
#endif
