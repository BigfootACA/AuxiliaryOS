/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>

typedef struct tsort_node{
	char*name;
	size_t*edges;
	size_t edge_count,edge_capacity,incoming;
	bool emitted;
}tsort_node;

typedef struct tsort_graph{
	tsort_node*nodes;
	size_t count,capacity;
}tsort_graph;

static void tsort_free(tsort_graph*graph){
	for(size_t i=0;i<graph->count;i++)free(graph->nodes[i].name),free(graph->nodes[i].edges);
	free(graph->nodes);
}

static ssize_t tsort_node_get(tsort_graph*graph,const char*name){
	for(size_t i=0;i<graph->count;i++)if(!strcmp(graph->nodes[i].name,name))return (ssize_t)i;
	if(graph->count==graph->capacity){
		size_t capacity=graph->capacity?graph->capacity*2:32;
		tsort_node*nodes=realloc(graph->nodes,capacity*sizeof(*nodes));
		if(!nodes)return -1;
		graph->nodes=nodes,graph->capacity=capacity;
	}
	memset(&graph->nodes[graph->count],0,sizeof(*graph->nodes));
	if(!(graph->nodes[graph->count].name=strdup(name)))return -1;
	return (ssize_t)graph->count++;
}

static int tsort_edge(tsort_graph*graph,size_t from,size_t to){
	tsort_node*node=&graph->nodes[from];
	if(from==to)return 0;
	for(size_t i=0;i<node->edge_count;i++)if(node->edges[i]==to)return 0;
	if(node->edge_count==node->edge_capacity){
		size_t capacity=node->edge_capacity?node->edge_capacity*2:8;
		size_t*edges=realloc(node->edges,capacity*sizeof(*edges));
		if(!edges)return -1;
		node->edges=edges,node->edge_capacity=capacity;
	}
	node->edges[node->edge_count++]=to,graph->nodes[to].incoming++;
	return 0;
}

int tsort_main(int argc,char**argv){
	static const struct option long_options[]={
		{"help",no_argument,NULL,'h'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	tsort_graph graph={0};
	char*data,*save=NULL,*word,*pending=NULL;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"hV",long_options,NULL))!=-1)
		if(option=='h')return toolbox_print_help("tsort")<0?1:0;
		else if(option=='V')return toolbox_print_version("tsort")<0?1:0;
		else return 1;
	if(argc-optind>1){error_msg("extra operand '%s'",argv[optind+1]);return 1;}
	if(!(data=read_all(optind<argc?argv[optind]:"-",NULL))){perror_msg(optind<argc?argv[optind]:NULL);return 1;}
	for(word=strtok_r(data," \t\r\n",&save);word;word=strtok_r(NULL," \t\r\n",&save)){
		if(!pending)pending=word;
		else{
			ssize_t from=tsort_node_get(&graph,pending),to=tsort_node_get(&graph,word);
			if(from<0||to<0||tsort_edge(&graph,(size_t)from,(size_t)to)<0){perror_msg(NULL);status=1;goto out;}
			pending=NULL;
		}
	}
	if(pending){error_msg("input contains an odd number of tokens");status=1;goto out;}
	for(size_t emitted=0;emitted<graph.count;emitted++){
		ssize_t selected=-1;
		for(size_t i=0;i<graph.count;i++)if(!graph.nodes[i].emitted&&!graph.nodes[i].incoming&&
		   (selected<0||strcmp(graph.nodes[i].name,graph.nodes[selected].name)<0))selected=(ssize_t)i;
		if(selected<0){
			for(size_t i=0;i<graph.count;i++)if(!graph.nodes[i].emitted){selected=(ssize_t)i;break;}
			error_msg("input contains a loop involving '%s'",graph.nodes[selected].name);status=1;
		}
		puts(graph.nodes[selected].name),graph.nodes[selected].emitted=true;
		for(size_t i=0;i<graph.nodes[selected].edge_count;i++)graph.nodes[graph.nodes[selected].edges[i]].incoming--;
	}
	out:free(data);tsort_free(&graph);return status;
}
