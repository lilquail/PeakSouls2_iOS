// Guest file I/O, storage root isolation, overlapped offsets, and archive read tests.
#include "recomp_test_common.h"

#ifdef _WIN32
#define test_mkdir(p) _mkdir(p)
#else
#define test_mkdir(p) mkdir(p, 0700)
#endif

static void test_file_offsets(void) {
    CPU c = {0};
    PSRecompThreadState state = {0};
    uint64_t stack[8] = {0};
    c.thread = &state; c.rsp = PTR(stack);
    WCHAR name[260], second[260];
    c.rcx = PTR(L"C:\\Temp\\"); c.rdx = PTR(L"abcdef"); c.r9 = PTR(name);
    K(GetTempFileNameW);
    assert(c.rax && !wcsncmp(name, L"C:\\Temp\\abc", 11));
    c.r9 = PTR(second); K(GetTempFileNameW);
    assert(c.rax && wcscmp(name, second));
    c.rcx = PTR(second); K(DeleteFileW); assert(c.rax);
    c.rcx = PTR(L"C:\\Temp"); c.rdx = PTR(L"abc"); c.r8 = 0x9abc;
    K(GetTempFileNameW); assert(c.rax == 0x9abc && !wcscmp(second, L"C:\\Temp\\abc9ABC.tmp"));
    c.rcx = PTR(second); K(GetFileAttributesW); assert(c.rax == 0xffffffffu);
    c.rcx = PTR(L"C:\\Game"); c.r8 = 0; K(GetTempFileNameW); assert(!c.rax);
    c.rcx = 0; c.rdx = 0; c.r8 = 0; c.r9 = 0;
    K(CreateEventW); uint64_t ev = c.rax;
    stack[5] = OPEN_EXISTING; stack[6] = FILE_FLAG_OVERLAPPED;
    c.rcx = PTR(name); c.rdx = GENERIC_READ | GENERIC_WRITE; K(CreateFileW);
    uint64_t file = c.rax; assert(file != ~0ULL);
    OVERLAPPED ov = {0}; ov.hEvent = (HANDLE)(uintptr_t)ev;
    uint32_t n = 0;
    stack[5] = PTR(&ov);
    c.rcx = file; c.rdx = PTR("CD"); c.r8 = 2; c.r9 = PTR(&n);
    ov.Offset = 2; K(WriteFile); assert(c.rax && n == 2 && !ov.Internal && ov.InternalHigh == 2);
    c.rcx = 1; c.rdx = PTR(&ev); c.r8 = 0; c.r9 = 0;
    K(WaitForMultipleObjects); assert(c.rax == 0);
    c.rcx = file; c.r8 = 2; c.r9 = PTR(&n);
    ov.Offset = 0; c.rdx = PTR("AB"); K(WriteFile); assert(c.rax);
    ov.Offset = ov.OffsetHigh = 0xffffffffu; c.rdx = PTR("EF"); K(WriteFile); assert(c.rax);
    c.rdx = PTR(&ov); c.r8 = PTR(&n); c.r9 = 0; n = 0;
    K(GetOverlappedResult); assert(c.rax && n == 2);
    c.rdx = 0; c.r8 = 0; c.r9 = FILE_CURRENT; K(SetFilePointer); assert(!c.rax);
    char data[6] = {0};
    ov.Offset = ov.OffsetHigh = 0; c.rdx = PTR(data); c.r8 = sizeof data; c.r9 = PTR(&n);
    K(ReadFile); assert(c.rax && n == 6 && !memcmp(data, "ABCDEF", 6));
    K(CloseHandle); c.rcx = ev; K(CloseHandle);
    c.rcx = PTR(name); K(DeleteFileW); assert(c.rax);
}

