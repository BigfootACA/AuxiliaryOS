/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../css-private.h"
#include<gui/lvgl-material.h>
#include<gui/shell-prefs.h>
#include<gui/theme-pack.h>
#include<errno.h>
#include<fcntl.h>
#include<ftw.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/syscall.h>
#include<unistd.h>

static unsigned failures;

ssize_t getdents64(int fd,void*buffer,size_t length){
	return (ssize_t)syscall(SYS_getdents64,fd,buffer,length);
}

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int quiet_stderr(void){
	int saved=dup(STDERR_FILENO);
	int null=open("/dev/null",O_WRONLY);
	fflush(stderr);
	if(saved<0||null<0||dup2(null,STDERR_FILENO)<0){
		if(null>=0)close(null);
		if(saved>=0)close(saved);
		return -1;
	}
	close(null);
	return saved;
}

static void restore_stderr(int saved){
	if(saved<0)return;
	fflush(stderr);
	dup2(saved,STDERR_FILENO);
	close(saved);
}

void aux_m3_scheme_from(aux_m3_scheme*scheme,shell_prefs_theme kind,lv_color_t seed){
	memset(scheme,0,sizeof(*scheme));
	scheme->primary=seed;
	scheme->surface=lv_color_make(seed.red,seed.green,(uint8_t)(kind*40U));
	scheme->dark=kind!=SHELL_PREFS_THEME_LIGHT;
}

int shell_prefs_parse_theme(const char*text,shell_prefs_theme*theme){
	if(!text||!theme){errno=EINVAL;return -1;}
	if(!strcmp(text,"dark"))*theme=SHELL_PREFS_THEME_DARK;
	else if(!strcmp(text,"light"))*theme=SHELL_PREFS_THEME_LIGHT;
	else if(!strcmp(text,"high-contrast"))*theme=SHELL_PREFS_THEME_HIGH_CONTRAST;
	else{errno=EINVAL;return -1;}
	return 0;
}

void gui_theme_select(gui_theme*theme,shell_prefs_theme kind){
	memset(theme,0,sizeof(*theme));
	theme->background=GUI_COLOR(1,2,3,255);
	theme->surface=GUI_COLOR(4,5,6,255);
	theme->foreground=GUI_COLOR(7,8,9,255);
	theme->accent=GUI_COLOR(10,11,12,255);
	theme->kind=kind;
}

static int write_file(const char*path,const char*text,size_t length){
	FILE*file=fopen(path,"wb");
	int result=0;
	if(!file)return -1;
	if(fwrite(text,1,length,file)!=length)result=-1;
	if(fclose(file)<0)result=-1;
	return result;
}

static void check_failure(const char*text,size_t length,const char*message){
	aux_css_diag diag;
	aux_css_sheet*sheet=aux_css_parse(text,length,"<failure.css>",&diag);
	check(!sheet&&diag.error&&diag.line&&diag.column&&!strcmp(diag.path,"<failure.css>"),message);
	aux_css_free(sheet);
}

