/* Host test: ext2 write acceptance — random ops against a shadow model. */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <mm/kheap.h>
#include <mm/pmm.h>
#include <drivers/block/blk.h>
#include <fs/ext2.h>
#include <fs/vfs.h>

ssize_t write(int fd, const void* buf, size_t count);

#define CHECK(cond) do { if (!(cond)) return __LINE__; } while (0)

static uint8_t g_arena[1024*1024] __attribute__((aligned(16)));
static uint8_t g_pmm_arena[128*1024] __attribute__((aligned(PAGE_SIZE)));
static bool g_pmm_used;
void* pmm_alloc_pages(size_t count) {
    if (g_pmm_used || count * PAGE_SIZE > sizeof(g_pmm_arena)) return NULL;
    g_pmm_used = true; return g_pmm_arena;
}
void pmm_free_pages(void* pages, size_t count) { (void)count; if (pages == g_pmm_arena) g_pmm_used = false; }

static void say(const char* t) { (void)write(2, t, strlen(t)); }
static void say_num(unsigned v) {
    char d[12]; size_t n=sizeof(d); d[--n]='\n';
    do { d[--n]=(char)('0'+v%10); v/=10; } while(v);
    (void)write(2, d+n, sizeof(d)-n);
}
static char* xstrcat(char* d, const char* s) { char* a=d+strlen(d); while(*s)*a++=*s++; *a=0; return d; }

#define IMG_BLOCKS 1024u
#define BLK_SZ 1024u
#define INO_COUNT 64u
#define ITABLE 5u
#define ROOT_BLK 13u
#define IMG_BYTES ((size_t)IMG_BLOCKS * BLK_SZ)
static uint8_t g_img[IMG_BYTES] __attribute__((aligned(16)));
static struct ext2_vol* g_vol;

static void w16(uint8_t* p, uint32_t v) { p[0]=v; p[1]=v>>8; }
static void w32(uint8_t* p, uint32_t v) { w16(p,v); w16(p+2,v>>16); }
static uint32_t r16(const uint8_t* p) { return p[0] | p[1]<<8; }
static uint32_t r32(const uint8_t* p) { return r16(p) | r16(p+2)<<16; }

static void format_image(void) {
    memset(g_img, 0, sizeof(g_img));
    uint8_t* sb = g_img + BLK_SZ;
    w32(sb+0,INO_COUNT); w32(sb+4,IMG_BLOCKS); w32(sb+8,0);
    w32(sb+12,IMG_BLOCKS-14); w32(sb+16,INO_COUNT-10);
    w32(sb+20,1); w32(sb+24,0); w32(sb+28,0); w32(sb+32,8192); w32(sb+36,8192);
    w32(sb+40,INO_COUNT); w16(sb+56,0xEF53); w16(sb+58,1); w16(sb+60,1);
    w32(sb+64,1); w32(sb+68,3600); w32(sb+72,0); w32(sb+76,1); w32(sb+84,11);
    w16(sb+88,128); w16(sb+90,0); w32(sb+96,0x2u);
    uint8_t* gd = g_img + 2*BLK_SZ;
    w32(gd+0,3); w32(gd+4,4); w32(gd+8,ITABLE);
    w16(gd+12,IMG_BLOCKS-14); w16(gd+14,INO_COUNT-10); w16(gd+16,1);
    uint8_t* bmap = g_img + 3*BLK_SZ;
    for (uint32_t b=0; b<=12; b++) bmap[b/8] |= 1u<<(b%8);
    for (uint32_t b=IMG_BLOCKS-1; b<8192; b++) bmap[b/8] |= 1u<<(b%8);
    uint8_t* imap = g_img + 4*BLK_SZ;
    for (uint32_t b=0; b<=9; b++) imap[b/8] |= 1u<<(b%8);
    for (uint32_t b=INO_COUNT; b<8192; b++) imap[b/8] |= 1u<<(b%8);
    uint8_t* root = g_img + ITABLE*BLK_SZ + 128;
    w16(root+0,0040755); w32(root+4,BLK_SZ); w16(root+26,2); w32(root+28,2); w32(root+40,ROOT_BLK);
    uint8_t* dir = g_img + ROOT_BLK*BLK_SZ;
    w32(dir+0,2); w16(dir+4,12); dir[6]=1; dir[7]=2; dir[8]='.';
    w32(dir+12,2); w16(dir+16,BLK_SZ-12); dir[18]=2; dir[19]=2; dir[20]='.'; dir[21]='.';
}

