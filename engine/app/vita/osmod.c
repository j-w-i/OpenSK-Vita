/* OpenSK package reader. All state belongs to the main thread at boot. */
#include "app/vita/osmod.h"
#include <osk/pak.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
typedef struct { unsigned kind,bytes,crc,at,extra; } OmDef;
typedef struct {
    char sig[8];uint16_t version,kind;
    uint32_t size,crc,at,extra;
    char id[32];uint32_t check;
} Footer;
_Static_assert(sizeof(Footer)==64,"OSMOD2 footer");

static uint32_t table[256],slices[3][256];
static unsigned sum(unsigned h,const void *bytes,unsigned n){
    const unsigned char *b=bytes;
    /* Little-endian Vita, four CRC bytes per iteration. */
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    while(n>=4){
        uint32_t x;
        memcpy(&x,b,4);x^=h;
        h=slices[2][x&255]^slices[1][(x>>8)&255]^slices[0][(x>>16)&255]^table[x>>24];
        n-=4;b+=4;
    }
#endif
    while(n--)h=table[(h^*b++)&255]^(h>>8);
    return h;
}
#include "scan_io.inc.h"
#ifdef __vita__
#include <psp2/io/dirent.h>
#else
#include <dirent.h>
#endif
typedef struct {
    char title[48],version[16],description[128],requires[2][32],conflicts[2][32];
    uint32_t flags;
} OmInfo;
_Static_assert(sizeof(OmInfo)==324,"OSMOD2 metadata");
typedef struct {
    char path[128], id[32];
    OmInfo info;
    const char *reason;
    uint32_t pin, index_crc;
    int valid, want, active, verified, duplicate, dep[2], clash[2];
} OmState;
static OmState state[OM_CAP];
static OmDef defs[OM_CAP];
static unsigned char overlap[OM_CAP][OM_CAP];
static int count;
static int codepoint(int c){
    return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9');
}
static int id_ok(const char *s){
    if(!codepoint(*s))return 0;
    for(;*s;s++)if(!codepoint(*s)&&*s!='_'&&*s!='-')return 0;
    return 1;
}
static int field_ok(const char *s,unsigned n){
    for(unsigned i=0;i<n;i++){
        if(!s[i])return 1;
        if((unsigned char)s[i]<32||(unsigned char)s[i]>126)return 0;
    }
    return 0;
}
static int locate(const char *id){
    if(!*id)return -1;
    for(int i=0;i<count;i++)if(!strcasecmp(state[i].id,id))return i;
    return -2;
}
static void discover(const char *name){
    size_t n=strlen(name);
    if(n<=6||strcasecmp(name+n-6,".osmod"))return;
    if(n-6>31)return;
    char id[32];memcpy(id,name,n-6);id[n-6]=0;
    if(!id_ok(id))return;
    int i=locate(id);
    if(i<0)return;
    if(state[i].path[0]){state[i].duplicate=1;return;}
    int len=snprintf(state[i].path,sizeof state[i].path,"%s%s",OM_DIR,name);
    if(len<0||len>=(int)sizeof state[i].path)state[i].path[0]=0;
}
static void directory(void){
#ifdef __vita__
    char folder[]=OM_DIR;
    if(sizeof folder>2&&folder[sizeof folder-2]=='/')folder[sizeof folder-2]=0;
    SceUID fd=sceIoDopen(folder);
    if(fd<0)return;
    SceIoDirent ent;
    for(;;){
        memset(&ent,0,sizeof ent);
        if(sceIoDread(fd,&ent)<=0)break;
        ent.d_name[sizeof ent.d_name-1]=0;
        discover(ent.d_name);
    }
    sceIoDclose(fd);
#else
    DIR *dir=opendir(OM_DIR);
    if(!dir)return;
    struct dirent *ent;
    while((ent=readdir(dir)))discover(ent->d_name);
    closedir(dir);
#endif
}
static int metadata_ok(const OmInfo *m,const char *id){
    if(m->flags != 0||!field_ok(m->title,48)||!m->title[0]||!field_ok(m->version,16)||!m->version[0]||
       !field_ok(m->description,128))return 0;
    for(int j=0;j<2;j++){
        const char *p=m->requires[j],*q=m->conflicts[j];
        if(!field_ok(p,32)||!field_ok(q,32)||(*p&&(!id_ok(p)||!strcasecmp(p,id)))||
           (*q&&(!id_ok(q)||!strcasecmp(q,id))))return 0;
    }
    return 1;
}
#include "dynamic_data.inc.h"
static int same_asset(const uint64_t *a,unsigned na,const uint64_t *b,unsigned nb){
    for(unsigned i=0,j=0;i<na&&j<nb;){
        if(a[i]==b[j])return 1;
        if(a[i]<b[j])i++;else j++;
    }
    return 0;
}

