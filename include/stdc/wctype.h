#ifndef _WCTYPE_H
#define _WCTYPE_H
#ifdef __cplusplus
extern "C"{
#endif
#if defined(HAVE_wint_t)
extern int iswalnum(wint_t);
extern int iswalpha(wint_t);
extern int iswblank(wint_t);
extern int iswcntrl(wint_t);
extern int iswdigit(wint_t);
extern int iswgraph(wint_t);
extern int iswlower(wint_t);
extern int iswprint(wint_t);
extern int iswpunct(wint_t);
extern int iswspace(wint_t);
extern int iswupper(wint_t);
extern int iswxdigit(wint_t);
extern int wcasemap(wint_t c,int dir);
#if defined(HAVE_wctype_t)
extern int iswctype(wint_t,wctype_t);
#endif
#if defined(HAVE_wctrans_t)
extern wint_t towctrans(wint_t,wctrans_t);
#endif
extern wint_t towlower(wint_t);
extern wint_t towupper(wint_t);
#if defined(HAVE_wctype_t)
extern wctype_t wctype(const char*);
#endif
#if defined(HAVE_wctrans_t)
extern wctrans_t wctrans(const char*);
#endif
#if defined(HAVE_wchar_t)
extern int wcwidth(wchar_t);
#if defined(HAVE_size_t)
extern int wcswidth(const wchar_t*,size_t);
#endif
#endif
#endif
#ifdef __cplusplus
}
#endif
#endif
