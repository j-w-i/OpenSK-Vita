/* Main-thread reader used only at startup. A catalogue pass only reads
 * indexes. During verification, consume payload bytes once in file order.
 * Header checks share that same window, even across buffer boundaries. */
static OmNotify notify;
static OmProgress progress;
static int stopped;
static int announce(unsigned done) {
    if (!notify) return 1;
    progress.done=done;
    if (!stopped && !notify(&progress)) stopped=1;
    return !stopped;
}
static void begin_progress(OmNotify cb, int listing){
    progress=(OmProgress){.listing=listing};
    notify=cb;
    stopped=0;
}
static void end_progress(void){
    notify=NULL;
    progress=(OmProgress){0};
    stopped=0;
}

enum { SCAN_BLOCK=128*1024 };
typedef struct {
    FILE *file;
    unsigned char *bytes;
    unsigned capacity, consumed, offset, length, crc;
} ScanStream;
static ScanStream stream;

static int stream_begin(FILE *f,unsigned length){
    if(fseek(f,0,SEEK_SET))return 0;
    unsigned cap=length<SCAN_BLOCK?length:SCAN_BLOCK;
    unsigned char *p=malloc(cap);
    if(!p && cap>4096){cap=4096;p=malloc(cap);}
    if(!p)return 0;
    stream=(ScanStream){f,p,cap,0,0,length,~0u};
    return 1;
}
static int stream_fill(void){
    unsigned n=stream.length-stream.consumed;
    if(n>stream.capacity)n=stream.capacity;
    if(!n||fread(stream.bytes,1,n,stream.file)!=n)return 0;
    stream.offset=stream.consumed;
    stream.consumed+=n;
    stream.crc=sum(stream.crc,stream.bytes,n);
    return announce(stream.consumed);
}
static int stream_finish(int ok,unsigned crc){
    while(ok && stream.consumed<stream.length)ok=stream_fill();
    ok=ok && ~stream.crc==crc;
    free(stream.bytes);
    stream=(ScanStream){0};
    return ok;
}
static int asset_bytes(FILE *f,unsigned at,void *dst,unsigned n){
    if(stream.file!=f||at>stream.length||n>stream.length-at)return 0;
    if(at<stream.offset){
        /* Other converters may store keys out of physical order. Restore
           the forward reader without including a byte twice in the CRC. */
        return !fseek(f,(long)at,SEEK_SET)&&fread(dst,1,n,f)==n&&
               !fseek(f,(long)stream.consumed,SEEK_SET);
    }
    unsigned char *out=dst;
    while(n){
        while(at>=stream.consumed)if(!stream_fill())return 0;
        unsigned take=stream.consumed-at;
        if(take>n)take=n;
        memcpy(out,stream.bytes+(at-stream.offset),take);
        out+=take;at+=take;n-=take;
    }
    return 1;
}
