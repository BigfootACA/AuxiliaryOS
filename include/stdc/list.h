/*
 *
 * Copyright (C) 2021 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 */

/*
 * Simple implementation of bidirectional linked list
 */

#ifndef _LIST_H
#define _LIST_H

#include<stddef.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

// bidirectional linked list
typedef struct list list;
typedef struct list_ext list_ext;
struct list{
	list*prev;
	list*next;
};
struct list_ext{
	list head;
	void*data;
};
#define HAVE_list

#if defined(HAVE_size_t)
/*
 * A FIFO queue over the same nodes.
 *
 * The bare `list**` head pointer idiom below cannot append in constant time:
 * list_obj_add() has to walk to the tail to find where to put the new node,
 * so every "append" is O(N). That is why anything needing FIFO order — a run
 * queue, a wait queue, a log buffer — was paying a linear scan per insert.
 *
 * Keeping the tail is the whole trick. Use this whenever order matters; use
 * the plain list_obj_* calls when it does not.
 */
typedef struct list_queue{
	list*head;
	list*tail;
	size_t count;
}list_queue;
#define HAVE_list_queue
#define list_queue_initiator (list_queue){NULL,NULL,0}
#endif

#if defined(HAVE_bool)
typedef bool(*list_sorter)(list*f1,list*f2);
#define HAVE_list_sorter
typedef bool(*list_comparator)(list*f,void*data);
#define HAVE_list_comparator
#endif

// src/lib/list.c: add new after point
extern int list_add(list*point,list*new);

// src/lib/list.c: new and add new after point
extern int list_add_new(list_ext*point,void*data);

// src/lib/list.c: add new before point
extern int list_insert(list*point,list*new);

// src/lib/list.c: new and add new before point
extern int list_insert_new(list_ext*point,void*data);

// src/lib/list.c: add items to the end of the list
extern int list_push(list*point,list*new);

// src/lib/list.c: new and add items to the end of the list
extern int list_push_new(list_ext*point,void*data);

// src/lib/list.c: add items to the head of the list
extern int list_unshift(list*point,list*new);

// src/lib/list.c: new and add items to the head of the list
extern int list_unshift_new(list_ext*point,void*data);

// src/lib/list.c: remove an item from list
extern int list_remove(list*point);

#if defined(HAVE_runnable_t)
// src/lib/list.c: remove an item from list and free
extern int list_remove_free(list*point,runnable_t*datafree);

// src/lib/list.c: free an item
extern int list_free_item(list*point,runnable_t*datafree);

// src/lib/list.c: free all items in list
extern int list_free_all(list*point,runnable_t*datafree);

// src/lib/list.c: free all items in list from last to first
extern int list_free_all_reverse(list*point,runnable_t*datafree);
#endif

// src/lib/list.c: count items
extern int list_count(list*point);

// src/lib/list.c: swap item and prev item
extern int list_swap_prev(list*point);

// src/lib/list.c: swap item and next item
extern int list_swap_next(list*point);

// src/lib/list.c: new item with data
extern list_ext*list_new(void*data);

// src/lib/list.c: seek to list end (last item)
extern list*list_last(list*point);

// src/lib/list.c: seek to list start (first item)
extern list*list_first(list*point);

// src/lib/list.c: merge two list
extern list*list_merge(list*lst1,list*lst2);

// src/lib/list.c: duplicate list
extern list_ext*list_duplicate(list_ext*lst,list_ext*end);

// src/lib/list.c: duplicate chars list
extern list_ext*list_duplicate_chars(list_ext*lst,list_ext*end);

// src/lib/list.c: lookup list by data
extern list_ext*list_lookup_data(list_ext*lst,void*data);

#if defined(HAVE_bool)
// src/lib/list.c: return true if there is only one item in the list
extern bool list_is_alone(list*point);
#endif

/*
 * src/lib/list.c: add item to a list end.
 *
 * O(N): it walks to the tail to find where to link. Prefer list_obj_insert()
 * when the order does not matter, or list_queue when it does.
 */