static void test_parser(void){
	static const char source[]=
		"/* UTF-8: \xe4\xb8\xad\xe6\x96\x87 */\r\n"
		"lv_label.card:pressed::indicator,#title{"
		"color:var(--missing,#abcdef);padding:var(--pad) 4px;}\r\n"
		".c\\6f lor{opacity:50%;}\r\n"
		":root{--accent:#123456;--pad:8px;}\r\n";
	aux_css_sheet*sheet=aux_css_parse(source,sizeof(source)-1,"<valid.css>",NULL);
	check(sheet&&aux_css_rule_count(sheet)==2&&!aux_css_warning_count(sheet),
		"CSS accepts comments, CRLF, UTF-8, escapes, parts, states and tokens");
	if(sheet){
		const css_rule*rule=&sheet->rules[0];
		const css_selector*selector=&rule->selectors[0];
		check(!strcmp(aux_css_token(sheet,"accent"),"#123456")&&
			!strcmp(aux_css_token(sheet,"pad"),"8px"),
			"root tokens are available to earlier rules");
		check(rule->selector_count==2&&selector->count==1&&
			!strcmp(selector->compounds[0].type,"lv_label")&&
			selector->compounds[0].states==CSS_STATE_PRESSED&&
			selector->compounds[0].part==CSS_PART_INDICATOR+1U,
			"selector lists and selector modifiers are parsed");
		check(rule->decl_count==5&&rule->decls[0].prop==CSS_PROP_TEXT_COLOR&&
			rule->decls[0].value.red==0xab&&!strcmp(sheet->rules[1].selectors[0].compounds[0].classes[0],"color"),
			"var fallbacks, shorthand expansion and escaped identifiers expand");
	}
	aux_css_free(sheet);
	check_failure("/* open",7,"an unclosed comment reports a location");
	check_failure(".a{color:\"open;}",16,"an unclosed string reports a location");
	check_failure(".a{color:red;",13,"an unclosed block reports a location");
	check_failure(".{}",3,"an invalid selector fails the stylesheet");
}

static void test_recovery(void){
	static const char source[]=
		"@media screen{a{color:red;}}\n"
		"a{width:bogus;unknown:1;color:red !important;}\n"
		"a:hover{color:blue;}\n"
		"a>b{color:green;}\n"
		"a::unknown{color:black;}\n"
		"a{COLOR:RED;}\n";
	aux_css_diag diag,*warning;
	aux_css_sheet*sheet=aux_css_parse(
		source,sizeof(source)-1,"<recovery.css>",&diag
	);
	check(sheet&&aux_css_rule_count(sheet)==2&&aux_css_warning_count(sheet)==7,
		"unsupported at-rules, selectors and declarations are skipped with warnings");
	if(sheet){
		check(sheet->rules[1].decl_count==1&&
			sheet->rules[1].decls[0].prop==CSS_PROP_TEXT_COLOR&&
			sheet->rules[1].decls[0].value.red==255,
			"recovery keeps the following valid declaration and folds property case");
		warning=&sheet->warning[0];
		check(!diag.error&&diag.line==1&&diag.column==1&&!strcmp(diag.message,"at-rule is not supported"),
			"a successful parse returns its first warning through the diagnostic");
		check(aux_css_warning_get(sheet,1,warning)&&warning->line==2&&
			warning->column==3&&!strcmp(warning->message,"Invalid argument"),
			"warning diagnostics retain the individual source location");
		check(aux_css_warning_get(sheet,6,warning)&&warning->line==5&&
			warning->column==1&&!strcmp(warning->message,"unsupported selector"),
			"warning diagnostics retain later recovery points");
		check(!aux_css_warning_get(sheet,7,warning),
			"warning lookup rejects an index past the recorded warnings");
	}
	aux_css_free(sheet);
}

static void test_review_values(void){
	static const char source[]=
		".duration{transition:color 60s step-start;}\n"
		".fraction{transition:color 0.001ms step-end;}\n"
		".minutes{transition:color 1min;}\n"
		".scale{transform-scale:1.5;}\n"
		".percent{transform-scale:150%;}\n"
		".radians{transform-rotation:1rad;}\n"
		".turn{transform-rotation:0.5turn;}\n"
		".empty{color:;background-color:#112233;}\n"
		".gap{color:;background-color:#445566;}\n";
	aux_css_sheet*sheet=aux_css_parse(source,sizeof(source)-1,"<review.css>",NULL);
	check(sheet&&aux_css_rule_count(sheet)==9&&aux_css_warning_count(sheet)==3,
		"invalid time syntax is skipped without losing the rule");
	if(sheet){
		check(sheet->rules[0].decls[0].value.duration==60000&&
			sheet->rules[0].decls[0].value.easing==CSS_EASE_STEP_START,
			"60s is a valid CSS time and step-start keeps its own timing");
		check(sheet->rules[1].decls[0].value.duration==0&&
			sheet->rules[1].decls[0].value.easing==CSS_EASE_STEP_END,
			"sub-millisecond times round to the nearest millisecond and step-end stays distinct");
		check(!sheet->rules[2].decl_count,
			"a non-CSS minute unit is rejected as an invalid time");
		check(sheet->rules[3].decls[0].value.num==384&&
			sheet->rules[4].decls[0].value.num==384,
			"decimal and percentage scales map to LVGL quarter-step units");
		check(sheet->rules[5].decls[0].value.num>571&&
			sheet->rules[5].decls[0].value.num<575&&
			sheet->rules[6].decls[0].value.num==1800,
			"radians and turns map to tenths of a degree");
		check(sheet->rules[7].decl_count==1&&
			sheet->rules[7].decls[0].prop==CSS_PROP_BG_COLOR&&
			sheet->rules[7].decls[0].value.red==0x11&&
			sheet->rules[8].decls[0].value.red==0x44,
			"empty declarations recover at the semicolon and keep the next property");
	}
	aux_css_free(sheet);
}

