/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * simple-init's constructor macros, which its copy of Mini-XML uses to set up
 * the per-thread globals; here the library is built without threads and the
 * macros are plain ELF constructors.
 */

#ifndef MXML_CONSTRUCT_H
#define MXML_CONSTRUCT_H

#define SIMPLE_INIT_CONSTRUCTOR(fn) static void __attribute__((constructor)) fn##_ctor(void){fn();}
#define SIMPLE_INIT_DESTRUCTOR(fn) static void __attribute__((destructor)) fn##_dtor(void){fn();}

#endif