extern int list_obj_add(list**lst,list*item);

// src/lib/list.c: add item to a list head, O(1)
extern int list_obj_insert(list**lst,list*item);

// src/lib/list.c: new and add item to a list end
extern int list_obj_add_new(list_ext**lst,void*data);

// src/lib/list.c: new and add item to a list head
extern int list_obj_insert_new(list_ext**lst,void*data);

// src/lib/list.c: strip item from a list
extern int list_obj_strip(list**lst,list*item);

#if defined(HAVE_list_queue)
/*
 * src/lib/list.c: the FIFO queue. Every one of these is O(1), including
 * removing an element from the middle, which is what the doubly linked node
 * is actually good for.
 */
extern void list_queue_push(list_queue*q,list*item);
// to the front, to come out next
extern void list_queue_push_head(list_queue*q,list*item);
// just ahead of at, which is in q; at the end when at is NULL
extern void list_queue_insert_before(list_queue*q,list*at,list*item);
extern list*list_queue_pop(list_queue*q);
extern void list_queue_remove(list_queue*q,list*item);
#if defined(HAVE_bool)
extern bool list_queue_empty(const list_queue*q);
#endif
#endif

// src/lib/list.c: replace item to another item from a list
extern int list_obj_replace(list**lst,list*old,list*new);

#if defined(HAVE_runnable_t)
// src/lib/list.c: delete item from a list
extern int list_obj_del(list**lst,list*item,runnable_t*datafree);

// src/lib/list.c: lookup item and delete from a list
extern int list_obj_del_data(list_ext**lst,void*data,runnable_t*datafree);
#endif

#if defined(HAVE_list_sorter)
// src/lib/list.c: sort a list
extern int list_sort(list*lst,list_sorter sorter);
#endif

#if defined(HAVE_list_comparator)
// src/lib/list.c: search a list object
extern list*list_search_one(list*lst,list_comparator comparator,void*data);
#endif

#if defined(HAVE_bool)
// src/lib/list.c: compare pointer
extern bool list_pointer_comparator(list*f,void*v);

// src/lib/list.c: compare string
extern bool list_string_comparator(list*f,void*v);

// src/lib/list.c: compare string without case
extern bool list_string_case_comparator(list*f,void*v);

// src/lib/list.c: sort string
extern bool list_string_sorter(list*l1,list*l2);
#endif

// src/lib/list.c: search a string
extern list*list_search_string(list*lst,const char*str);

// src/lib/list.c: search a string ignore case
extern list*list_search_case_string(list*lst,const char*str);

// src/lib/list.c: default free runnable
extern int list_default_free(void*data);

// src/lib/list.c: reverse a list
extern int list_reverse(list*lst);

#if defined(HAVE_size_t)
// src/lib/list.c: convert list to string
extern char*list_string_append(list_ext*lst,char*buff,size_t len,char*sep);
#endif

#define list_first_ext(l) (list_ext*)list_first((list*)(l))
#define list_last_ext(l) (list_ext*)list_last((list*)(l))
#define list_next_ext(l) ((list_ext*)(((list_ext*)(l))->head.next))
#define list_prev_ext(l) ((list_ext*)(((list_ext*)(l))->head.prev))
#define list_next(l) ((list*)(((list*)(l))->next))
#define list_prev(l) ((list*)(((list*)(l))->prev))

#if defined(EINVAL)
#define _NOTNULL(data,ret,rx) {if(!data){rx(EINVAL);}else{return ret;}}
#if defined(_STDLIB_H)
#define _NF_NOTNULL(data,ret,rx) {if(!data){rx(EINVAL);}else{int i=ret;if(i<00)free(data);return i;}}
#define _PF_NOTNULL(data,ret,rx) {if(!data){rx(EINVAL);}else{void*i=ret;if(!i)free(data);return i;}}
#endif
#endif
#if defined(_NOTNULL)
#define _N_NOTNULL(data,ret) _NOTNULL(data,ret,ERET)
#define _P_NOTNULL(data,ret) _NOTNULL(data,ret,EPRET)
#endif
#if defined(header_func)
#define _DECLARE_NOT_NULL(_name,_base,_ret,_notnull,...)\
	header_func _ret _name(__VA_ARGS__ void*data)_notnull(data,_base)