static void test_archive_reads(void) {
    enum { chunk = 65536 };
    uint64_t offset = 0;
    GuestHandle plan = {.archive = 1, .size = 8 * chunk + 64};
    assert(!ps_archive_hint(&plan, chunk, &offset));
    assert(ps_archive_hint(&plan, chunk, &offset) == 4 * chunk && offset == 2 * chunk);
    assert(!ps_archive_hint(&plan, chunk, &offset));
    assert(!ps_archive_hint(&plan, chunk, &offset));
    assert(ps_archive_hint(&plan, chunk, &offset) == 2 * chunk + 64 && offset == 6 * chunk);
    assert(ps_seek_guest_file(&plan, 42, SEEK_SET) == 42);
    assert(!ps_archive_hint(&plan, chunk, &offset) && !plan.advised_end);
    plan.advice_disabled = 1;
    assert(!ps_archive_hint(&plan, chunk, &offset));
    assert(ps_seek_guest_file(&plan, INT64_MAX, SEEK_SET) == INT64_MAX);
    assert(ps_seek_guest_file(&plan, 1, SEEK_CUR) == -1 && plan.cursor == INT64_MAX);
    assert(ps_seek_guest_file(&plan, INT64_MIN, SEEK_CUR) == -1 && plan.cursor == INT64_MAX);

    FILE *fixture = fopen("Game/test.BDT", "wb");
    assert(fixture);
    for (unsigned i = 0; i < 2 * chunk + 5; ++i) fputc((int)(i % 251), fixture);
    assert(!fclose(fixture));
    CPU c = {0};
    PSRecompThreadState state = {0};
    uint64_t stack[8] = {0};
    c.thread = &state; c.rsp = PTR(stack);
    stack[5] = OPEN_EXISTING;
    c.rcx = PTR(L"C:\\Game\\test.BDT"); c.rdx = GENERIC_READ;
    K(CreateFileW);
    c.rcx = c.rax;
    assert(c.rcx != ~0ULL && ps_get_handle_locked(c.rcx)->archive);
    PSRecompPerfStats before, after;
    PSRecompGetPerfStats(&before);
    static unsigned char data[chunk];
    uint32_t n = 0;
    stack[5] = 0; c.rdx = PTR(data); c.r8 = chunk; c.r9 = PTR(&n);
    for (unsigned i = 0; i < 2; ++i) {
        K(ReadFile); assert(c.rax && n == chunk);
        for (unsigned j = 0; j < n; ++j) assert(data[j] == (i * chunk + j) % 251);
    }
    OVERLAPPED ov = {0}; ov.Offset = 5;
    stack[5] = PTR(&ov); c.r8 = 11;
    K(ReadFile); assert(c.rax && n == 11 && !ov.Internal && ov.InternalHigh == 11 && data[0] == 5);
    stack[5] = 0;
    K(ReadFile); assert(c.rax && n == 5 && data[0] == (2 * chunk) % 251);
    K(ReadFile); assert(c.rax && n == 0);
    uint64_t pos = 0;
    c.rdx = (uint64_t)-4; c.r8 = PTR(&pos); c.r9 = FILE_END;
    K(SetFilePointerEx); assert(c.rax && pos == 2 * chunk + 1);
    c.rdx = (uint32_t)-2; c.r8 = 0; c.r9 = FILE_CURRENT;
    K(SetFilePointer); assert(c.rax == 2 * chunk - 1);
    c.rdx = PTR(data); c.r8 = 12; c.r9 = PTR(&n);
    K(ReadFile); assert(c.rax && n == 6 && data[0] == (2 * chunk - 1) % 251);
    uint32_t hi = 1;
    c.rdx = 7; c.r8 = PTR(&hi); c.r9 = FILE_BEGIN;
    K(SetFilePointer); assert(c.rax == 7 && hi == 1);
    c.rdx = 0; c.r8 = PTR(&pos); c.r9 = FILE_CURRENT;
    K(SetFilePointerEx); assert(c.rax && pos == 0x100000007ULL);
    PSRecompGetPerfStats(&after);
    assert(after.archive_bytes - before.archive_bytes == 2 * chunk + 22);
    assert(after.read_bytes - before.read_bytes == 2 * chunk + 22);
    assert(after.io_reads - before.io_reads == 6);
    K(CloseHandle); assert(c.rax);
    assert(!remove("Game/test.BDT"));
}