#define MF 32
#define MD 6
#define CMAX 2048
struct mf { char path[96]; uint8_t data[CMAX]; size_t sz; int alive; int is_lnk; char tgt[160]; };
struct md { char path[96]; int alive; };
static struct mf g_files[MF];
static struct md g_dirs[MD];

static uint32_t g_seed = 1;
static uint32_t rnd(void) { g_seed = g_seed*1103515245u+12345u; return (g_seed>>8)&0x7FFFFFFFu; }

static struct mf* mf_new(void) { for (int i=0;i<MF;i++) if(!g_files[i].alive) return &g_files[i]; return NULL; }
static struct mf* mf_find(const char* p) { for (int i=0;i<MF;i++) if(g_files[i].alive && !strcmp(g_files[i].path,p)) return &g_files[i]; return NULL; }
static struct md* md_new(void) { for (int i=0;i<MD;i++) if(!g_dirs[i].alive) return &g_dirs[i]; return NULL; }
static struct md* md_find(const char* p) { for (int i=0;i<MD;i++) if(g_dirs[i].alive && !strcmp(g_dirs[i].path,p)) return &g_dirs[i]; return NULL; }
static int pick_dir(void) {
    int opts[MD+1]; int n=0; opts[n++]=-1;
    for (int i=0;i<MD;i++) if(g_dirs[i].alive) opts[n++]=i;
    return opts[rnd()%n];
}
static void join_path(char* out, size_t cap, int di, const char* name) {
    out[0] = 0;
    if (di >= 0) xstrcat(out, g_dirs[di].path);
    xstrcat(out, "/");
    xstrcat(out, name);
    (void)cap;
}
static const char* names[]={"alfa","bravo","charlie","delta","echo","fox","golf","hotel","india","jul","kilo","lima"};

static int op_create(void) {
    struct mf* m=mf_new(); if(!m) return 0;
    char name[32]; strcpy(name,names[rnd()%12]);
    char path[96]; join_path(path,sizeof(path),pick_dir(),name);
    if(mf_find(path)||md_find(path)) return 0;
    struct ext2_inode ino;
    int r=ext2_create(g_vol,path,&ino);
    if(r==-ENOSPC) return 0;
    CHECK(r==0);
    memset(m,0,sizeof(*m)); strcpy(m->path,path); m->alive=1;
    m->sz=rnd()%1500;
    for(size_t i=0;i<m->sz;i++) m->data[i]=(uint8_t)(rnd()&0xFF);
    if(m->sz){ ssize_t w=ext2_write(g_vol,&ino,0,m->data,m->sz); CHECK(w==(ssize_t)m->sz); }
    return 0;
}

static int op_append(void) {
    struct mf* cand[MF]; int n=0;
    for(int i=0;i<MF;i++) if(g_files[i].alive&&!g_files[i].is_lnk) cand[n++]=&g_files[i];
    if(!n) return 0;
    struct mf* m=cand[rnd()%n];
    struct ext2_inode ino;
    CHECK(ext2_lookup(g_vol,m->path,&ino)==0);
    size_t add=rnd()%600;
    if(m->sz+add>CMAX) add=CMAX-m->sz;
    for(size_t i=0;i<add;i++) m->data[m->sz+i]=(uint8_t)(rnd()&0xFF);
    if(add){ ssize_t w=ext2_write(g_vol,&ino,m->sz,m->data+m->sz,add); CHECK(w==(ssize_t)add); }
    m->sz+=add;
    return 0;
}

