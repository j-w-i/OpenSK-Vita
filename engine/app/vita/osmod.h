#pragma once
#include <stdint.h>
#include <stdio.h>

#ifndef OM_DIR
#define OM_DIR "ux0:data/opensk/mods/"
#endif
#ifndef OM_USER
#define OM_USER "ux0:data/opensk/"
#endif
enum { OM_CAP=32 };
typedef struct {
    int listing,number,count;
    const char *id;
    unsigned done,size;
    uint64_t prior,total;
} OmProgress;
typedef int (*OmNotify)(const OmProgress *p);

/* Startup only. The menu uses om_on for proposed selections. Reads are
 * available only after om_prepare commits the entire checked set. */
int om_catalogue(OmNotify cb);
int om_prepare(OmNotify cb,int *bad);
int om_count(void);
const char *om_id(int i);
const char *om_problem(int i);
int om_present(int i);
int om_on(int i);
int om_wanted(int i);
void om_switch(int i);
void om_bypass(void);
int om_save(void);
int om_ready(int i);
const char *om_path(int i);
unsigned om_tail_reserve(void);
void om_tail_merge(void *mem,unsigned size,unsigned cap);
void om_report(FILE *f);