void test_recomp_files(void) {
    assert(!test_mkdir("Game"));
    assert(PSRecompSetSaveRoot("Private"));
    assert(!test_mkdir("Documents"));
    assert(PSRecompSetStorageRoots("Documents/Saves", "Private"));
    char tmp_path[1024];
    assert(ps_resolve_guest_path("C:\\Temp\\test.tmp", tmp_path, sizeof tmp_path) == 2);
    assert(!strcmp(tmp_path, "Private/Temp/test.tmp"));
    assert(GetFileAttributesA("Documents/Saves/Temp") == INVALID_FILE_ATTRIBUTES);

    test_file_offsets();
    test_archive_reads();

    CPU c = {0};
    PSRecompThreadState state = {0};
    uint64_t stack[16] = {0};
    c.rsp = PTR(stack);
    c.thread = &state;

    c.rcx = PTR(ROAM L"DarkSoulsII"); K(CreateDirectoryW); assert(c.rax);
    c.rcx = PTR(PROFILE); K(CreateDirectoryW); assert(c.rax);
    K(CreateDirectoryW); assert(!c.rax && state.last_error == 183);
    c.rcx = PTR(PROFILE L"\\"); c.rdx = 0;
    stack[5] = 3; stack[6] = 0;
    K(CreateFileW); assert(c.rax == ~0ULL && state.last_error == 5);
    stack[6] = 0x02000080;
    K(CreateFileW); assert(c.rax != ~0ULL);
    uint32_t metadata[13] = {0};
    c.rcx = c.rax; c.rdx = PTR(metadata);
    K(GetFileInformationByHandle); assert(c.rax && metadata[0] == 0x10 && metadata[9] == 0);
    K(ReadFile); assert(!c.rax);
    K(CloseHandle); assert(c.rax);
    stack[6] = 0;
    stack[5] = 2;
    c.rdx = 0x40000000;
    c.rcx = PTR(L"C:\\Game\\guard"); K(CreateFileW); assert(c.rax == ~0ULL);
    c.rcx = PTR(ROAM L"..\\guard"); K(CreateFileW); assert(c.rax == ~0ULL);
    c.rcx = PTR(PROFILE L"\\part.tmp"); K(CreateFileW); assert(c.rax && c.rax != ~0ULL);
    uint32_t n = 0;
    stack[5] = 0;
    c.rcx = c.rax; c.rdx = PTR("abcd"); c.r8 = 4; c.r9 = PTR(&n);
    K(WriteFile); assert(c.rax && n == 4);
    K(FlushFileBuffers); assert(c.rax);
    K(CloseHandle); assert(c.rax);
    c.rcx = PTR(PROFILE L"\\part.tmp"); c.rdx = PTR(PROFILE L"\\slot.sl2");
    K(MoveFileW); assert(c.rax);
    assert(GetFileAttributesA("Documents/Saves/DarkSoulsII/00000001/slot.sl2") != INVALID_FILE_ATTRIBUTES);
    assert(GetFileAttributesA("Private/DarkSoulsII/00000001/slot.sl2") == INVALID_FILE_ATTRIBUTES);
    WIN32_FIND_DATAW entry;
    c.rcx = PTR(PROFILE L"\\*.sl2"); c.rdx = PTR(&entry);
    K(FindFirstFileW); assert(c.rax != ~0ULL && entry.nFileSizeLow == 4 && !wcscmp(entry.cFileName, L"slot.sl2"));
    c.rcx = c.rax; K(FindNextFileW); assert(!c.rax && state.last_error == 18);
    K(FindClose); assert(c.rax);
    stack[5] = 3;
    c.rcx = PTR(PROFILE L"\\slot.sl2"); c.rdx = 0x80000000;
    K(CreateFileW); assert(c.rax != ~0ULL);
    char data[4] = {0};
    stack[5] = 0;
    c.rcx = c.rax; c.rdx = PTR(data); c.r8 = 4; c.r9 = PTR(&n);
    K(ReadFile); assert(c.rax && n == 4 && !memcmp(data, "abcd", 4));
    K(WriteFile); assert(!c.rax && state.last_error == 5);
    K(CloseHandle); assert(c.rax);
    c.rcx = PTR(PROFILE L"\\slot.sl2");
    c.rdx = 1; K(SetFileAttributesW); assert(c.rax);
    K(GetFileAttributesW); assert(c.rax & 1);
    c.rdx = 128; K(SetFileAttributesW); assert(c.rax);
    K(DeleteFileW); assert(c.rax);
    c.rcx = PTR(PROFILE); K(RemoveDirectoryW); assert(c.rax);

    uint32_t sectors, bytes, available, total;
    c.rcx = 0; c.rdx = PTR(&sectors); c.r8 = PTR(&bytes); c.r9 = PTR(&available); stack[5] = PTR(&total);
    K(GetDiskFreeSpaceW); assert(c.rax && sectors * bytes == 4096 && total && available <= total);
}