static int op_hole(void) {
    struct mf* cand[MF]; int n=0;
    for(int i=0;i<MF;i++) if(g_files[i].alive&&!g_files[i].is_lnk&&g_files[i].sz<1024) cand[n++]=&g_files[i];
    if(!n) return 0;
    struct mf* m=cand[rnd()%n];
    struct ext2_inode ino;
    CHECK(ext2_lookup(g_vol,m->path,&ino)==0);
    uint64_t off=m->sz+(rnd()%512);
    uint8_t chunk[256]; size_t len=rnd()%sizeof(chunk);
    if(off+len>CMAX) return 0;
    for(size_t i=0;i<len;i++) chunk[i]=(uint8_t)(rnd()&0xFF);
    for(uint64_t i=m->sz;i<off;i++) m->data[i]=0;
    memcpy(m->data+off,chunk,len);
    m->sz=(size_t)(off+len);
    if(len){ ssize_t w=ext2_write(g_vol,&ino,off,chunk,len); CHECK(w==(ssize_t)len); }
    return 0;
}

static int op_trunc(void) {
    struct mf* cand[MF]; int n=0;
    for(int i=0;i<MF;i++) if(g_files[i].alive&&!g_files[i].is_lnk) cand[n++]=&g_files[i];
    if(!n) return 0;
    struct mf* m=cand[rnd()%n];
    struct ext2_inode ino;
    CHECK(ext2_lookup(g_vol,m->path,&ino)==0);
    size_t ns=rnd()%(CMAX/2);
    CHECK(ext2_truncate(g_vol,&ino,ns)==0);
    if(ns>m->sz) memset(m->data+m->sz,0,ns-m->sz);
    m->sz=ns;
    return 0;
}

static int op_mkdir(void) {
    struct md* d=md_new(); if(!d) return 0;
    char name[32]; strcpy(name,names[rnd()%12]); xstrcat(name,".d");
    char path[96]; join_path(path,sizeof(path),pick_dir(),name);
    if(md_find(path)||mf_find(path)) return 0;
    int r=ext2_mkdir(g_vol,path);
    if(r==-ENOSPC) return 0;
    CHECK(r==0);
    memset(d,0,sizeof(*d)); strcpy(d->path,path); d->alive=1;
    return 0;
}

static int op_rmdir(void) {
    struct md* cand[MD]; int n=0;
    for(int i=0;i<MD;i++) if(g_dirs[i].alive) {
        size_t len=strlen(g_dirs[i].path);
        bool empty=true;
        for(int j=0;j<MF;j++) if(g_files[j].alive&&!strncmp(g_files[j].path,g_dirs[i].path,len)&&g_files[j].path[len]=='/') { empty=false; break; }
        for(int j=0;j<MD;j++) if(j!=i&&g_dirs[j].alive&&!strncmp(g_dirs[j].path,g_dirs[i].path,len)&&g_dirs[j].path[len]=='/') { empty=false; break; }
        if(empty) cand[n++]=&g_dirs[i];
    }
    if(!n) return 0;
    struct md* d=cand[rnd()%n];
    CHECK(ext2_rmdir(g_vol,d->path)==0);
    d->alive=0;
    return 0;
}

static int op_unlink(void) {
    struct mf* cand[MF]; int n=0;
    for(int i=0;i<MF;i++) if(g_files[i].alive) cand[n++]=&g_files[i];
    if(!n) return 0;
    struct mf* m=cand[rnd()%n];
    CHECK(ext2_unlink(g_vol,m->path)==0);
    m->alive=0;
    return 0;
}

static int op_symlink(void) {
    struct mf* m=mf_new(); if(!m) return 0;
    char name[32]; strcpy(name,names[rnd()%12]); xstrcat(name,".lnk");
    char path[96]; join_path(path,sizeof(path),pick_dir(),name);
    if(mf_find(path)||md_find(path)) return 0;
    static const char st[]="um-alvo";
    static char lt[128]; if(!lt[0]) memset(lt,'L',127);
    const char* t=(rnd()&1)?st:lt;
    int r=ext2_symlink(g_vol,path,t);
    if(r==-ENOSPC) return 0;
    CHECK(r==0);
    memset(m,0,sizeof(*m)); strcpy(m->path,path); strcpy(m->tgt,t); m->alive=1; m->is_lnk=1;
    return 0;
}

