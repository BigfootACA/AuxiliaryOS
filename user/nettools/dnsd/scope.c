/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<ctype.h>
#include<string.h>
#include"dnsd.h"

static size_t name_length(const char*name){
	size_t length=strlen(name);
	if(length&&name[length-1]=='.')length--;
	return length;
}

bool dnsd_domain_match(const char*name,const char*domain,size_t*score){
	size_t nl=name_length(name),dl=name_length(domain);
	if(!dl||(dl==1&&domain[0]=='.')){
		*score=0;
		return true;
	}
	if(dl>nl||strncasecmp(name+nl-dl,domain,dl))return false;
	if(dl!=nl&&name[nl-dl-1]!='.')return false;
	*score=dl;
	return true;
}

static bool better(const dnsd_link*candidate,const dnsd_link*current,
	size_t score,size_t current_score){
	if(!current)return true;
	if(score!=current_score)return score>current_score;
	if(candidate->priority!=current->priority)
		return candidate->priority>current->priority;
	if(candidate->metric!=current->metric)
		return candidate->metric<current->metric;
	return strcmp(candidate->id,current->id)<0;
}

dnsd_link*dnsd_select_link(dnsd*d,const char*name){
	dnsd_link*best=NULL;
	dnsd_link*fallback=NULL;
	size_t best_score=0;
	if(!d||!name)return NULL;
	for(size_t i=0;i<d->nlinks;i++){
		dnsd_link*link=&d->links[i];
		size_t score;
		if(!link->nservers)continue;
		for(size_t j=0;j<link->ndomains;j++)
			if(dnsd_domain_match(name,link->domains[j],&score)&&
			   better(link,best,score,best_score)){
				best=link;
				best_score=score;
			}
		if(link->default_route&&better(link,fallback,0,0))fallback=link;
	}
	if(best)return best;
	if(fallback)return fallback;
	for(size_t i=0;i<d->nlinks;i++){
		dnsd_link*link=&d->links[i];
		if(link->nservers&&better(link,best,0,0))best=link;
	}
	return best;
}
