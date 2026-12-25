// Guest file, archive streaming, and directory search services.
#include "recomp_internal.h"

static unsigned complete_io_locked(uint64_t ovl, uint32_t count, uint32_t error,
                                   PSCond *woken[PS_WAKE_BATCH_MAX]);
static GuestHandle *pin_file_handle(uint64_t handle, FILE **out_fp, int *out_fd,
                                    PSMutex **out_fl, int *out_writable, int *out_overlapped);
static void unpin_file_handle(GuestHandle *gh, uint64_t ovl, uint32_t io_count,
                              uint32_t io_error, uint64_t new_size);

// File services for the AOT host. Included after the guest handle table.
#ifdef _WIN32
#define ps_mkdir(p) _mkdir(p)
#define ps_rmdir(p) _rmdir(p)
#else
#define ps_mkdir(p) mkdir(p,0700)
#define ps_rmdir(p) rmdir(p)
#endif

static char save_root[768],temp_base[768];
static int writable_directory(const char *root) {
    struct stat st;
    if (ps_mkdir(root) && errno!=EEXIST) return 0;
#ifdef _WIN32
    return !stat(root,&st) && (st.st_mode&S_IFMT)==S_IFDIR;
#else
    // A user-editable Saves directory must not redirect writes via a link.
    return !lstat(root,&st) && S_ISDIR(st.st_mode);
#endif
}
int PSRecompSetStorageRoots(const char *root,const char *work) {
    if (!root || !*root || strlen(root)>=sizeof save_root ||
        !work || !*work || strlen(work)>=sizeof temp_base) return 0;
    char tmp[800];
    snprintf(tmp,sizeof tmp,"%s/Temp",work);
    if (!writable_directory(root) || !writable_directory(work) || !writable_directory(tmp)) return 0;
    strcpy(save_root,root);
    strcpy(temp_base,work);
    return 1;
}
int PSRecompSetSaveRoot(const char *root) {
    return PSRecompSetStorageRoots(root,root);
}