#endif
#if defined(_DECLARE_NOT_NULL)&&defined(_N_NOTNULL)
#define _DECLARE_N_NOT_NULL(_name,_base,...)_DECLARE_NOT_NULL(_name,_base,int,_N_NOTNULL,__VA_ARGS__)
#endif
#if defined(_DECLARE_N_NOT_NULL)
#define _DECLARE_NX_NOT_NULL(_name,_base)_DECLARE_N_NOT_NULL(_name,_base(point,data),list_ext*point,)
#endif
#if defined(_DECLARE_NX_NOT_NULL)
_DECLARE_NX_NOT_NULL(list_add_new_notnull,list_add_new)
_DECLARE_NX_NOT_NULL(list_push_new_notnull,list_push_new)
_DECLARE_NX_NOT_NULL(list_insert_new_notnull,list_insert_new)
_DECLARE_NX_NOT_NULL(list_unshift_new_notnull,list_unshift_new)
#endif
#if defined(_DECLARE_N_NOT_NULL)
_DECLARE_N_NOT_NULL(list_obj_add_new_notnull,list_obj_add_new(point,data),list_ext**point,)
#endif
#if defined(_DECLARE_NOT_NULL)&&defined(_P_NOTNULL)
_DECLARE_NOT_NULL(list_new_notnull,list_new(data),list_ext*,_P_NOTNULL,)
#endif

// duplicate and new
#if defined(_STDLIB_H)&&defined(header_func)
#define _DECLARE_DUP(_name,_base,_ret,_dups,_arg,_if,...)\
	header_func _ret _name(__VA_ARGS__){\
		void*dup=(void*)_dups;\
		_ret ret=_base _arg;\
		if(_if)free(dup);\
		return ret;\
	}
#endif
#if defined(_DECLARE_DUP)&&defined(_STDLIB_H)&&defined(_DECLARE_NX_NOT_NULL)
#define _DECLARE_X_DUP(_name,_ret,_arg,_ifs,...) \
	_DECLARE_DUP(_name##_dup,_name##_notnull,_ret,memdup(data,len),_arg,_ifs,__VA_ARGS__ void*data,size_t len)\
	_DECLARE_DUP(_name##_strdup,_name##_notnull,_ret,strdup(data),_arg,_ifs,__VA_ARGS__ const char*data)\
	_DECLARE_DUP(_name##_strndup,_name##_notnull,_ret,strndup(data,len),_arg,_ifs,__VA_ARGS__ const char*data,size_t len)
#endif
#if defined(_DECLARE_X_DUP)
#define _DECLARE_PX_DUP(_name) _DECLARE_X_DUP(_name,int,(point,dup),ret<0,list_ext*point,)
#endif
#if defined(_DECLARE_PX_DUP)
_DECLARE_PX_DUP(list_add_new)
_DECLARE_PX_DUP(list_push_new)
_DECLARE_PX_DUP(list_insert_new)
_DECLARE_PX_DUP(list_unshift_new)
#endif
#if defined(_DECLARE_X_DUP)
_DECLARE_X_DUP(list_new,list_ext*,(dup),!ret)
_DECLARE_X_DUP(list_obj_add_new,int,(point,dup),ret<0,list_ext**point,)
#endif

// use default free
#define list_free_item_def(point)list_free_item(point,list_default_free)
#define list_free_all_def(point)list_free_all(point,list_default_free)
#define list_remove_free_def(point)list_remove_free(point,list_default_free)

// get item data with type
#if defined(HAVE_list)
#define LIST_DATA(_list,_type)((_type)((list_ext*)(_list))->data)
#define LIST_DATA_DECLARE(_name,_list,_type) _type _name=LIST_DATA(_list,_type)
#endif

#ifdef __cplusplus
}
#endif
#endif
