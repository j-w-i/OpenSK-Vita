/* Directory packages contain data only. All offsets address the data area
 * before the manifest and footer. Keep native scripts and feature flags out. */
#include <osk/texture.h>
#include <osk/mesh.h>
#include <osk/textail.h>

static int part_ok(uint32_t at,uint64_t bytes,uint32_t size){
    return at<=size && bytes<=size-at;
}
static int chunk(FILE *f,unsigned at,void *out,unsigned len){
    return !fseek(f,(long)at,SEEK_SET)&&fread(out,1,len,f)==len;
}
static int texture_ok(FILE *f,const OskPakEntry *e,const OskTexTailEntry *tail){
    OskTextureHeader h;
    if(e->size<sizeof h||!asset_bytes(f,e->offset,&h,sizeof h)||
       h.magic!=OSK_TEXTURE_MAGIC||h.version!=OSK_TEXTURE_VERSION||
       !h.width||!h.height||h.width>4096||h.height>4096||!h.mip_count||
       h.mip_count>OSK_TEXTURE_MAX_MIPS||h.format<1||h.format>8||h.layout>2||
       h.data_offset<sizeof h||!h.data_size||!part_ok(h.data_offset,h.data_size,e->size))return 0;
    for(unsigned j=0;j<h.mip_count;j++){
        unsigned w=h.width>>j,v=h.height>>j;
        if(!w)w=1;
        if(!v)v=1;
        unsigned bytes=h.format<=5?((w+3)/4)*((v+3)/4)*((h.format==1||h.format==4)?8:16):
                       w*v*(h.format==6?4:h.format==7?2:1);
        if(!part_ok(h.mip_offset[j],bytes,h.data_size)||(j&&h.mip_offset[j]<=h.mip_offset[j-1]))return 0;
    }
    if(tail && (h.width!=tail->width||h.height!=tail->height||
       h.format!=tail->format||h.layout!=tail->layout||h.mip_count!=tail->mip_count||
       h.data_offset!=tail->src_data_offset||h.data_size!=tail->full_data_size||
       h.data_size-h.mip_offset[tail->first_mip]!=tail->tail_size))return 0;
    return 1;
}
static int mesh_ok(FILE *f,const OskPakEntry *e){
    OskMeshHeader h;
    if(!(e->size>=sizeof h&&asset_bytes(f,e->offset,&h,sizeof h)&&
        h.vertex_stride==osk_vertex_stride(h.vertex_format)&&
        h.submesh_offset>=sizeof h&&h.material_offset>=sizeof h&&
        h.magic==OSK_MESH_MAGIC&&h.version==OSK_MESH_VERSION&&h.vertex_count&&h.vertex_stride&&
        h.index_count&&h.material_count&&h.submesh_count&&h.vertex_offset>=sizeof h&&h.index_offset>=sizeof h&&
        part_ok(h.vertex_offset,(uint64_t)h.vertex_count*h.vertex_stride,e->size)&&
        part_ok(h.index_offset,2ull*h.index_count,e->size)&&
        part_ok(h.submesh_offset,sizeof(OskSubmesh)*(uint64_t)h.submesh_count,e->size)&&
        part_ok(h.material_offset,sizeof(OskMaterial)*(uint64_t)h.material_count,e->size)))return 0;

    for(unsigned j=0;j<h.submesh_count;j++){
        OskSubmesh sub;
        if(!asset_bytes(f,e->offset+h.submesh_offset+j*sizeof sub,&sub,sizeof sub)||sub.material>=h.material_count||sub.vertex_count>65536||
           sub.index_count%3||!part_ok(sub.vertex_first,sub.vertex_count,h.vertex_count)||
           !part_ok(sub.index_first,sub.index_count,h.index_count))return 0;
    }
    return 1;
}
static int previews_ok(FILE *f,const OmDef *d,const OskPakEntry *a,unsigned n,
                       OskTexTailEntry **entries,unsigned *total,uint32_t *signature){
    OskTexTailHeader h;
    if(d->extra<64||d->extra>2u*1024*1024||!chunk(f,d->at,&h,sizeof h)||
       h.magic!=OSK_TEXTAIL_MAGIC||h.version!=1||h.entry_offset!=64||h.max_dim!=16||
       !h.entry_count||h.entry_count>n||h.data_offset!=64+48*h.entry_count||
       (uint64_t)h.data_offset+h.data_size!=d->extra)return 0;
    unsigned j=0;
    unsigned bytes=sizeof(OskTexTailEntry)*h.entry_count;
    *entries=malloc(bytes);
    if(!*entries||!chunk(f,d->at+64,*entries,bytes))return 0;
    *total=h.entry_count;
    *signature=sum(sum(*signature,&h,sizeof h),*entries,bytes);
    for(unsigned i=0;i<h.entry_count;i++){
        OskTexTailEntry t=(*entries)[i];
        while(j<n&&a[j].key<t.key)j++;
        if(j==n||a[j].key!=t.key||a[j].type!=OSK_ASSET_TEXTURE||
           a[j].offset!=t.src_offset||a[j].size!=t.src_size||!t.tail_size||
           !part_ok(t.tail_offset,t.tail_size,h.data_size)||t.first_mip>=t.mip_count||
           t.mip_count>16||!t.width||!t.height||t.tail_size>t.full_data_size||
           !part_ok(t.src_data_offset,t.full_data_size,t.src_size))return 0;
        j++;
    }
    return 1;
}
static int assets_ok(FILE *f,int id,uint64_t **keys,unsigned *used,int index_only){
    const OmDef *d=defs+id;
    OskPakHeader h;
    const unsigned end=d->kind==6?d->at:d->bytes;
    if((d->kind==6&&(d->extra>d->bytes||end!=d->bytes-d->extra))||
       end<64||!chunk(f,0,&h,sizeof h)||h.magic!=OSK_PAK_MAGIC||
       h.version!=1||h.header_size!=64||!h.entry_count||h.entry_count>4096||
       h.toc_offset<64||h.toc_offset>end||h.entry_count>(end-h.toc_offset)/32||
       h.names_offset>end||h.names_size>end-h.names_offset)return 0;
    OskPakEntry *a=malloc(32*h.entry_count);
    int ok=a&&chunk(f,h.toc_offset,a,32*h.entry_count);
    uint32_t signature=sum(~0u,&h,sizeof h);
    if(ok)signature=sum(signature,a,32*h.entry_count);
    OskTexTailEntry *tails=NULL;
    unsigned nt=0,next_tail=0;
    if(ok&&d->kind==6)ok=previews_ok(f,d,a,h.entry_count,&tails,&nt,&signature);
    /* The exact index used for dependency and conflict resolution must
       still match when the user presses Start. */
    if(ok&&keys)state[id].index_crc=signature;
    if(ok&&!keys&&state[id].index_crc!=signature)ok=0;
    int streaming=ok&&!index_only;
    if(streaming)ok=stream_begin(f,d->bytes);
    for(unsigned i=0;ok&&i<h.entry_count;i++){
        const OskPakEntry *e=a+i;
        const OskTexTailEntry *tail=next_tail<nt&&tails[next_tail].key==e->key?&tails[next_tail++]:NULL;
        ok=e->key&&(!i||e->key>a[i-1].key)&&!e->flags&&e->size&&e->raw_size==e->size&&
           e->offset>=64&&e->offset<=h.toc_offset&&e->size<=h.toc_offset-e->offset&&!(e->offset&63u);
        if(ok)switch(e->type){
            case OSK_ASSET_MESH:ok=e->size>=sizeof(OskMeshHeader)&&(index_only||mesh_ok(f,e));break;
            case OSK_ASSET_TEXTURE:ok=e->size>=sizeof(OskTextureHeader)&&(index_only||texture_ok(f,e,tail));break;
            default:ok=0;break;
        }
    }
    if(next_tail!=nt)ok=0;
    free(tails);
    if(streaming&&stream.file)ok=stream_finish(ok,d->crc);
    if(ok&&keys){
        *keys=malloc(8*h.entry_count);
        if(!*keys)ok=0;
        else {
            *used=h.entry_count;
            for(unsigned i=0;i<h.entry_count;i++)(*keys)[i]=a[i].key;
        }
    }
    free(a);
    return ok;
}