static void test_values(void){
	static const char source[]=
		".rgb{border-color:rgb(1 2 3 / 50%);}"
		".rgba{border-color:rgba(10,20,30,0.5);}"
		".pct{border-color:rgb(100% 0% 50%);}"
		".var{background-color:VAR(--accent);}"
		".dur{transition:background-color 0.3s ease-in;}"
		".ancestor:pressed .child{color:red;}"
		"a{padding:4px bogus;}"
		"a/* comment */.b{color:#010203;}"
		":root{--accent:#112233;}";
	aux_css_sheet*sheet=aux_css_parse(source,sizeof(source)-1,"<values.css>",NULL);
	check(sheet&&aux_css_rule_count(sheet)==7&&aux_css_warning_count(sheet)==2,
		"CSS values accept modern colour syntax and skip an invalid shorthand atomically");
	if(sheet){
		const css_value*color=&sheet->rules[0].decls[0].value;
		check(color->red==1&&color->green==2&&color->blue==3&&color->alpha>126&&
			color->alpha<130,"space-separated rgb() carries a slash alpha");
		color=&sheet->rules[1].decls[0].value;
		check(color->red==10&&color->green==20&&color->blue==30&&color->alpha>126&&
			color->alpha<130,"legacy rgba() carries a fractional alpha");
		color=&sheet->rules[2].decls[0].value;
		check(color->red==255&&!color->green&&color->blue==128,
			"rgb() accepts percentages");
		check(sheet->rules[3].decls[0].prop==CSS_PROP_BG_COLOR&&
			sheet->rules[3].decls[0].value.red==0x11,
			"var() is ASCII case-insensitive and resolves later root tokens");
		check(sheet->rules[4].decls[0].prop==CSS_PROP_TRANSITION&&
			sheet->rules[4].decls[0].value.duration==300&&
			sheet->rules[4].decls[0].value.easing==CSS_EASE_IN,
			"transition accepts a fractional second duration");
		check(!sheet->rules[5].decl_count,
			"an invalid shorthand leaves no partial declarations");
		check(sheet->rules[6].selector_count==1&&
			sheet->rules[6].selectors[0].count==2&&
			!strcmp(sheet->rules[6].selectors[0].compounds[0].type,"a")&&
			!strcmp(sheet->rules[6].selectors[0].compounds[1].classes[0],"b"),
			"a comment between simple selectors acts as whitespace");
	}
	aux_css_free(sheet);
}