/* Only explicit local review entries are candidates for discovery. The
 * pinned checksum covers the metadata and the footer, including payload CRC.
 * Display the reviewed ID, never free text read from the package. */
static void approved(void) {
    FILE *f=fopen(OM_DIR "approved.txt","r");
    if(!f)return;
    char line[96];
    int ok=1;
    while(fgets(line,sizeof line,f)){
        line[strcspn(line,"\r\n")]=0;
        if(!*line)continue;
        char *sep=strchr(line,' ');
        if(!sep || sep-line>31 || strlen(sep+1)!=8 ||
           strspn(sep+1,"0123456789abcdefABCDEF")!=8){ok=0;break;}
        *sep++=0;
        if(!id_ok(line)||locate(line)!=-2||count>=OM_CAP){ok=0;break;}
        strcpy(state[count].id,line);
        state[count++].pin=(uint32_t)strtoul(sep,NULL,16);
    }
    if(!ok||ferror(f))count=0;
    fclose(f);
}
static int dynamic_check(FILE *f,int id,uint64_t **keys,unsigned *used){
    OmState *s=&state[id];
    Footer foot;
    OmInfo m;
    if(fseek(f,0,SEEK_END))return 0;
    long n=ftell(f);
    if(n<389||fseek(f,-64,SEEK_END)||fread(&foot,1,64,f)!=64||
       memcmp(foot.sig,"OSMOD2\0",8)||foot.version!=2||
       (foot.kind!=1 && foot.kind!=6)||!field_ok(foot.id,32)||
       strcasecmp(s->id,foot.id)||!foot.size||foot.size>128u*1024*1024||
       n!=(long)(foot.size+sizeof m+64)||!chunk(f,foot.size,&m,sizeof m)||
       !metadata_ok(&m,s->id)||foot.check!=s->pin||
       foot.check!=~sum(sum(~0u,&m,sizeof m),&foot,60)||
       (foot.kind==1&&(foot.at||foot.extra)))return 0;
    OmDef *d=defs+id;
    if(keys){
        *d=(OmDef){foot.kind,foot.size,foot.crc,foot.at,foot.extra};
        s->info=m;
        for(int k=0;k<2;k++){
            s->dep[k]=locate(m.requires[k]);
            s->clash[k]=locate(m.conflicts[k]);
        }
    }else if(memcmp(&s->info,&m,sizeof m)||d->bytes!=foot.size||d->crc!=foot.crc||
             d->kind!=foot.kind||d->at!=foot.at||d->extra!=foot.extra)return 0;
    return assets_ok(f,id,keys,used,keys!=NULL);
}
static int inspect(int i,uint64_t **keys,unsigned *used){
    if(!state[i].path[0]||state[i].duplicate)return 0;
    FILE *f=fopen(state[i].path,"rb");
    if(!f)return 0;
    int ok=dynamic_check(f,i,keys,used);
    fclose(f);
    return ok;
}
static int committed;
static int known(int i){return (unsigned)i<(unsigned)count;}
int om_count(void){return count;}
int om_present(int i){return known(i)?state[i].valid:0;}
int om_on(int i){return known(i)&&state[i].active;}
int om_wanted(int i){return known(i)&&state[i].want;}
int om_ready(int i){return committed&&om_on(i)&&state[i].verified;}
const char *om_id(int i){return known(i)?state[i].id:"";}
const char *om_path(int i){return om_ready(i)?state[i].path:"";}
const char *om_problem(int i){return known(i)&&state[i].reason?state[i].reason:"";}
static const char *blocker(int i){
    OmState *s=state+i;
    if(s->duplicate)return "Duplicate ID";
    if(s->valid<0)return "Check package or approval";
    if(!s->valid||!s->want)return NULL;
    for(int k=0;k<2;k++)
        if(s->dep[k]!=-1&&!om_on(s->dep[k]))return "Dependency missing, off or circular";
    unsigned extra=defs[i].extra;
    for(int j=0;j<count;j++)if(i!=j&&om_on(j)){
        if(overlap[i][j]||s->clash[0]==j||s->clash[1]==j||
           state[j].clash[0]==i||state[j].clash[1]==i)
            return "Conflicting package or asset key";
        extra+=defs[j].extra;
    }
    return extra>8u*1024*1024?"Preview budget exceeded":NULL;
}
static void resolve(void){
    committed=0;
    for(int i=0;i<count;i++)state[i].active=state[i].verified=0;
    for(int pass=0;pass<count;pass++){
        int changed=0;
        for(int i=0;i<count;i++){
            OmState *s=state+i;
            if(s->valid==1&&s->want&&!s->active&&!blocker(i)){
                s->active=1;changed=1;
            }
        }
        if(!changed)break;
    }
    for(int i=0;i<count;i++)state[i].reason=blocker(i);
}
void om_switch(int i){
    if(om_present(i)!=1)return;
    state[i].want=!state[i].want;
    resolve();
}
void om_bypass(void){
    committed=0;
    for(int i=0;i<count;i++)state[i].active=state[i].verified=0;
}
#define SETTINGS OM_USER "osmod-review.ini"
#define BACKUP OM_USER "osmod-review.bak"
#define TEMP OM_USER "osmod-review.new"
static void preferences(void){
    FILE *f=fopen(SETTINGS,"r");
    if(!f)f=fopen(BACKUP,"r");
    if(!f)return;
    char line[64];
    while(fgets(line,sizeof line,f)){
        line[strcspn(line,"\r\n")]=0;
        char *eq=strchr(line,'=');
        if(!eq||strcmp(eq,"=1"))continue;
        *eq=0;
        int i=locate(line);
        if(om_present(i)==1)state[i].want=1;
    }
    fclose(f);
}
int om_save(void){
    if(!committed)return 0;
    FILE *f=fopen(TEMP,"w");
    if(!f)return 0;
    int ok=1;
    for(int i=0;i<count;i++)if(om_present(i)==1&&
        fprintf(f,"%s=%d\n",om_id(i),om_ready(i))<0)ok=0;
    if(fclose(f)||!ok){remove(TEMP);return 0;}
    f=fopen(SETTINGS,"r");
    int had=f!=NULL;
    if(had){
        fclose(f);
        remove(BACKUP);
        if(rename(SETTINGS,BACKUP)){remove(TEMP);return 0;}
    }
    if(!rename(TEMP,SETTINGS))return 1;
    if(had)rename(BACKUP,SETTINGS);
    remove(TEMP);
    return 0;
}
int om_catalogue(OmNotify cb){
    begin_progress(cb,1);
    committed=0;
    memset(state,0,sizeof state);
    memset(defs,0,sizeof defs);
    memset(overlap,0,sizeof overlap);
    count=0;
    for(unsigned i=0;i<256;i++){
        unsigned x=i;
        for(int j=0;j<8;j++)x=(x>>1)^((x&1)?0xedb88320u:0);
        table[i]=x;
    }
    for(unsigned i=0;i<256;i++){
        unsigned x=table[i];
        for(unsigned j=0;j<3;j++){
            x=table[x&255]^(x>>8);
            slices[j][i]=x;
        }
    }
    approved();
    if(count)directory();
    uint64_t *keys[OM_CAP]={0};
    unsigned sizes[OM_CAP]={0};
    for(int i=0;i<count;i++)progress.count+=!!*state[i].path;
    for(int i=0;i<count;i++){
        if(!*state[i].path)continue;
        progress.number++;
        progress.id=om_id(i);if(!announce(0))break;
        state[i].valid=inspect(i,&keys[i],&sizes[i])?1:-1;
        if(keys[i])for(int j=0;j<i;j++)
            if(keys[j]&&same_asset(keys[i],sizes[i],keys[j],sizes[j]))
                overlap[i][j]=overlap[j][i]=1;
    }
    for(int i=0;i<count;i++)free(keys[i]);
    int ok=!stopped;
    end_progress();
    if(!ok){count=0;return 0;}
    preferences();
    resolve();
    return 1;
}
int om_prepare(OmNotify cb,int *bad){
    committed=0;
    if(bad)*bad=-1;
    begin_progress(cb,0);
    int ok=1;
    for(int i=0;i<count;i++){
        state[i].verified=0;
        if(om_wanted(i)&&!om_on(i)){
            if(bad)*bad=i;
            ok=0;break;
        }
        if(om_on(i)){progress.count++;progress.total+=defs[i].bytes;}
    }
    for(int i=0;ok&&i<count;i++)if(om_on(i)){
        progress.id=om_id(i);
        progress.number++;
        progress.size=defs[i].bytes;
        if(!announce(0)||!inspect(i,NULL,NULL)){
            if(!stopped){
                if(bad)*bad=i;
                state[i].reason="Check failed. Disable or restart.";
            }
            ok=0;break;
        }
        state[i].verified=1;
        progress.prior+=defs[i].bytes;
    }
    end_progress();
    committed=ok;
    return ok;
}
void om_report(FILE *f){
    if(!f)return;
    for(int i=0;i<count;i++)if(om_present(i))
        fprintf(f,"%s %s %s\n",om_id(i),om_ready(i)?"ON":om_on(i)?"SELECTED":"OFF",om_problem(i));
}
#include "mod_tails.inc.h"
