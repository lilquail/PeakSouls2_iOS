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
static int resolve_guest_path(const char *guest, char *out, size_t cap) {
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
static int64_t seek_guest_file(GuestHandle *gh, int64_t delta, int whence) {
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
static unsigned archive_hint(GuestHandle *gh, size_t got, uint64_t *offset) {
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
    unsigned length = archive_hint(gh, *got, &offset);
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
    return resolve_guest_path(wide,out,1024)==2 && strcmp(out,save_root) &&
        !strchr(out,'*') && !strchr(out,'?');
}
static void open_guest_file(CPU *c,const char *name) {
    char path[1024];
    int kind=resolve_guest_path(name,path,sizeof path);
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
        c->rax=alloc_handle(H_DIRECTORY);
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
    uint64_t h=alloc_handle(H_FILE);
    GuestHandle *gh=get_handle(h);
    if (!gh) {
        if (fp) fclose(fp);
#ifndef _WIN32
        else if (fd >= 0) close(fd);
#endif
        *cur_last_error(c)=4;
        return;
    }
    PSMutex *fl=(PSMutex *)calloc(1,sizeof(PSMutex));
    if (fl) ps_mutex_init(fl);
    gh->writable=write;
    gh->overlapped=(arg6(c) & 0x40000000u)!=0; // FILE_FLAG_OVERLAPPED
    gh->fp=fp;
    gh->fd=fd;
    gh->file_lock=fl;
    snprintf(gh->path,sizeof gh->path,"%s",path);
    gh->archive = want_archive && fl != NULL;
#ifndef _WIN32
    if (gh->fd < 0) gh->archive = 0;
    if (kind==1 && have_attr && S_ISREG(attr.st_mode) && attr.st_size>=0) {
        gh->size = (uint64_t)attr.st_size;
    } else if (!fp && fd >= 0) {
        struct stat st;
        gh->size = (fstat(fd, &st) == 0 && st.st_size >= 0) ? (uint64_t)st.st_size : 0;
    } else
#endif
    {
        // The Windows CRT stat used above can truncate multi-GiB file sizes.
        int64_t end=file_seek64(fp,0,SEEK_END);
        gh->size=end>=0?(uint64_t)end:0;
        file_seek64(fp,0,SEEK_SET);
    }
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

static void search_close(PSFileSearch *f) {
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
        if (!MultiByteToWideChar(CP_ACP,0,first,-1,path,1024)) return 0;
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
    if (!c->rdx || !resolve_guest_path(name,path,sizeof path)) { *cur_last_error(c)=3; return; }
    PSFileSearch *f=calloc(1,sizeof *f);
    if (!f) { *cur_last_error(c)=8; return; }
#ifdef _WIN32
    f->dir=INVALID_HANDLE_VALUE;
#endif
    if (!search_read(f,path,c->rdx)) { search_close(f); *cur_last_error(c)=2; return; }
    ps_mutex_lock(&g_sync_lock);
    c->rax=alloc_handle_locked(H_FIND);
    GuestHandle *gh=get_handle_locked(c->rax);
    if (gh) gh->find=f;
    else { search_close(f); *cur_last_error(c)=4; }
    ps_mutex_unlock(&g_sync_lock);
}
void I_kernel32_dll_FindNextFileW(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *h=get_handle_locked(c->rcx);
    if (h && h->kind==H_FIND && c->rdx) {
        c->rax=search_read(h->find,NULL,c->rdx);
        if (!c->rax) *cur_last_error(c)=18;
    } else { c->rax=0; *cur_last_error(c)=6; }
    ps_mutex_unlock(&g_sync_lock);
}
void I_kernel32_dll_FindClose(CPU *c) {
    ps_mutex_lock(&g_sync_lock);
    GuestHandle *h=get_handle_locked(c->rcx);
    if (h && h->kind==H_FIND) {
        search_close(h->find);
        memset(h,0,sizeof *h);
        c->rax=1;
    } else { c->rax=0; *cur_last_error(c)=6; }
    ps_mutex_unlock(&g_sync_lock);
}