// 0 invalid, 1 read-only game, 2 writable profile or temporary storage.
int ps_resolve_guest_path(const char *guest, char *out, size_t cap) {
    char rel[1024];
    out[0]=0;
    if (!guest || !*guest || strlen(guest)>=sizeof rel-1) return 0;
    if (!strncmp(guest,"\\\\?\\",4)) guest+=4;
    strcpy(rel,guest);
    for (char *q=rel;*q;q++) if (*q=='\\') *q='/';
    char *p=rel;
    if (!strncasecmp(p,"c:/",3)) p+=3;
    while (*p=='/') p++;
    const char prefix[]="Users/Player/AppData/Roaming";
    const char *root=NULL;
    if (!strncasecmp(p,prefix,sizeof prefix-1) && (p[sizeof prefix-1]=='/' || !p[sizeof prefix-1])) {
        p+=sizeof prefix-1;
        root=save_root;
    } else if (!strncasecmp(p,"Temp/",5)) root=temp_base;
    else if (!strncasecmp(p,"Game/",5)) p+=5;
    int writable=root!=NULL;
    if (!writable) root=PSRecompGameDir();
    if (!root || !*root || strlen(root)>=cap) return 0;
    char path[2048];
    size_t n=strlen(root);
    if (n>=sizeof path) return 0;
    strcpy(path,root);
    while (*p) {
        while (*p=='/') p++;
        if (!*p) break;
        char *end=strchr(p,'/');
        if (end) *end=0;
        size_t len=strlen(p);
        if (!strcmp(p,".")) { if (!end) break; p=end+1; continue; }
        if (!len || p[len-1]=='.' || p[len-1]==' ' || strchr(p,':') ||
            n+1+len>=cap || n+1+len>=sizeof path) return 0;
        size_t slash=n;
        path[n++]='/'; memcpy(path+n,p,len+1); n+=len;
#ifndef _WIN32
        if (!writable && !strchr(p,'*') && !strchr(p,'?')) {
            struct stat st_ci;
            if (stat(path,&st_ci)!=0) {
                path[slash]=0;
                DIR *dir=opendir(path);
                path[slash]='/';
                if (dir) {
                    struct dirent *de;
                    while ((de=readdir(dir))) {
                        size_t dlen=strlen(de->d_name);
                        if (dlen==len && strncasecmp(de->d_name,p,len)==0) {
                            memcpy(path+slash+1,de->d_name,dlen+1);
                            n=slash+1+dlen;
                            break;
                        }
                    }
                    closedir(dir);
                }
            }
        }
#endif
        if (writable && !strchr(p,'*') && !strchr(p,'?')) {
#ifdef _WIN32
            DWORD attr=GetFileAttributesA(path);
            if (attr!=INVALID_FILE_ATTRIBUTES && (attr&FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
#else
            struct stat st;
            if (!lstat(path,&st) && S_ISLNK(st.st_mode)) return 0;
#endif
        }
        if (!end) break;
        p=end+1;
    }
    strcpy(out,path);
    return writable?2:1;
}

static unsigned guest_fs_error(void) {
    switch (errno) {
        case ENOENT:return 2;
        case ENOTDIR:return 3;
        case EEXIST:return 183;
        case ENOSPC:return 112;
        case ENOTEMPTY:return 145;
        default:return 5;
    }
}
int64_t ps_seek_guest_file(GuestHandle *gh, int64_t delta, int whence) {
    if (!gh->archive) return file_seek64(gh->fp, delta, whence);
    uint64_t base = whence == SEEK_END ? gh->size : whence == SEEK_CUR ? gh->cursor : 0;
    if (delta < 0 && (0u - (uint64_t)delta) > base) return -1;
    uint64_t pos = base + (uint64_t)delta;
    if (pos > INT64_MAX) return -1;
    gh->cursor = pos;
    return (int64_t)pos;
}

#ifndef _WIN32
static uint32_t read_at_offset(int fd, uint8_t *dst, size_t req, uint64_t off, size_t *got) {
    if (off > INT64_MAX) return 87;
    while (*got < req) {
        size_t left = req - *got;
        ssize_t r = pread(fd, dst + *got, left > INT32_MAX ? INT32_MAX : left, (off_t)(off + *got));
        if (r < 0) {
            if (errno == EINTR) continue;
            return guest_fs_error();
        }
        if (!r) break;
        *got += (size_t)r;
    }
    return 0;
}
#endif

// Scholar streams 64 KiB chunks interspersed with random offsets and small
// header probes. After two contiguous reads, hint the next four chunks to
// the OS, topping up only when one chunk remains. No private asset cache.
unsigned ps_archive_hint(GuestHandle *gh, size_t got, uint64_t *offset) {
    const unsigned chunk = 64u << 10;
    if (!gh->last_end || gh->cursor != gh->last_end) gh->advised_end = 0;
    int sequential = gh->last_end && gh->cursor == gh->last_end;
    gh->cursor += got;
    gh->last_end = gh->cursor;
    if (!sequential || got < chunk || gh->advice_disabled ||
        gh->advised_end > gh->cursor + chunk) return 0;
    *offset = gh->advised_end > gh->cursor ? gh->advised_end : gh->cursor;
    if (*offset >= gh->size) return 0;
    uint64_t left = gh->size - *offset;
    unsigned length = left < 4u*chunk ? (unsigned)left : 4u*chunk;
    gh->advised_end = *offset + length;
    return length;
}

static uint32_t read_archive(GuestHandle *gh, uint8_t *dst, size_t req, size_t *got) {
    if (!req || gh->cursor >= gh->size) return 0;
    if (req > gh->size - gh->cursor) req = (size_t)(gh->size - gh->cursor);
    uint32_t error = 0;
#ifdef _WIN32
    // Keep the host stream at last_end until a noncontiguous read needs it.
    if (gh->cursor != gh->last_end && _fseeki64(gh->fp, (int64_t)gh->cursor, SEEK_SET))
        return guest_fs_error();
    *got = fread(dst, 1, req, gh->fp);
    if (*got != req && ferror(gh->fp)) {
        error = guest_fs_error();
        clearerr(gh->fp);
    }
#else
    // Satisfy small sequential/header reads (< 64 KiB) from a per-archive 64 KiB
    // read-ahead buffer so BDT header/table probes avoid per-read pread() syscalls.
    enum { PS_RA_SIZE = 65536 };
    if (req < PS_RA_SIZE) {
        if (gh->ra_buf && gh->cursor >= gh->ra_off &&
            gh->cursor - gh->ra_off + req <= gh->ra_len) {
            memcpy(dst, gh->ra_buf + (gh->cursor - gh->ra_off), req);
            *got = req;
        } else {
            if (!gh->ra_buf) gh->ra_buf = (uint8_t *)malloc(PS_RA_SIZE);
            if (gh->ra_buf) {
                size_t want = (gh->size - gh->cursor) < PS_RA_SIZE
                    ? (size_t)(gh->size - gh->cursor) : PS_RA_SIZE;
                size_t filled = 0;
                error = read_at_offset(gh->fd, gh->ra_buf, want, gh->cursor, &filled);
                gh->ra_off = gh->cursor;
                gh->ra_len = (uint32_t)filled;
                size_t take = req < filled ? req : filled;
                if (take) memcpy(dst, gh->ra_buf, take);
                *got = take;
            } else {
                error = read_at_offset(gh->fd, dst, req, gh->cursor, got);
            }
        }
    } else {
        error = read_at_offset(gh->fd, dst, req, gh->cursor, got);
    }
#endif
    uint64_t offset = 0;
    unsigned length = ps_archive_hint(gh, *got, &offset);
#if defined(__APPLE__) && defined(F_RDADVISE)
    if (length && !error) {
        struct radvisory advice = { .ra_offset = (off_t)offset, .ra_count = (int)length };
        if (!fcntl(gh->fd, F_RDADVISE, &advice))
            atomic_fetch_add_explicit(&g_perf_archive_hints, 1u, memory_order_relaxed);
        else if (errno != EINTR) gh->advice_disabled = 1;
    }
#else
    (void)length;
#endif
    return error;
}

static int writable_path(uint64_t va,char out[1024]) {
    char wide[1024];
    w16_to_utf8(va,wide,sizeof wide);
    return ps_resolve_guest_path(wide,out,1024)==2 && strcmp(out,save_root) &&
        !strchr(out,'*') && !strchr(out,'?');
}
static void open_guest_file(CPU *c,const char *name) {
    char path[1024];
    int kind=ps_resolve_guest_path(name,path,sizeof path);
    uint32_t disp=(uint32_t)arg5(c);
    int write=(c->rdx & 0x50000006u)!=0;
    c->rax=~0ULL;
    if (!kind || (kind!=2 && (write || disp!=3))) { *cur_last_error(c)=5; return; }
    if (disp<1 || disp>5 || (disp==5 && !write)) { *cur_last_error(c)=87; return; }
    // Scholar opens each profile directory with FILE_FLAG_BACKUP_SEMANTICS
    // to check its attributes. Never expose a directory as a byte stream.
    struct stat attr;
    int have_attr = disp==3 && stat(path,&attr)==0;
    if (have_attr && (attr.st_mode&S_IFMT)==S_IFDIR) {
        if (write || !(arg6(c)&0x02000000u)) { *cur_last_error(c)=5; return; }
        ps_mutex_lock(&g_sync_lock);
        c->rax=ps_alloc_handle_locked(H_DIRECTORY);
        ps_mutex_unlock(&g_sync_lock);
        *cur_last_error(c)=c->rax==~0ULL ? 4 : 0;
        return;
    }
    const char *suffix = strrchr(path,'.');
    int want_archive = kind==1 && !write && suffix && !strncasecmp(suffix,".bdt",5);
    FILE *fp=NULL;
    int fd=-1;
    int existed=0;
#ifndef _WIN32
    if (want_archive && disp==3) {
        fd = open(path, O_RDONLY);
        if (fd < 0) { *cur_last_error(c)=guest_fs_error(); return; }
        existed = 1;
    } else
#endif
    {
        if (disp!=1 && disp!=2) {
            fp=fopen(path,write?"rb+":"rb");
            existed=fp!=NULL;
        }
        if (disp==1 || (disp==4 && !fp && errno==ENOENT)) {
            fp=fopen(path,"wb+x");
        } else if (disp==2 || (disp==5 && fp)) {
            if (fp) fclose(fp);
            struct stat st;
            existed=stat(path,&st)==0;
            fp=fopen(path,"wb+");
        }
        if (!fp) { *cur_last_error(c)=disp==1 && errno==EEXIST?80:guest_fs_error(); return; }
#ifndef _WIN32
        fd = fileno(fp);
#endif
    }
    PSMutex *fl=(PSMutex *)calloc(1,sizeof(PSMutex));
    if (!fl) {
        if (fp) fclose(fp);
#ifndef _WIN32
        else if (fd >= 0) close(fd);
#endif
        *cur_last_error(c)=8;
        return;
    }
    ps_mutex_init(fl);
    uint64_t fsize = 0;
    int is_archive = want_archive;
#ifndef _WIN32
    if (fd < 0) is_archive = 0;
    if (kind==1 && have_attr && S_ISREG(attr.st_mode) && attr.st_size>=0) {
        fsize = (uint64_t)attr.st_size;
    } else if (!fp && fd >= 0) {
        struct stat st;
        fsize = (fstat(fd, &st) == 0 && st.st_size >= 0) ? (uint64_t)st.st_size : 0;
    } else
#endif
    {
        // The Windows CRT stat used above can truncate multi-GiB file sizes.
        int64_t end=file_seek64(fp,0,SEEK_END);
        fsize=end>=0?(uint64_t)end:0;
        file_seek64(fp,0,SEEK_SET);
    }
    ps_mutex_lock(&g_sync_lock);
    uint64_t h=ps_alloc_handle_locked(H_FILE);
    GuestHandle *gh=ps_get_handle_locked(h);
    if (!gh) {
        ps_mutex_unlock(&g_sync_lock);
        ps_mutex_destroy(fl);
        free(fl);
        if (fp) fclose(fp);
#ifndef _WIN32
        else if (fd >= 0) close(fd);
#endif
        *cur_last_error(c)=4;
        return;
    }
    gh->writable=write;
    gh->overlapped=(arg6(c) & 0x40000000u)!=0; // FILE_FLAG_OVERLAPPED
    gh->fp=fp;
    gh->fd=fd;
    gh->file_lock=fl;
    snprintf(gh->path,sizeof gh->path,"%s",path);
    gh->archive=is_archive;
    gh->size=fsize;
    ps_mutex_unlock(&g_sync_lock);
    *cur_last_error(c)=existed && (disp==2 || disp==4)?183:0;
    c->rax=h;
}
void I_kernel32_dll_CreateFileW(CPU *c) {
    char name[1024];
    w16_to_utf8(c->rcx,name,sizeof name);
    open_guest_file(c,name);
}
void I_kernel32_dll_CreateFileA(CPU *c) { open_guest_file(c,(const char *)(uintptr_t)c->rcx); }

static void directory_op(CPU *c,int op) {
    char path[1024];
    c->rax=0;
    if (!writable_path(c->rcx,path)) { *cur_last_error(c)=5; return; }
    int rc=op==0?ps_mkdir(path):op==1?ps_rmdir(path):remove(path);
    if (rc) *cur_last_error(c)=guest_fs_error();
    else c->rax=1;
}
void I_kernel32_dll_CreateDirectoryW(CPU *c) { directory_op(c,0); }
void I_kernel32_dll_RemoveDirectoryW(CPU *c) { directory_op(c,1); }
void I_kernel32_dll_DeleteFileW(CPU *c) { directory_op(c,2); }
void I_kernel32_dll_SetFileAttributesW(CPU *c) {
    char path[1024];
    c->rax=0;
    if (!writable_path(c->rcx,path)) { *cur_last_error(c)=5; return; }
#ifdef _WIN32
    c->rax=SetFileAttributesA(path,(DWORD)c->rdx);
    if (!c->rax) *cur_last_error(c)=GetLastError();
#else
    struct stat st;
    if (lstat(path,&st)) { *cur_last_error(c)=guest_fs_error(); return; }
    if (!S_ISREG(st.st_mode) || (c->rdx & ~(uint64_t)0xa1)) { *cur_last_error(c)=87; return; }
    if (chmod(path,c->rdx&1?0400:0600)) *cur_last_error(c)=guest_fs_error();
    else c->rax=1;
#endif
}
void I_kernel32_dll_MoveFileW(CPU *c) {
    char from[1024],to[1024];
    c->rax=0;
    if (!writable_path(c->rcx,from) || !writable_path(c->rdx,to)) { *cur_last_error(c)=5; return; }
#ifdef _WIN32
    c->rax=MoveFileA(from,to)!=0;
    if (!c->rax) *cur_last_error(c)=GetLastError();
#else
    if (renamex_np(from,to,RENAME_EXCL)) *cur_last_error(c)=guest_fs_error();
    else c->rax=1;
#endif
}
void I_kernel32_dll_SetEndOfFile(CPU *c) {
    c->rax=0;
    FILE *fp=NULL;
    PSMutex *fl=NULL;
    int writable=0;
    GuestHandle *h=pin_file_handle(c->rcx,&fp,NULL,&fl,&writable,NULL);
    if (h) {
        uint64_t new_sz=0;
        if (writable) {
            if (fl) ps_mutex_lock(fl);
            if (!fflush(fp)) {
                int64_t len=file_seek64(fp,0,SEEK_CUR);
#ifdef _WIN32
                if (len>=0 && !_chsize_s(_fileno(fp),len)) {
#else
                if (len>=0 && !ftruncate(fileno(fp),len)) {
#endif
                    new_sz=(uint64_t)len;
                    c->rax=1;
                }
            }
            if (fl) ps_mutex_unlock(fl);
        }
        ps_mutex_lock(&g_sync_lock);
        if (c->rax) h->size=new_sz;
        ps_mutex_unlock(&g_sync_lock);
        unpin_file_handle(h,0,0,0,0);
    }
    if (!c->rax) *cur_last_error(c)=5;
}

typedef struct {
#ifdef _WIN32
    HANDLE dir;
#else
    DIR *dir;
    char path[1024],mask[260];
#endif
} PSFileSearch;

void ps_search_close(void *fp_in) {
    PSFileSearch *f = (PSFileSearch *)fp_in;
#ifdef _WIN32
    if (f->dir!=INVALID_HANDLE_VALUE) FindClose(f->dir);
#else
    if (f->dir) closedir(f->dir);
#endif
    free(f);
}
#ifndef _WIN32
static int file_match(const char *p,const char *name) {
    const char *star=NULL,*resume=NULL;
    if (!strcmp(p,"*.*")) return 1;
    while (*name) {
        if (*p=='*') { star=++p; resume=name; }
        else if (*p=='?' || tolower((unsigned char)*p)==tolower((unsigned char)*name)) { p++;name++; }
        else if (star) { p=star; name=++resume; }
        else return 0;
    }
    while (*p=='*') p++;
    return !*p;
}
#endif
static int search_read(PSFileSearch *f,const char *first,uint64_t data) {
#ifdef _WIN32
    WIN32_FIND_DATAW entry;
    if (first) {
        WCHAR path[1024];
        if (!MultiByteToWideChar(CP_UTF8,0,first,-1,path,1024)) return 0;
        f->dir=FindFirstFileW(path,&entry);
        if (f->dir==INVALID_HANDLE_VALUE) return 0;
    } else if (!FindNextFileW(f->dir,&entry)) return 0;
    memcpy((void *)(uintptr_t)data,&entry,sizeof entry);
    return 1;
#else
    if (first) {
        strcpy(f->path,first);
        char *mask=strrchr(f->path,'/');
        if (!mask || strlen(mask+1)>=sizeof f->mask) return 0;
        *mask++=0;
        strcpy(f->mask,mask);
        f->dir=opendir(f->path);
        if (!f->dir) return 0;
    }
    struct dirent *entry;
    while ((entry=readdir(f->dir))) {
        if (!file_match(f->mask,entry->d_name)) continue;
        struct stat st;
        if (fstatat(dirfd(f->dir),entry->d_name,&st,AT_SYMLINK_NOFOLLOW) || S_ISLNK(st.st_mode)) continue;
        memset((void *)(uintptr_t)data,0,592);
        wr32(data,S_ISDIR(st.st_mode)?16:128);
        wr64(data+4,((uint64_t)st.st_birthtime+11644473600ULL)*10000000ULL);
        wr64(data+12,((uint64_t)st.st_atime+11644473600ULL)*10000000ULL);
        wr64(data+20,((uint64_t)st.st_mtime+11644473600ULL)*10000000ULL);
        wr32(data+28,(uint32_t)((uint64_t)st.st_size>>32));
        wr32(data+32,(uint32_t)st.st_size);
        utf8_to_w16(entry->d_name,data+44,260);
        return 1;
    }
    return 0;
#endif
}
void I_kernel32_dll_FindFirstFileW(CPU *c) {
    char name[1024],path[1024];
    w16_to_utf8(c->rcx,name,sizeof name);
    c->rax=~0ULL;
    if (!c->rdx || !ps_resolve_guest_path(name,path,sizeof path)) { *cur_last_error(c)=3; return; }
    PSFileSearch *f=calloc(1,sizeof *f);
    if (!f) { *cur_last_error(c)=8; return; }
#ifdef _WIN32
    f->dir=INVALID_HANDLE_VALUE;
#endif
    if (!search_read(f,path,c->rdx)) { ps_search_close(f); *cur_last_error(c)=2; return; }
    ps_mutex_lock(&g_sync_lock);
    c->rax=ps_alloc_handle_locked(H_FIND);
    GuestHandle *gh=ps_get_handle_locked(c->rax);
    if (gh) gh->find=f;
    else { ps_search_close(f); *cur_last_error(c)=4; }
    ps_mutex_unlock(&g_sync_lock);
}
void I_kernel32_dll_FindNextFileW(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *h=ps_get_handle_locked(c->rcx);
    if (h && h->kind==H_FIND && c->rdx) {
        c->rax=search_read(h->find,NULL,c->rdx);
        if (!c->rax) *cur_last_error(c)=18;
    } else { c->rax=0; *cur_last_error(c)=6; }
    ps_mutex_unlock(&g_sync_lock);
}
void I_kernel32_dll_FindClose(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *h=ps_get_handle_locked(c->rcx);
    if (h && h->kind==H_FIND) {
        ps_search_close(h->find);
        memset(h,0,sizeof *h);
        c->rax=1;
    } else { c->rax=0; *cur_last_error(c)=6; }
    ps_mutex_unlock(&g_sync_lock);
}

void ps_destroy_file_resources(FILE *fp, int fd, PSMutex *fl, uint8_t *ra_buf) {
    if (fp) fclose(fp);
#ifndef _WIN32
    else if (fd >= 0) close(fd);
#else
    (void)fd;
#endif
    free(ra_buf);
    if (fl) {
        ps_mutex_destroy(fl);
        free(fl);
    }
}

static GuestHandle *pin_file_handle(uint64_t handle, FILE **out_fp, int *out_fd,
                                    PSMutex **out_fl, int *out_writable, int *out_overlapped) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(handle);
    if (!gh || gh->kind != H_FILE || (!gh->fp && gh->fd < 0) || gh->close_pending) {
        ps_mutex_unlock(&g_sync_lock);
        return NULL;
    }
    gh->io_active++;
    if (out_fp) *out_fp = gh->fp;
    if (out_fd) *out_fd = gh->fd;
    if (out_fl) *out_fl = gh->file_lock;
    if (out_writable) *out_writable = gh->writable;
    if (out_overlapped) *out_overlapped = gh->overlapped;
    ps_mutex_unlock(&g_sync_lock);
    return gh;
}

static void unpin_file_handle(GuestHandle *gh, uint64_t ovl, uint32_t io_count,
                              uint32_t io_error, uint64_t new_size) {
    FILE *fp_close = NULL;
    int fd_close = -1;
    PSMutex *fl_close = NULL;
    uint8_t *ra_close = NULL;
    PSCond *woken[PS_WAKE_BATCH_MAX];
    unsigned nwoken = 0;
    ps_mutex_lock(&g_sync_lock);
    if (new_size > gh->size) gh->size = new_size;
    if (ovl) nwoken = complete_io_locked(ovl, io_count, io_error, woken);
    if (gh->io_active > 0) gh->io_active--;
    if (gh->close_pending && gh->io_active == 0) {
        fp_close = gh->fp;
        fd_close = gh->fd;
        fl_close = gh->file_lock;
        ra_close = gh->ra_buf;
        gh->fp = NULL;
        gh->file_lock = NULL;
        gh->ra_buf = NULL;
        gh->ra_len = 0;
        gh->fd = -1;
        gh->close_pending = 0;
        gh->kind = H_FREE;
    }
    ps_mutex_unlock(&g_sync_lock);
    ps_signal_collected(woken, nwoken);
    ps_destroy_file_resources(fp_close, fd_close, fl_close, ra_close);
}


// All file transfers finish inline. Publish the completion before waking a waiter.
static unsigned complete_io_locked(uint64_t ovl, uint32_t count, uint32_t error,
                                   PSCond *woken[PS_WAKE_BATCH_MAX]) {
    wr64(ovl + 8, count);
    wr64(ovl, error ? 0xc0000001u : 0u);
    uint64_t handle = rd64(ovl + 24) & ~1ULL;
    GuestHandle *ev = ps_get_handle_locked(handle);
    if (ev && ev->kind == H_EVENT) {
        ev->signaled = 1;
        return ps_notify_handle_collect_locked(handle, woken);
    }
    return 0;
}

static uint64_t record_io(CPU *c, uint64_t start) {
    uint64_t elapsed = host_monotonic_ns() - start;
    atomic_fetch_add_explicit(&g_perf_io_ns, elapsed, memory_order_relaxed);
    if (cur_tid(c) == atomic_load_explicit(&g_perf_focus_tid, memory_order_relaxed))
        atomic_fetch_add_explicit(&g_perf_main_io_ns, elapsed, memory_order_relaxed);
    return elapsed;
}

void I_kernel32_dll_ReadFile(CPU *c) {
    uint64_t io_t0 = host_monotonic_ns();
    FILE *fp = NULL;
    int fd = -1, writable = 0;
    PSMutex *fl = NULL;
    GuestHandle *gh = pin_file_handle(c->rcx, &fp, &fd, &fl, &writable, NULL);
    if (!gh) { c->rax = 0; return; }

    uint64_t ovl = arg5(c);
    size_t req = (uint32_t)c->r8;
    uint8_t *dst = (uint8_t *)(uintptr_t)c->rdx;
    size_t got = 0;
    uint32_t error = 0;
    int archive = gh->archive;

    if (!dst && req) error = 87;
    else if (archive && !ovl) {
        ps_mutex_lock(fl);
        error = read_archive(gh, dst, req, &got);
        ps_mutex_unlock(fl);
    }
#ifndef _WIN32
    else if (ovl && !writable && fd >= 0) {
        // Lock-free kernel pread(): allows parallel streaming reads across all
        // worker threads without ever blocking g_sync_lock (events/waits).
        error = read_at_offset(fd, dst, req, rd64(ovl + 16), &got);
    }
#endif
    else if (req) {
        if (fl) ps_mutex_lock(fl);
        int64_t saved_pos = -1;
        if (ovl) {
            saved_pos = file_seek64(fp, 0, SEEK_CUR);
            uint64_t off = (uint64_t)rd32(ovl + 16) | ((uint64_t)rd32(ovl + 20) << 32);
            file_seek64(fp, (int64_t)off, SEEK_SET);
        }
        got = fread(dst, 1, req, fp);
        if (ovl && saved_pos >= 0) file_seek64(fp, saved_pos, SEEK_SET);
        if (fl) ps_mutex_unlock(fl);
    }

#ifdef _WIN32
    static _Atomic uint64_t total_reads = 0, total_bytes = 0;
    uint64_t rnum = atomic_fetch_add(&total_reads, 1) + 1;
    uint64_t btot = atomic_fetch_add(&total_bytes, got) + got;
    if ((rnum % 250) == 0) {
        PSRecompLog("[recomp/io] %llu reads, %.1f MB total (last=%s)\n",
                    (unsigned long long)rnum, (double)btot / (1024.0 * 1024.0), gh->path);
    }
#endif
    if (c->r9) wr32(c->r9, (uint32_t)got);
    unpin_file_handle(gh, ovl, (uint32_t)got, error, 0);
    uint64_t elapsed = record_io(c, io_t0);
    atomic_fetch_add_explicit(&g_perf_io_reads, 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_perf_read_bytes, got, memory_order_relaxed);
    if (archive) {
        atomic_fetch_add_explicit(&g_perf_archive_bytes, got, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_perf_archive_ns, elapsed, memory_order_relaxed);
    }
    c->rax = !error;
    if (error) *cur_last_error(c) = error;
}

void I_kernel32_dll_WriteFile(CPU *c) {
    uint64_t io_t0 = host_monotonic_ns();
    uint32_t length = (uint32_t)c->r8;
    if (c->rcx == 0x11 || c->rcx == 0x12) {
        size_t put = fwrite((const void *)(uintptr_t)c->rdx, 1, length, stderr);
        if (c->r9) wr32(c->r9, (uint32_t)put);
        c->rax = put == length;
        return;
    }
    uint64_t ovl = arg5(c);
    FILE *fp = NULL;
    PSMutex *fl = NULL;
    int writable = 0, overlapped = 0;
    GuestHandle *gh = pin_file_handle(c->rcx, &fp, NULL, &fl, &writable, &overlapped);
    if (!gh) {
        if (c->r9) wr32(c->r9, 0);
        *cur_last_error(c) = 6;
        c->rax = 0;
        return;
    }

    uint32_t error = 0, put = 0;
    uint64_t new_size = 0;
    int64_t saved = -1;
    if (!writable) error = 5;
    else if ((!c->rdx && length) || (overlapped && !ovl)) error = 87;
    else {
        if (fl) ps_mutex_lock(fl);
        if (ovl) {
            uint64_t offset = rd64(ovl + 16);
            if (overlapped) {
                saved = file_seek64(fp, 0, SEEK_CUR);
                if (saved < 0) error = guest_fs_error();
            }
            if (!error && offset != UINT64_MAX && offset > INT64_MAX) error = 87;
            if (!error && (offset == UINT64_MAX ? file_seek64(fp, 0, SEEK_END)
                           : file_seek64(fp, (int64_t)offset, SEEK_SET)) < 0)
                error = guest_fs_error();
        }
        if (!error && length) {
            put = (uint32_t)fwrite((const void *)(uintptr_t)c->rdx, 1, length, fp);
            if (put != length) error = guest_fs_error();
            int64_t end = file_seek64(fp, 0, SEEK_CUR);
            if (end < 0 && !error) error = guest_fs_error();
            if (end > 0) new_size = (uint64_t)end;
        }
        if (saved >= 0 && file_seek64(fp, saved, SEEK_SET) < 0 && !error)
            error = guest_fs_error();
        if (fl) ps_mutex_unlock(fl);
    }
    if (c->r9) wr32(c->r9, put);
    unpin_file_handle(gh, (ovl && writable) ? ovl : 0, put, error, new_size);
    record_io(c, io_t0);
    atomic_fetch_add_explicit(&g_perf_io_writes, 1u, memory_order_relaxed);
    c->rax = !error;
    if (error) *cur_last_error(c) = error;
}

void I_kernel32_dll_FlushFileBuffers(CPU *c) {
    uint64_t io_t0 = host_monotonic_ns();
    FILE *fp = NULL;
    PSMutex *fl = NULL;
    GuestHandle *gh = pin_file_handle(c->rcx, &fp, NULL, &fl, NULL, NULL);
    if (!gh) { c->rax = 0; return; }
    if (fl) ps_mutex_lock(fl);
    int ok = fp ? (fflush(fp) == 0) : 1;
    if (fl) ps_mutex_unlock(fl);
    unpin_file_handle(gh, 0, 0, 0, 0);
    record_io(c, io_t0);
    atomic_fetch_add_explicit(&g_perf_io_writes, 1u, memory_order_relaxed);
    c->rax = ok;
}

void I_kernel32_dll_SetFilePointer(CPU *c) {
    FILE *fp = NULL;
    PSMutex *fl = NULL;
    GuestHandle *gh = pin_file_handle(c->rcx, &fp, NULL, &fl, NULL, NULL);
    if (!gh) { c->rax = 0xffffffffULL; return; }
    int32_t lo = (int32_t)c->rdx;
    int64_t dist = lo;
    if (c->r8) {
        int32_t hi = (int32_t)rd32(c->r8);
        dist = (int64_t)(((uint64_t)(uint32_t)hi << 32) | (uint32_t)lo);
    }
    int whence = (c->r9 == 1) ? SEEK_CUR : (c->r9 == 2 ? SEEK_END : SEEK_SET);
    if (fl) ps_mutex_lock(fl);
    int64_t pos = ps_seek_guest_file(gh, dist, whence);
    if (fl) ps_mutex_unlock(fl);
    unpin_file_handle(gh, 0, 0, 0, 0);
    if (pos < 0) { c->rax = 0xffffffffULL; return; }
    if (c->r8) wr32(c->r8, (uint32_t)((uint64_t)pos >> 32));
    c->rax = (uint32_t)pos;
}

void I_kernel32_dll_SetFilePointerEx(CPU *c) {
    FILE *fp = NULL;
    PSMutex *fl = NULL;
    GuestHandle *gh = pin_file_handle(c->rcx, &fp, NULL, &fl, NULL, NULL);
    if (!gh) { c->rax = 0; return; }
    int64_t dist = (int64_t)c->rdx;
    int whence = (c->r9 == 1) ? SEEK_CUR : (c->r9 == 2 ? SEEK_END : SEEK_SET);
    if (fl) ps_mutex_lock(fl);
    int64_t pos = ps_seek_guest_file(gh, dist, whence);
    if (fl) ps_mutex_unlock(fl);
    unpin_file_handle(gh, 0, 0, 0, 0);
    if (pos < 0) { c->rax = 0; return; }
    if (c->r8) wr64(c->r8, (uint64_t)pos);
    c->rax = 1;
}

void I_kernel32_dll_GetFileAttributesW(CPU *c) {
    char wpath[1024], hpath[1024];
    w16_to_utf8(c->rcx, wpath, sizeof wpath);
    ps_resolve_guest_path(wpath, hpath, sizeof hpath);
    struct stat st;
    if (stat(hpath, &st) != 0) { *cur_last_error(c) = 2; c->rax = 0xffffffffULL; return; }
    c->rax = (st.st_mode & S_IFDIR) ? 0x10 : 0x80;
    if (!(st.st_mode&0200)) c->rax=1;
}

void I_kernel32_dll_GetFileAttributesExW(CPU *c) {
    char wpath[1024], hpath[1024];
    w16_to_utf8(c->rcx, wpath, sizeof wpath);
    ps_resolve_guest_path(wpath, hpath, sizeof hpath);
    struct stat st;
    if (stat(hpath, &st) != 0 || !c->r8) { *cur_last_error(c) = 2; c->rax = 0; return; }
    memset((void *)(uintptr_t)c->r8, 0, 36);
    wr32(c->r8,(st.st_mode&S_IFDIR)?16:((st.st_mode&0200)?128:1));
    wr64(c->r8+4,FILETIME_EPOCH+(uint64_t)st.st_ctime*10000000ULL);
    wr64(c->r8+12,FILETIME_EPOCH+(uint64_t)st.st_atime*10000000ULL);
    wr64(c->r8+20,FILETIME_EPOCH+(uint64_t)st.st_mtime*10000000ULL);
    wr32(c->r8 + 28, (uint32_t)((uint64_t)st.st_size >> 32));
    wr32(c->r8 + 32, (uint32_t)st.st_size);
    c->rax = 1;
}

void I_kernel32_dll_GetFileInformationByHandle(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *gh = ps_get_handle_locked(c->rcx);
    if (!gh || (gh->kind != H_FILE && gh->kind != H_DIRECTORY) || !c->rdx) {
        ps_mutex_unlock(&g_sync_lock);
        *cur_last_error(c) = c->rdx ? 6 : 87;
        c->rax = 0;
        return;
    }
    memset((void *)(uintptr_t)c->rdx, 0, 52);
    wr32(c->rdx, gh->kind == H_DIRECTORY ? 0x10 : 0x80);
    wr32(c->rdx + 32, (uint32_t)(gh->size >> 32));
    wr32(c->rdx + 36, (uint32_t)gh->size);
    wr32(c->rdx + 40, 1);
    ps_mutex_unlock(&g_sync_lock);
    c->rax = 1;
}

void I_kernel32_dll_GetFullPathNameW(CPU *c) {
    char wpath[1024];
    w16_to_utf8(c->rcx, wpath, sizeof wpath);
    c->rax = utf8_to_w16(wpath, c->r8, (size_t)c->rdx);
}
void I_kernel32_dll_GetTempPathW(CPU *c) { c->rax = utf8_to_w16("C:\\Temp\\", c->rdx, (size_t)c->rcx); }
void I_kernel32_dll_GetTempFileNameW(CPU *c) {
    static uint32_t next_id;
    uint16_t name[260];
    uint32_t unique = (uint32_t)c->r8;
    size_t n = 0;
    c->rax = 0;
    if (!c->rcx || !c->rdx || !c->r9) { *cur_last_error(c)=87; return; }
    while (n < 247 && (name[n] = rd16(c->rcx + n*2))) ++n;
    if (!n || n >= 247) { *cur_last_error(c)=n ? 206 : 3; return; }
    if (name[n-1] != '\\' && name[n-1] != '/') name[n++] = '\\';
    for (unsigned i=0; i<3; ++i) {
        uint16_t ch = rd16(c->rdx + i*2);
        if (!ch) break;
        if (ch=='/' || ch=='\\' || ch==':') { *cur_last_error(c)=123; return; }
        name[n++] = ch;
    }
    // A caller-supplied ID only formats a name. Otherwise reserve it exclusively.
    for (unsigned tries=0; tries<65535; ++tries) {
        uint32_t id = unique;
        if (!id) {
            ps_mutex_lock(&g_sync_lock);
            next_id = next_id % 65535 + 1;
            id = next_id;
            ps_mutex_unlock(&g_sync_lock);
        }
        char suffix[9], path[1024];
        snprintf(suffix,sizeof suffix,"%04X.tmp",id & 0xffffu);
        for (size_t j=0; j<sizeof suffix; ++j) name[n+j]=(uint16_t)suffix[j];
        if (!writable_path((uintptr_t)name,path)) { *cur_last_error(c)=5; return; }
        if (!unique) {
            FILE *fp=fopen(path,"wbx");
            if (!fp) {
                if (errno==EEXIST) continue;
                *cur_last_error(c)=guest_fs_error();
                return;
            }
            if (fclose(fp)) { *cur_last_error(c)=guest_fs_error(); return; }
        }
        memcpy((void *)(uintptr_t)c->r9,name,(n+sizeof suffix)*sizeof *name);
        c->rax=id;
        return;
    }
    *cur_last_error(c)=80;
}
void I_kernel32_dll_GetDriveTypeW(CPU *c) { (void)c; c->rax = 3; } // DRIVE_FIXED
static int guest_disk_space(uint64_t *available,uint64_t *total,uint64_t *free_bytes) {
#ifdef _WIN32
    ULARGE_INTEGER a,t,f;
    if (!GetDiskFreeSpaceExA(save_root,&a,&t,&f)) return 0;
    *available=a.QuadPart; *total=t.QuadPart; *free_bytes=f.QuadPart;
#else
    struct statvfs v;
    if (statvfs(save_root,&v)) return 0;
    uint64_t unit=v.f_frsize?v.f_frsize:v.f_bsize;
    *available=unit*v.f_bavail; *total=unit*v.f_blocks; *free_bytes=unit*v.f_bfree;
#endif
    return 1;
}
void I_kernel32_dll_GetDiskFreeSpaceExW(CPU *c) {
    uint64_t available,total,unused;
    c->rax=guest_disk_space(&available,&total,&unused);
    if (!c->rax) { *cur_last_error(c)=3; return; }
    if (c->rdx) wr64(c->rdx,available);
    if (c->r8) wr64(c->r8,total);
    if (c->r9) wr64(c->r9,unused);
}
void I_kernel32_dll_GetDiskFreeSpaceW(CPU *c) {
    uint64_t available,total,unused;
    c->rax=guest_disk_space(&available,&total,&unused);
    if (!c->rax) { *cur_last_error(c)=3; return; }
    if (c->rdx) wr32(c->rdx,8);
    if (c->r8) wr32(c->r8,512);
    if (c->r9) wr32(c->r9,available/4096>UINT32_MAX?UINT32_MAX:(uint32_t)(available/4096));
    if (arg5(c)) wr32(arg5(c),total/4096>UINT32_MAX?UINT32_MAX:(uint32_t)(total/4096));
}
void I_kernel32_dll_GetOverlappedResult(CPU *c) {
    // All guest file I/O completes inline. OVERLAPPED.InternalHigh holds the transfer count.
    c->rax=0;
    if (!c->rdx || !c->r8) { *cur_last_error(c)=87; return; }
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *h=ps_get_handle_locked(c->rcx);
    if (!h || h->kind!=H_FILE) *cur_last_error(c)=6;
    else if (rd64(c->rdx)) *cur_last_error(c)=rd64(c->rdx)==259?996:1117;
    else { wr32(c->r8,(uint32_t)rd64(c->rdx+8)); c->rax=1; }
    ps_mutex_unlock(&g_sync_lock);
}
void I_kernel32_dll_SetHandleInformation(CPU *c) { (void)c; c->rax = 1; }

