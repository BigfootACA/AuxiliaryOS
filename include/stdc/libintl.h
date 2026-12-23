#ifndef _LIBINTL_H
#define _LIBINTL_H
#include<locale.h>
#include<stdint.h>
#ifdef __cplusplus
extern "C"{
#endif

/*
 * GNU gettext's message catalogs: a domain's translations for a language are
 * read from DIR/LANG/LC_MESSAGES/DOMAIN.mo, DIR being /usr/share/locale unless
 * bindtextdomain names another, and LANG the LC_MESSAGES locale or a shorter
 * form of it (zh_CN.UTF-8, zh_CN, zh). The "C" and "POSIX" locales, and a
 * message no catalog has, give back msgid itself.
 */
extern char*gettext(const char*msgid);
extern char*dgettext(const char*domain,const char*msgid);
extern char*dcgettext(const char*domain,const char*msgid,int category);
extern char*ngettext(const char*msgid,const char*plural,unsigned long n);
extern char*dngettext(const char*domain,const char*msgid,const char*plural,unsigned long n);
extern char*dcngettext(const char*domain,const char*msgid,const char*plural,unsigned long n,int category);
extern char*textdomain(const char*domain);
extern char*bindtextdomain(const char*domain,const char*dir);
extern char*bind_textdomain_codeset(const char*domain,const char*codeset);

/*
 * An AuxiliaryOS addition: gives DOMAIN a copy of the size bytes of a .mo file
 * for LANG. Messages are looked up in it before the file in DIR, which still
 * answers for those it lacks. 0, or -1 with errno.
 */
extern int gettext_add_catalog(const char*domain,const char*locale,const void*data,size_t size);

#ifdef __cplusplus
}
#endif
#endif
