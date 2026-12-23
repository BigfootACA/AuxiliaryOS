/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/i18n.h>
#include<libintl.h>
#include<locale.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

int main(void){
	/* One message. */
	static const struct{
		uint32_t words[7],original[2],translation[2];
		char text[16];
	}added={{0x950412deU,0,1,28,36,0,0},{5,44},{3,50},"Added\0New"};
	(void)textdomain("desktop-shell");
	(void)gui_i18n_set_locale("en");
	check(!strcmp(gui_i18n_get_locale(),"en"),"English locale is selected");
	check(!strcmp(_("Apps"),"Apps"),"English shows the msgid itself");
	check(gui_i18n_set_locale("zh-CN")&&!strcmp(gui_i18n_get_locale(),"zh-CN"),
		"Chinese locale change is reported");
	check(!strcmp(setlocale(LC_MESSAGES,NULL),"zh_CN"),"zh-CN reaches LC_MESSAGES as zh_CN");
	check(!strcmp(_("Apps"),"应用"),"the program's own domain translates its text");
	check(!strcmp(dgettext("file-manager","Files"),"文件"),"another domain is read from its own catalog");
	check(!strcmp(dgettext("settings","Settings"),"配置"),"each program has a catalog of its own");
	check(!strcmp(_("No such message in any catalog"),"No such message in any catalog"),
		"a message no catalog has comes back as it was");
	check(!strcmp(dgettext("no-such-domain","Apps"),"Apps"),"a domain without a catalog leaves text alone");
	check(!strcmp(ngettext("one file","%d files",1),"one file")&&!strcmp(ngettext("one file","%d files",2),"%d files"),
		"untranslated plurals pick by n");
	errno=1234;
	(void)gettext("Apps");
	check(errno==1234,"gettext leaves errno as it was");
	check(gettext_add_catalog("desktop-shell","zh",&added,sizeof(added))==0,"a catalog in memory is added");
	check(!strcmp(_("Added"),"New")&&!strcmp(_("Apps"),"应用"),
		"the added catalog is looked in first and the domain's file for the rest");
	check(!strcmp(dgettext("settings","Added"),"Added"),"an added catalog is one domain's alone");
	check(gettext_add_catalog("desktop-shell","../zh",&added,sizeof(added))<0&&
		gettext_add_catalog("desktop-shell","zh","not a catalog, nor of any other kind",28)<0&&
		gettext_add_catalog("desktop-shell","zh",&added,27)<0,"what is no catalog is not added");
	check(!gui_i18n_set_locale("zh-CN"),"selecting the current locale is stable");
	check(!strcmp(setlocale(LC_MESSAGES,"zh_CN.UTF-8"),"zh_CN.UTF-8")&&!strcmp(_("Apps"),"应用"),
		"a codeset in the locale name falls back to the language's catalog");
	check(setlocale(LC_MESSAGES,"../etc")==NULL,"a locale name cannot leave the catalog directory");
	check(!strcmp(setlocale(LC_MESSAGES,"C"),"C")&&!strcmp(_("Apps"),"Apps"),"the C locale translates nothing");
	if(failures){
		printf("%u i18n selftest failure(s)\n",failures);
		return 1;
	}
	printf("gui-i18n-selftest passed\n");
	return 0;
}