static int op_rename(void) {
    struct mf* cand[MF]; int n=0;
    for(int i=0;i<MF;i++) if(g_files[i].alive) cand[n++]=&g_files[i];
    if(!n) return 0;
    struct mf* m=cand[rnd()%n];
    char name[32]; strcpy(name,names[rnd()%12]); xstrcat(name,".mv");
    char path[96]; join_path(path,sizeof(path),pick_dir(),name);
    if(!strcmp(path,m->path)) return 0;
    struct mf* v=mf_find(path);
    int r=ext2_rename(g_vol,m->path,path);
    if(r==-ENOSPC) return 0;
    CHECK(r==0);
    if(v) v->alive=0;
    strcpy(m->path,path);
    return 0;
}

static int verify_all(void) {
    static uint8_t scratch[CMAX];
    for(int i=0;i<MF;i++) {
        struct mf* m=&g_files[i];
        if(!m->alive) continue;
        if(m->is_lnk) {
            char buf[192];
            int len=ext2_readlink(g_vol,m->path,buf,sizeof(buf));
            CHECK(len==(int)strlen(m->tgt));
            CHECK(!strcmp(buf,m->tgt));
            continue;
        }
        struct ext2_inode ino;
        CHECK(ext2_lookup(g_vol,m->path,&ino)==0);
        CHECK(ino.size==m->sz);
        if(m->sz) {
            ssize_t got=ext2_read(g_vol,&ino,0,scratch,m->sz);
            CHECK(got==(ssize_t)m->sz);
            CHECK(!memcmp(scratch,m->data,m->sz));
        }
    }
    for(int i=0;i<MD;i++) {
        if(!g_dirs[i].alive) continue;
        struct ext2_inode ino;
        CHECK(ext2_lookup(g_vol,g_dirs[i].path,&ino)==0);
        CHECK((ino.mode&0xF000u)==0x4000u);
    }
    return 0;
}

static int verify_counters(void) {
    (void)blk_sync_all();
    const uint8_t* bmap=g_img+3*BLK_SZ;
    const uint8_t* imap=g_img+4*BLK_SZ;
    uint32_t fb=0;
    for(uint32_t b=1;b<IMG_BLOCKS;b++) if(!(bmap[(b-1)/8]&(1u<<((b-1)%8)))) fb++;
    uint32_t fi=0;
    for(uint32_t i=0;i<INO_COUNT;i++) if(!(imap[i/8]&(1u<<(i%8)))) fi++;
    const uint8_t* sb=g_img+BLK_SZ;
    const uint8_t* gd=g_img+2*BLK_SZ;
    CHECK(r32(sb+12)==fb);
    CHECK(r32(sb+16)==fi);
    CHECK(r16(gd+12)==fb);
    CHECK(r16(gd+14)==fi);
    uint32_t dirs=1;
    for(int i=0;i<MD;i++) if(g_dirs[i].alive) dirs++;
    CHECK(r16(gd+16)==dirs);
    return 0;
}

int main(void) {
    kheap_init(g_arena,sizeof(g_arena));
    blk_init();
    typedef int (*fn)(void);
    static const fn ops[]={op_create,op_append,op_hole,op_trunc,op_mkdir,op_rmdir,op_unlink,op_symlink,op_rename};
    for(unsigned round=0;round<6;round++) {
        g_seed=0x9E3779B9u*(round+1)+12345u;
        format_image();
        struct blkdev* dev=ramdisk_create("hdx",g_img,IMG_BYTES,false);
        CHECK(dev!=NULL);
        CHECK(ext2_mount(dev,&g_vol)==0);
        memset(g_files,0,sizeof(g_files));
        memset(g_dirs,0,sizeof(g_dirs));
        for(int i=0;i<300;i++) {
            int line=ops[rnd()%9]();
            if(line){ say("op fail\n"); return 1; }
        }
        int line=verify_all();
        if(line){ say("verify fail\n"); return 1; }
        line=verify_counters();
        if(line){ say("counters fail\n"); return 1; }
        CHECK(ext2_unmount(g_vol)==0);
        CHECK(ext2_mount(dev,&g_vol)==0);
        line=verify_all();
        if(line){ say("remount fail\n"); return 1; }
        CHECK(ext2_unmount(g_vol)==0);
        ramdisk_destroy(dev);
    }
    say("ext2_write_test: ok\n");
    return 0;
}
