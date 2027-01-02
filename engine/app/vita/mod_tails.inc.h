#include <osk/textail.h>
/* A small extra allocation for each mod's preview table. Keep base tails in
 * place and merge sorted lists backwards, so a second base copy isn't needed. */
unsigned om_tail_reserve(void){
    unsigned extra=0;
    for(int i=0;i<count;i++)if(om_ready(i)&&defs[i].kind==6)extra+=defs[i].extra;
    return extra;
}
static int merge_one(OskTexTailHeader *h,unsigned cap,const OmDef *d,const char *path){
    if(!d->extra || d->extra>2u*1024*1024 || d->extra>d->bytes || d->at!=d->bytes-d->extra)return 0;
    FILE *f=fopen(path,"rb");if(!f)return 0;
    unsigned char *buf=malloc(d->extra);
    int ok=buf&&!fseek(f,(long)d->at,SEEK_SET)&&fread(buf,1,d->extra,f)==d->extra;
    fclose(f);if(!ok){free(buf);return 0;}
    OskTexTailHeader *m=(void *)buf;
    if(d->extra<64 || m->magic!=OSK_TEXTAIL_MAGIC || m->version!=1 || m->entry_offset!=64 ||
       !m->entry_count || m->entry_count>4096 || m->data_offset!=64+48*m->entry_count ||
       (uint64_t)m->data_offset+m->data_size!=d->extra || m->max_dim!=16 ||
       (uint64_t)h->data_offset+h->data_size+d->extra-64>cap){free(buf);return 0;}
    OskTexTailEntry *a=(void *)((unsigned char *)h+h->entry_offset),*b=(void *)(buf+64);
    unsigned i=h->entry_count,j=m->entry_count;
    /* Only accept the locally built preview table; bad data never edits the base. */
    for(unsigned k=0;k<j;k++){
        const OskTexTailEntry *e=b+k;
        if((k&&e->key<=b[k-1].key)||!e->tail_size||(uint64_t)e->tail_offset+e->tail_size>m->data_size||
           e->first_mip>=e->mip_count||e->mip_count>16||e->tail_size>e->full_data_size||
           !e->width||!e->height||e->src_offset>d->at||e->src_size>d->at-e->src_offset||
           (uint64_t)e->src_data_offset+e->full_data_size>e->src_size){free(buf);return 0;}
    }
    unsigned overlap=0;
    for(unsigned u=0,v=0;u<i&&v<j;){
        if(a[u].key==b[v].key){overlap++;u++;v++;}
        else if(a[u].key<b[v].key)u++;
        else v++;
    }
    unsigned n=i+j-overlap,shift=48u*(j-overlap);
    unsigned char *data=(unsigned char *)h+h->data_offset;
    memmove(data+shift,data,h->data_size);
    memcpy(data+shift+h->data_size,buf+m->data_offset,m->data_size);
    h->data_offset+=shift;h->entry_count=n;
    while(j){
        if(i&&a[i-1].key>b[j-1].key){--i;--n;a[n]=a[i];}
        else{
            if(i&&a[i-1].key==b[j-1].key)--i;
            --j;--n;a[n]=b[j];a[n].tail_offset+=h->data_size;
        }
    }
    h->data_size+=m->data_size;h->source_count++;
    free(buf);return 1;
}
void om_tail_merge(void *mem,unsigned size,unsigned cap){
    OskTexTailHeader *h=mem;
    if(!h||size<64||size>cap||h->entry_offset!=64||h->max_dim!=16||
       (uint64_t)h->entry_count*48+64!=h->data_offset||(uint64_t)h->data_offset+h->data_size>size)return;
    for(int i=0;i<count;i++)if(om_ready(i)&&defs[i].kind==6)merge_one(h,cap,defs+i,state[i].path);
}