static void test_bounds(void){
	size_t size=AUX_CSS_SOURCE_MAX+1U;
	char*text=malloc(size+1U);
	check(text!=NULL,"the bounds corpus allocates");
	if(!text)return;
	memset(text,' ',size);text[size]=0;
	check_failure(text,size,"a source over 512 KiB fails with a location");
	free(text);

	text=malloc(16384U);
	check(text!=NULL,"the rule corpus allocates");
	if(!text)return;
	size=0;
	for(unsigned index=0;index<AUX_CSS_MAX_RULES+1U;index++)
		size+=(size_t)snprintf(text+size,16384U-size,"a{}");
	check_failure(text,size,"a stylesheet over 4096 rules fails with a location");
	free(text);

	text=malloc(2048U);
	check(text!=NULL,"the var corpus allocates");
	if(!text)return;
	size=(size_t)snprintf(text,2048U,":root{");
	for(unsigned index=0;index<12;index++)
		size+=(size_t)snprintf(text+size,2048U-size,"--t%u:var(--t%u);",index,index+1U);
	size+=(size_t)snprintf(text+size,2048U-size,"--t12:red;}a{color:var(--t0);}");
	check_failure(text,size,"var expansion is bounded");
	free(text);
}

static void test_truncation_and_mutation(void){
	static const char source[]=
		":root{--a:#123456;--pad:8px;}lv_button.primary:pressed{"
		"background-color:var(--a);padding:var(--pad) 4px;opacity:80%;}";
	uint32_t random=0x12345678U;
	int saved=quiet_stderr();
	for(size_t length=0;length<sizeof(source);length++){
		aux_css_diag diag;
		aux_css_sheet*sheet=aux_css_parse(source,length,"<truncated.css>",&diag);
		if(!sheet)check(diag.error&&diag.line&&diag.column,"every truncated parse failure has a location");
		aux_css_free(sheet);
	}
	for(unsigned iteration=0;iteration<512;iteration++){
		char copy[sizeof(source)];
		aux_css_diag diag;
		memcpy(copy,source,sizeof(source));
		random^=random<<13;random^=random>>17;random^=random<<5;
		copy[random%(sizeof(copy)-1U)]=(char)(random>>24);
		aux_css_sheet*sheet=aux_css_parse(copy,sizeof(copy)-1U,"<mutated.css>",&diag);
		if(!sheet)check(diag.error&&diag.line&&diag.column,"every mutated parse failure has a location");
		aux_css_free(sheet);
	}
	restore_stderr(saved);
}

static int remove_entry(const char*path,const struct stat*st,int flag,struct FTW*ftw){
	(void)st,(void)flag,(void)ftw;
	return remove(path);
}

static int make_dir(const char*path){
	return mkdir(path,0700)<0&&errno!=EEXIST?-1:0;
}

static int make_pack(
	const char*root,const char*id,const char*name,const char*appearance,
	const char*primary
){
	char path[1024],conf[1024],css[1024];
	int length;
	if(snprintf(path,sizeof(path),"%s/%s",root,id)<0||make_dir(path)<0)return -1;
	length=snprintf(conf,sizeof(conf),
		"version=1\nname=%s\nappearance=%s\naccent=#112233\n",name,appearance);
	if(length<0||(size_t)length>=sizeof(conf)||
		snprintf(css,sizeof(css),
			":root{--md-sys-color-primary:%s;--md-sys-color-background:#102030;"
			"--md-sys-color-surface:#405060;}",primary)<0)
		return -1;
	snprintf(path,sizeof(path),"%s/%s/theme.conf",root,id);
	if(write_file(path,conf,(size_t)length)<0)return -1;
	snprintf(path,sizeof(path),"%s/%s/theme.css",root,id);
	return write_file(path,css,strlen(css));
}

static void test_theme_packs(void){
	char base[]="theme-host-XXXXXX",system[512],user[512],path[1024],target[1024];
	aux_theme_pack_info packs[AUX_THEME_PACK_MAX];
	aux_theme_pack*pack;
	size_t count=0;
	int saved;
	if(!mkdtemp(base)){check(false,"the theme-pack scratch directory is created");return;}
	check(true,"the theme-pack scratch directory is created");
	snprintf(system,sizeof(system),"%s/system",base);
	snprintf(user,sizeof(user),"%s/user",base);
	check(make_dir(system)==0&&make_dir(user)==0,"theme-pack roots are created");
	check(aux_theme_pack_id_valid("ocean")&&!aux_theme_pack_id_valid("../bad")&&
		!aux_theme_pack_id_valid("Upper")&&!aux_theme_pack_id_valid(""),
		"theme-pack ids reject traversal, uppercase and empty names");
	check(aux_theme_pack_list_roots(system,user,packs,AUX_THEME_PACK_MAX,&count)==0&&count==3,
		"three built-in packs are always listed");
	pack=aux_theme_pack_load_roots("material3-dark",system,user);
	check(pack&&aux_theme_pack_appearance(pack)==SHELL_PREFS_THEME_DARK&&
		aux_theme_pack_token(pack,"md-sys-color-primary"),"built-in packs carry Material tokens");
	aux_theme_pack_release(pack);
	check(make_pack(system,"ocean","Ocean","dark","#010203")==0&&
		make_pack(user,"ocean","User Ocean","light","#aabbcc")==0,
		"system and user theme packs are written");
	check(aux_theme_pack_list_roots(system,user,packs,AUX_THEME_PACK_MAX,&count)==0&&
		count==4,"a valid pack joins the sorted list");
	bool found=false;
	for(size_t index=0;index<count;index++)if(!strcmp(packs[index].id,"ocean")){
		found=!strcmp(packs[index].name,"User Ocean")&&packs[index].user;
	}
	check(found,"a user pack overrides a system pack of the same id");
	pack=aux_theme_pack_load_roots("ocean",system,user);
	check(pack&&!strcmp(aux_theme_pack_name(pack),"User Ocean")&&
		!strcmp(aux_theme_pack_token(pack,"md-sys-color-primary"),"#aabbcc"),
		"loading prefers the user pack and its tokens");
	aux_theme_pack_release(pack);
	pack=aux_theme_pack_load_roots("ocean",system,user);
	aux_theme_pack*held=pack?aux_theme_pack_retain(pack):NULL;
	aux_theme_pack_release(pack);
	check(pack&&held==pack&&!strcmp(aux_theme_pack_token(held,"md-sys-color-primary"),"#aabbcc"),
		"the cache keeps a released pack alive for a later load and retain");
	aux_theme_pack_release(held);
	pack=aux_theme_pack_load_roots("ocean",system,user);
	check(pack&&!strcmp(aux_theme_pack_name(pack),"User Ocean"),
		"a released cached pack can be loaded again");
	aux_theme_pack_release(pack);
	pack=aux_theme_pack_load_roots("ocean",system,NULL);
	check(pack&&!strcmp(aux_theme_pack_name(pack),"Ocean"),"the system pack loads without a user root");
	aux_theme_pack_release(pack);

	check(make_pack(system,"shadow","Shadow","dark","#010101")==0,
		"a system pack for the strict-override test is written");
	snprintf(path,sizeof(path),"%s/shadow",user);
	check(make_dir(path)==0,"a malformed user override directory is created");
	snprintf(path,sizeof(path),"%s/shadow/theme.conf",user);
	check(write_file(path,"version=1\nname=Broken\n",strlen("version=1\nname=Broken\n"))==0,
		"the malformed user override metadata is written");
	saved=quiet_stderr();
	pack=aux_theme_pack_load_roots("shadow",system,user);
	restore_stderr(saved);
	check(!pack&&errno==EINVAL,
		"a damaged user pack fails instead of silently loading the system pack");

	check(make_pack(user,"badcss","Bad CSS","dark","#010101")==0,
		"a user pack with invalid CSS is written");
	snprintf(path,sizeof(path),"%s/badcss/theme.css",user);
	check(write_file(path,".a{",3)==0,"the invalid theme CSS is written");
	saved=quiet_stderr();
	pack=aux_theme_pack_load_roots("badcss",system,user);
	restore_stderr(saved);
	check(!pack&&errno==EINVAL,"a user pack with invalid CSS fails instead of falling back");

	check(make_pack(system,"material3-user","Mask","dark","#000000")==0,
		"a reserved-id directory is written");
	count=0;
	check(aux_theme_pack_list_roots(system,NULL,packs,AUX_THEME_PACK_MAX,&count)==0,
		"reserved-id directories do not break listing");
	for(size_t index=0;index<count;index++)check(strcmp(packs[index].id,"material3-user"),"reserved ids are not listed");
	pack=aux_theme_pack_load_roots("material3-user",system,NULL);
	check(!pack&&errno==EINVAL,"reserved ids cannot be loaded from disk");

	snprintf(path,sizeof(path),"%s/broken",system);
	check(make_dir(path)==0,"a malformed pack directory is created");
	snprintf(path,sizeof(path),"%s/broken/theme.conf",system);
	check(write_file(path,"version=1\nname=Broken\n",strlen("version=1\nname=Broken\n"))==0&&
		(aux_theme_pack_load_roots("broken",system,NULL)==NULL&&errno==EINVAL),
		"missing required metadata is rejected");

	snprintf(path,sizeof(path),"%s/outside",base);
	check(make_pack(base,"outside","Outside","dark","#111111")==0,"an outside pack is created");
	snprintf(path,sizeof(path),"%s/linked",system);
	snprintf(target,sizeof(target),"%s/outside",base);
	check(symlink(target,path)==0&&
		(pack=aux_theme_pack_load_roots("linked",system,NULL))==NULL&&
		(errno==ELOOP||errno==ENOTDIR),
		"a symlinked pack directory is rejected");

	snprintf(path,sizeof(path),"%s/filelink",system);
	check(make_dir(path)==0,"a pack with a symlinked file is created");
	snprintf(path,sizeof(path),"%s/filelink/theme.conf",system);
	snprintf(target,sizeof(target),"%s/outside/theme.conf",base);
	check(symlink(target,path)==0&&
		(aux_theme_pack_load_roots("filelink",system,NULL)==NULL&&errno==ELOOP),
		"a symlinked metadata file is rejected");

	snprintf(path,sizeof(path),"%s/large",system);
	check(make_dir(path)==0,"an oversized pack directory is created");
	char*big=calloc(1,16386);
	check(big!=NULL,"oversized metadata data allocates");
	if(big){
		memset(big,'#',16385);
		snprintf(path,sizeof(path),"%s/large/theme.conf",system);
		check(write_file(path,big,16385)==0&&
			(aux_theme_pack_load_roots("large",system,NULL)==NULL&&errno==E2BIG),
			"metadata over 16 KiB is rejected");
		free(big);
	}

	pack=aux_theme_pack_load_roots("ocean",system,NULL);
	gui_theme theme;
	gui_theme_select(&theme,SHELL_PREFS_THEME_DARK);
	check(pack&&aux_theme_pack_gui_theme(pack,&theme)==0&&theme.accent.red==0x01&&
		theme.background.red==0x10&&theme.surface.red==0x40,
		"pack tokens map onto the shell palette");
	aux_theme_pack_release(pack);

	char longroot[512],segment[256];
	memset(segment,'l',240);segment[240]=0;
	snprintf(longroot,sizeof(longroot),"%s/%s",base,segment);
	check(make_dir(longroot)==0&&make_pack(longroot,"ocean","Long","dark","#010101")==0,
		"a pack below a long root is created");
	pack=aux_theme_pack_load_roots("ocean",longroot,NULL);
	check(!pack&&errno==EOVERFLOW,
		"a pack path that would be truncated is rejected instead of cached under another path");
	check(nftw(base,remove_entry,16,FTW_DEPTH|FTW_PHYS)==0,"theme-pack scratch data is removed");
}

int main(void){
	test_parser();
	test_recovery();
	test_review_values();
	test_values();
	test_bounds();
	test_truncation_and_mutation();
	test_theme_packs();
	if(failures){
		printf("css host selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("css host selftest: all checks passed\n");
	return 0;
}
