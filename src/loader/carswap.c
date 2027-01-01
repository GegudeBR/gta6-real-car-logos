/* carswap: a mod for Larp that gives the game other bytes for chosen parts of its archives.
 *
 * Larp (Vodka) and Bogdy (VIctory) load every .dll of their mods folder at startup, before the game. This one reads the *.carpatch
 * files in the "carswap" folder beside it and watches NtReadFile, through which every archive is read
 * (Larp's DirectStorage by larp.exe's own import, ReadFile by kernelbase's). When a read covers a
 * patched part, the bytes are swapped in memory after the read. No game file is opened for writing.
 * Without an active .carpatch nothing is hooked at all.
 *
 * A part may be longer than what it replaces (its archive's table, patched too, gives the new sizes).
 * In the file, its end lies over other entries' data, so it is only given to reads that start exactly
 * where one of its pieces starts, which is how the game reads them, or inside what it replaces.
 *
 * The game refuses an archive whose table was changed, because its signature no longer matches. A
 * patch that changes a table says so, and only then that check is switched off, in memory, as vicerpf's
 * mod loader does. For offline play only.
 *
 * Launchers with native DirectStorage (Larp More Better 0.9) have the game's compressed data read by Microsoft's library,
 * which never shows it here: its requests for a patched part are pointed at the same bytes of the .carpatch file.
 *
 * A patch is used whole or not at all: the archive must have the exact size the patch was made for,
 * every part must hold the original bytes (checked once, at the first read that meets the patch), and
 * the signature check must be off if it has to be. So a patch for another version of the game does nothing.
 *
 * Build: gcc -O2 -Wall -Wextra -shared -static -o carswap.dll carswap.c -luser32
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <winternl.h>
#define PSAPI_VERSION 2 /* kernel32's own K32 functions */
#include <psapi.h>

#define MAX_PATCHES 256
#ifndef MAX_PARTS
#define MAX_PARTS 16384
#endif
#define NEEDS_UNSIGNED 1u

typedef struct {
    wchar_t name[64];
    uint64_t archive_size;
    uint32_t flags;
    int first, count;
    const uint8_t *data; /* the whole file, mapped */
    wchar_t path[MAX_PATH + 300];
    void *streamed; /* the same file, opened by DirectStorage */
    volatile LONG state; /* 0 not checked yet, 1 in use, 2 refused */
} Patch;

typedef struct {
    Patch *patch;
    uint64_t offset, old_length, new_length;
    uint32_t start_count; /* 0: replaced in place, for any read */
    const uint8_t *starts, *old_bytes, *new_bytes;
    volatile LONG hits;
} Part;

typedef NTSTATUS(NTAPI *ReadFn)(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID, PIO_STATUS_BLOCK, PVOID, ULONG,
                                PLARGE_INTEGER, PULONG);

static Patch g_patches[MAX_PATCHES];
static Part g_parts[MAX_PARTS];
static int g_patch_count, g_count;
static struct { uint64_t from, last; int part; } g_index[MAX_PARTS]; /* by place; last: the furthest end up to this one */
static int g_indexed;
static uint64_t g_first = UINT64_MAX, g_last;
static ReadFn g_read;
static FILE *g_log;
static CRITICAL_SECTION g_lock;
static volatile LONG g_unsigned_ok, g_pending, g_told; /* told: parts named in the log, the first 200 */
static __declspec(thread) int t_not_ours; /* DirectStorage itself is reading: its requests were seen to before */
static volatile LONG g_sheet_read; /* a part of the cars' sheets was given since the last look through memory */
static const Patch *g_sheets;      /* peugeot205_fiches.carpatch */
static wchar_t g_colour_file[MAX_PATH + 300];

static void say(const char *fmt, ...) {
    if (!g_log) return;
    EnterCriticalSection(&g_lock);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
    LeaveCriticalSection(&g_lock);
}

/* ---- the swap ---- */

static int holds_original(HANDLE own, const Part *r) {
    uint8_t *now = malloc(r->old_length);
    uint64_t done = 0;
    while (now && done < r->old_length) {
        IO_STATUS_BLOCK io = {0};
        LARGE_INTEGER at;
        at.QuadPart = (LONGLONG)(r->offset + done);
        /* the real function: this handle is synchronous, and these bytes must not be swapped */
        NTSTATUS s = g_read(own, NULL, NULL, NULL, &io, now + done, (ULONG)(r->old_length - done), &at, NULL);
        if (s != 0 || !io.Information) break;
        done += io.Information;
    }
    int same = now && done == r->old_length && memcmp(now, r->old_bytes, r->old_length) == 0;
    free(now);
    return same;
}

static void find_game(void);

/* Whether the patch may be used on this archive; decided once. */
static int usable(HANDLE file, Patch *p) {
    if (p->state) return p->state == 1;
    EnterCriticalSection(&g_lock);
    if (!p->state) {
        const char *why = NULL;
        /* the last moment: whatever the launcher, a game that reads its archives is in memory */
        if ((p->flags & NEEDS_UNSIGNED) && !g_unsigned_ok) find_game();
        if ((p->flags & NEEDS_UNSIGNED) && !g_unsigned_ok) why = "the signature check is still on";
        HANDLE own = why ? INVALID_HANDLE_VALUE : ReOpenFile(file, GENERIC_READ, FILE_SHARE_READ, 0);
        if (!why && own == INVALID_HANDLE_VALUE) why = "the archive cannot be checked";
        for (int i = p->first; !why && i < p->first + p->count; i++)
            if (!holds_original(own, &g_parts[i])) why = "not the expected bytes (other game version?)";
        if (own != INVALID_HANDLE_VALUE) CloseHandle(own);
        InterlockedExchange(&p->state, why ? 2 : 1);
        if (why) say("%ls: %s, the original stays", p->name, why);
        else say("%ls: archive checked, in use", p->name);
    }
    LeaveCriticalSection(&g_lock);
    return p->state == 1;
}

static int is_start(const Part *r, uint64_t at) {
    for (uint32_t i = 0; i < r->start_count; i++) {
        uint64_t s;
        memcpy(&s, r->starts + 8 * i, 8);
        if (s == at) return 1;
    }
    return 0;
}

static int by_place(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static int by_number(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

/* Once, when every patch is loaded, before the first read is followed. */
static void make_index(void) {
    for (int i = 0; i < g_count; i++) {
        g_index[i].from = g_parts[i].offset;
        g_index[i].part = i;
    }
    qsort(g_index, (size_t)g_count, sizeof *g_index, by_place);
    for (int i = 0; i < g_count; i++) {
        const Part *r = &g_parts[g_index[i].part];
        uint64_t end = r->offset + (r->new_length > r->old_length ? r->new_length : r->old_length);
        g_index[i].last = i && g_index[i - 1].last > end ? g_index[i - 1].last : end;
    }
    g_indexed = g_count;
}

/* The parts that meet these bytes, in the order they were loaded (the last one wins). -1: more than there is room for. */
#define MEET 256
static int meeting(uint64_t at, uint64_t end, int *found) {
    int low = 0, high = g_indexed, n = 0;
    while (low < high) { /* the first part that begins at `end` or later */
        int mid = (low + high) / 2;
        if (g_index[mid].from < end) low = mid + 1;
        else high = mid;
    }
    for (int i = low - 1; i >= 0 && g_index[i].last > at; i--) {
        const Part *r = &g_parts[g_index[i].part];
        if (at >= r->offset + r->new_length && at >= r->offset + r->old_length) continue;
        if (n == MEET) return -1;
        found[n++] = g_index[i].part;
    }
    if (n > 1) qsort(found, (size_t)n, sizeof *found, by_number);
    return n;
}

/* Goes through the parts that may meet [at, end): all of them when there are too many to list. */
#define EACH_MEETING(i, at, end) \
    int found_[MEET], n_ = meeting(at, end, found_), m_ = n_ < 0 ? g_count : n_; \
    for (int k_ = 0, i; k_ < m_ && (i = n_ < 0 ? k_ : found_[k_], 1); k_++)

/* Whether a part answers a read that begins at `at`. */
static int answers(const Part *r, uint64_t at) {
    if (!r->start_count || is_start(r, at)) return 1;
    /* a read that goes on inside an entry which was replaced where it stood (an added one has 16 old bytes)... */
    if (r->old_length <= 16 || at <= r->offset || at >= r->offset + r->old_length) return 0;
    /* ...unless a piece of a neighbour that grew begins right there (found by a player, AlwaysGH) */
    EACH_MEETING(i, at, at + 1) {
        const Part *o = &g_parts[i];
        if (o != r && o->start_count && at >= o->offset && at < o->offset + o->new_length &&
            o->patch->archive_size == r->patch->archive_size && o->patch->state != 2 && is_start(o, at)) return 0;
    }
    return 1;
}

static void swap(HANDLE file, uint8_t *buffer, uint64_t at, uint64_t got) {
    LARGE_INTEGER size;
    size.QuadPart = -1;
    EACH_MEETING(i, at, at + got) {
        Part *r = &g_parts[i];
        uint64_t from = at > r->offset ? at : r->offset;
        uint64_t to = at + got < r->offset + r->new_length ? at + got : r->offset + r->new_length;
        if (from >= to || !answers(r, at)) continue;
        if (size.QuadPart < 0 && !GetFileSizeEx(file, &size)) return;
        if ((uint64_t)size.QuadPart != r->patch->archive_size || !usable(file, r->patch)) continue;
        memcpy(buffer + (from - at), r->new_bytes + (from - r->offset), to - from);
        if (r->patch == g_sheets) InterlockedExchange(&g_sheet_read, 1);
        if (InterlockedIncrement(&r->hits) == 1 && InterlockedIncrement(&g_told) <= 200)
            say("%ls: part %d given (%llu bytes at +%llu)", r->patch->name, i - r->patch->first,
                (unsigned long long)(to - from), (unsigned long long)(from - r->offset));
    }
}

/* Whether this read is for a part, so that its bytes have to be waited for. */
static int wanted(HANDLE file, uint64_t at, uint64_t length) {
    LARGE_INTEGER size;
    size.QuadPart = -1;
    if (at >= g_last || at + length <= g_first) return 0;
    EACH_MEETING(i, at, at + length) {
        const Part *r = &g_parts[i];
        if (at >= r->offset + r->new_length || at + length <= r->offset) continue;
        if (size.QuadPart < 0 && !GetFileSizeEx(file, &size)) return 0;
        if ((uint64_t)size.QuadPart == r->patch->archive_size && r->patch->state != 2 && answers(r, at)) return 1;
    }
    return 0;
}

static NTSTATUS NTAPI read_hook(HANDLE file, HANDLE event, PIO_APC_ROUTINE apc, PVOID ctx, PIO_STATUS_BLOCK io,
                                PVOID buffer, ULONG length, PLARGE_INTEGER offset, PULONG key) {
    if (t_not_ours) return g_read(file, event, apc, ctx, io, buffer, length, offset, key);
    /* copied before the call: the caller may reuse it. Without one, the file's own position is used */
    int64_t at = offset ? offset->QuadPart : -1;
    DWORD error = GetLastError();
    /* A read that may end later (Tequila) and tells so by an event: it is given one of ours, waited for, and the caller's own
     * is only set once the bytes are the right ones. */
    HANDLE ours = event && !apc && io && at >= 0 && wanted(file, (uint64_t)at, length) ? CreateEventW(NULL, TRUE, FALSE, NULL) : NULL;
    if (ours) ResetEvent(event);
    SetLastError(error);
    NTSTATUS status = g_read(file, ours ? ours : event, apc, ctx, io, buffer, length, offset, key);
    error = GetLastError();
    if (ours && status == 0x103) {
        WaitForSingleObject(ours, INFINITE);
        status = io->Status;
        if (InterlockedIncrement(&g_pending) == 1) say("reads that end later: waited for");
    } else if (status == 0x103 && at >= 0 && wanted(file, (uint64_t)at, length) && InterlockedIncrement(&g_pending) <= 8)
        say("a read that ends later was left alone (%lu bytes at %lld)", length, (long long)at);
    if (status == 0 && io && buffer && io->Information) {
        uint64_t got = io->Information;
        if (at < 0) {
            LARGE_INTEGER zero, now;
            zero.QuadPart = 0;
            at = SetFilePointerEx(file, zero, &now, FILE_CURRENT) ? now.QuadPart - (int64_t)got : -1;
        }
        if (at >= 0 && (uint64_t)at < g_last && (uint64_t)at + got > g_first) swap(file, buffer, (uint64_t)at, got);
    }
    if (ours) {
        CloseHandle(ours);
        SetEvent(event);
    }
    SetLastError(error);
    return status;
}

/* ---- the patch files ---- */

/* A patch file, seen in place: Windows reads only the parts the game asks for, and may drop them again. Gigabytes of address
 * space with many patches, so it is put far from everything else: launchers need free pages within 2 GB of the game for their
 * hooks, and without them Suspect gives up its fast graphics heap (5 frames a second). Windows puts nothing here by itself. */
static const uint8_t *far_view(HANDLE map, uint64_t size) {
    static uint64_t next = 0x400000000000ull; /* 64 TB */
    uint64_t whole = (size + 0xFFFF) & ~0xFFFFull;
    for (int i = 0; i < 64; i++) {
        const uint8_t *d = MapViewOfFileEx(map, FILE_MAP_READ, 0, 0, 0, (void *)next);
        next += d ? whole : 1ull << 32;
        if (d) return d;
    }
    return MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
}

/* Layout (little endian): "CARPATCH", u32 version 2, u32 flags, u32 parts, u32 0, u64 archive size; per
 * part: u64 offset, u64 old length, u64 new length, u32 starts, u32 0, the starts (u64 each), the
 * original bytes, the new bytes. The file stays mapped: the parts point into it. */
static void load_patch(const wchar_t *path, const wchar_t *name) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        say("%ls: cannot be opened", name);
        return;
    }
    const uint8_t *d = NULL;
    uint64_t size = 0, at = 32, archive = 0;
    LARGE_INTEGER length;
    if (GetFileSizeEx(f, &length) && length.QuadPart >= 32 && length.QuadPart < (1ll << 31)) {
        size = (uint64_t)length.QuadPart;
        HANDLE map = CreateFileMappingW(f, NULL, PAGE_READONLY, 0, 0, NULL);
        if (map) {
            d = far_view(map, size);
            CloseHandle(map); /* the view keeps it */
        }
    }
    CloseHandle(f);
    int ok = d != NULL;
    uint32_t version = 0, flags = 0, count = 0;
    if (ok) {
        memcpy(&version, d + 8, 4);
        memcpy(&flags, d + 12, 4);
        memcpy(&count, d + 16, 4);
        memcpy(&archive, d + 24, 8);
        ok = memcmp(d, "CARPATCH", 8) == 0 && version == 2 && !(flags & ~NEEDS_UNSIGNED) && count > 0 &&
             count <= (uint32_t)(MAX_PARTS - g_count) && g_patch_count < MAX_PATCHES;
    }
    Patch *p = &g_patches[ok ? g_patch_count : 0];
    for (uint32_t i = 0; ok && i < count; i++) {
        Part *r = &g_parts[g_count + i];
        if (size - at < 32) { ok = 0; break; }
        memcpy(&r->offset, d + at, 8);
        memcpy(&r->old_length, d + at + 8, 8);
        memcpy(&r->new_length, d + at + 16, 8);
        memcpy(&r->start_count, d + at + 24, 4);
        at += 32;
        uint64_t left = size - at, longest = r->new_length > r->old_length ? r->new_length : r->old_length;
        if (!r->old_length || !r->new_length || r->offset > archive || longest > archive - r->offset ||
            (!r->start_count && r->old_length != r->new_length) || r->start_count > 4096 ||
            longest > left || r->old_length + r->new_length + 8ull * r->start_count > left) { ok = 0; break; }
        r->patch = p;
        r->hits = 0;
        r->starts = d + at;
        r->old_bytes = r->starts + 8ull * r->start_count;
        r->new_bytes = r->old_bytes + r->old_length;
        at += 8ull * r->start_count + r->old_length + r->new_length;
        for (int k = 0; k < g_count; k++) { /* two cars in one place: the first one stays */
            Part *o = &g_parts[k];
            if (o->patch->archive_size == archive && r->offset < o->offset + o->old_length && o->offset < r->offset + r->old_length) {
                say("%ls: replaces the same data as %ls, ignored", name, o->patch->name);
                if (d) UnmapViewOfFile(d);
                return;
            }
        }
    }
    if (!ok || at != size) {
        say("%ls: not a valid .carpatch file, ignored", name);
        if (d) UnmapViewOfFile(d);
        return;
    }
    _snwprintf(p->name, 63, L"%ls", name);
    _snwprintf(p->path, MAX_PATH + 299, L"%ls", path);
    p->data = d;
    p->archive_size = archive;
    p->flags = flags;
    p->first = g_count;
    p->count = (int)count;
    for (int i = g_count; i < g_count + (int)count; i++) {
        Part *r = &g_parts[i];
        if (r->offset < g_first) g_first = r->offset;
        if (r->offset + r->new_length > g_last) g_last = r->offset + r->new_length;
    }
    g_count += (int)count;
    g_patch_count++;
    say("%ls: active, %u parts", name, count);
}

/* One text table holds the names of the cars and of the places, and one patch only can replace it. The car mod brings
 * noms_<language>, the city mod lieux_<language> (places only) and lieux_<language>_voitures (both): which one is used
 * depends on what is in the folder. Returns 1 when `name` gives way to another. */
static int gives_way(const wchar_t *dir, const wchar_t *name) {
    wchar_t lang[40], path[MAX_PATH + 300];
    int both = 0, cars = !_wcsnicmp(name, L"noms_", 5);
    if (!cars && _wcsnicmp(name, L"lieux_", 6)) return 0;
    _snwprintf(lang, 39, L"%ls", name + (cars ? 5 : 6));
    lang[39] = 0;
    wchar_t *end = wcschr(lang, L'.');
    if (!end) return 0;
    *end = 0;
    if (!cars && end - lang > 9 && !_wcsicmp(end - 9, L"_voitures")) end[-9] = 0, both = 1;
    _snwprintf(path, MAX_PATH + 299, L"%ls\\carswap\\noms_%ls.carpatch", dir, lang);
    int has_cars = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
    _snwprintf(path, MAX_PATH + 299, L"%ls\\carswap\\lieux_%ls_voitures.carpatch", dir, lang);
    int has_both = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
    return cars ? has_both : both ? !has_cars : has_cars;
}

/* ---- the signature check ---- */

/* mov al,[rdx+8]; test al,1; sete dl; jmp: "check this archive's signature?" (vicerpf, vicerpf_mods.cpp) */
static const uint8_t k_check[] = {0x8A, 0x42, 0x08, 0xA8, 0x01, 0x0F, 0x94, 0xC2, 0xE9};
/* the same place once another mod has switched it off: WardrobeStudioArchives writes the same xor dl,dl; nop */
static const uint8_t k_check_off[] = {0x8A, 0x42, 0x08, 0xA8, 0x01, 0x30, 0xD2, 0x90, 0xE9};

static int can_read(const MEMORY_BASIC_INFORMATION *m) {
    return m->State == MEM_COMMIT && !(m->Protect & PAGE_GUARD) &&
           m->Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
}

static int all_readable(const uint8_t *p, const uint8_t *end) {
    MEMORY_BASIC_INFORMATION m;
    for (; p < end; p = (const uint8_t *)m.BaseAddress + m.RegionSize)
        if (!VirtualQuery(p, &m, sizeof m) || !can_read(&m)) return 0;
    return 1;
}

/* `quiet`: this image may well not be the game, so finding nothing is not worth a line */
static void signature_check_off(uint8_t *base, int quiet) {
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    uint8_t *found = NULL, *found_off = NULL;
    int matches = 0, matches_off = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (!(s[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) || s[i].Misc.VirtualSize < sizeof k_check) continue;
        uint8_t *p = base + s[i].VirtualAddress, *end = p + s[i].Misc.VirtualSize - sizeof k_check + 1;
        if (!all_readable(p, end + sizeof k_check - 1)) continue;
        while (p < end && (p = memchr(p, k_check[0], (size_t)(end - p)))) {
            if (memcmp(p, k_check, sizeof k_check) == 0) found = p, matches++;
            else if (memcmp(p, k_check_off, sizeof k_check_off) == 0) found_off = p, matches_off++;
            p++;
        }
    }
    if (matches == 0 && matches_off == 1) {
        InterlockedExchange(&g_unsigned_ok, 1);
        say("signature check already off (game +0x%llX), by another mod", (unsigned long long)(found_off - base));
        return;
    }
    if (matches != 1) {
        if (!quiet || matches) say("signature check: found %d times in the game, left alone", matches);
        return;
    }
    static const uint8_t no[3] = {0x30, 0xD2, 0x90}; /* xor dl,dl; nop: "no" */
    DWORD old;
    if (!VirtualProtect(found + 5, sizeof no, PAGE_EXECUTE_READWRITE, &old)) {
        say("signature check: VirtualProtect failed (%lu)", GetLastError());
        return;
    }
    memcpy(found + 5, no, sizeof no);
    VirtualProtect(found + 5, sizeof no, old, &old);
    FlushInstructionCache(GetCurrentProcess(), found + 5, sizeof no);
    InterlockedExchange(&g_unsigned_ok, 1);
    say("signature check off in memory (game +0x%llX)", (unsigned long long)(found - base));
}

/* ---- what became of the added car ----
 *
 * Only reads the game's memory, through ReadProcessMemory so that a wrong address gives an error and not a
 * crash, and writes a line to the log when something changed. The addresses are those of the one game
 * version the added car's patches are made for; it only runs when peugeot205_modele.carpatch is in use. */
typedef struct { const char *label; uint32_t store; uint64_t name; } Watched;

#define FRAGMENTS 0xA92E8A0u /* car models */
#define DRAWABLES 0xAAD3DA0u /* scenery models, and the far outlines of the cars */
#define BVHS 0x8420980u      /* ray tracing */
static const Watched k_watched[] = {
    {"205 base model", FRAGMENTS, 0xC096617F4AA27449ull},    {"205 mid model", FRAGMENTS, 0x52FCCBC9A8762570ull},
    {"205 near model", FRAGMENTS, 0x860992814598E183ull},    {"205 base rays", BVHS, 0xC096617F4AA27449ull},
    {"205 mid rays", BVHS, 0x52FCCBC9A8762570ull},           {"205 near rays", BVHS, 0x860992814598E183ull},
    {"Blista base model", FRAGMENTS, 0x2C2AED8CDC208C27ull}, {"Blista mid model", FRAGMENTS, 0x49B9B7EB89D12D2Full},
    {"Blista near model", FRAGMENTS, 0x77D8238388EE1BADull}, {"Blista base rays", BVHS, 0x2C2AED8CDC208C27ull},
    {"Blista mid rays", BVHS, 0x49B9B7EB89D12D2Full},        {"Blista near rays", BVHS, 0x77D8238388EE1BADull},
    {"Blista outline", DRAWABLES, 0xF0793492D7D1FA19ull},
};
#define WATCHED (int)(sizeof k_watched / sizeof *k_watched)
static const struct { const char *label; uint32_t at; uint64_t name; } k_records[] = {
    {"205 model record", 0x9A631E8u, 0xC096617F4AA27449ull}, {"Blista model record", 0x9A631E8u, 0x2C2AED8CDC208C27ull},
    {"205 hull record", 0x93F35D0u, 0xC096617F4AA27449ull},  {"Blista hull record", 0x93F35D0u, 0x2C2AED8CDC208C27ull},
};
#define RECORDS (int)(sizeof k_records / sizeof *k_records)

static int peek(uint64_t at, void *to, size_t n) {
    SIZE_T got = 0;
    return at > 0xFFFF && ReadProcessMemory(GetCurrentProcess(), (const void *)(uintptr_t)at, to, n, &got) && got == n;
}

/* Whether the game knows this file, and whether it is loaded. */
static void describe_file(uint64_t game, const Watched *w, char *out, size_t size) {
    uint64_t s = game + w->store, entries, buckets, slots, bits, data = 0, states;
    uint32_t count, at, id, step, state = 0;
    struct { uint64_t name; uint32_t index, next; } e;
    if (!peek(s + 0x80, &entries, 8) || !peek(s + 0x90, &buckets, 8) || !peek(s + 0x98, &count, 4) || !count ||
        !peek(buckets + 4 * (w->name % count), &at, 4)) {
        snprintf(out, size, "list not ready");
        return;
    }
    for (int i = 0; at != UINT32_MAX && i < 100000; i++, at = e.next) {
        if (!peek(entries + 16ull * at, &e, 16)) break;
        if (e.name != w->name) continue;
        uint32_t index = e.index & 0x3FFFFF;
        uint8_t bit = 0;
        if (peek(s + 0x38, &slots, 8) && peek(s + 0x40, &step, 4) && peek(s + 0x60, &bits, 8) &&
            peek(bits + (index >> 3), &bit, 1) && (bit >> (index & 7) & 1))
            peek(slots + (uint64_t)index * step, &data, 8);
        if (peek(s + 8, &id, 4) && peek(game + 0xABCC598u, &states, 8)) peek(states + 4ull * (id + index), &state, 4);
        snprintf(out, size, "known (no. %u), %s, state %08x", index, data ? "LOADED" : "not loaded", state);
        return;
    }
    snprintf(out, size, "NOT KNOWN");
}

/* Whether the game has this car's record, and the models it names. */
static void describe_record(uint64_t game, int which, char *out, size_t size) {
    uint64_t manager, list, pool, key, data, lods, names, name[3] = {0};
    uint32_t count, off, n = 0;
    if (!peek(game + k_records[which].at, &manager, 8) || !peek(manager + 0x14, &count, 4) ||
        !peek(manager + 0x18, &list, 8) || !peek(game + 0xAB83EC0u, &pool, 8)) {
        snprintf(out, size, "list not ready");
        return;
    }
    for (uint32_t i = 0; i < count && i < 100000; i++) {
        if (!peek(list + 4ull * i, &off, 4) || !off || !peek(pool + off + 0x20, &key, 8) || key != k_records[which].name) continue;
        uint8_t valid = 0;
        peek(pool + off + 0x19, &valid, 1);
        if (which < 2 && peek(pool + off + 0x10, &data, 8) && peek(data + 0x18, &lods, 8) && peek(lods + 4, &n, 4) &&
            peek(lods + 8, &names, 8))
            for (uint32_t k = 0; k < n && k < 3; k++) peek(names + 8ull * k, &name[k], 8);
        snprintf(out, size, "present (%u of %u), valid %u, %u models %016llx %016llx %016llx", i, count, valid, n,
                 (unsigned long long)name[0], (unsigned long long)name[1], (unsigned long long)name[2]);
        return;
    }
    snprintf(out, size, "ABSENT (%u records)", count);
}

static DWORD WINAPI watch_car(LPVOID base) {
    static char last[WATCHED + RECORDS][160];
    uint64_t game = (uint64_t)(uintptr_t)base;
    ULONGLONG start = GetTickCount64();
    for (int lines = 0; lines < 1500;) {
        Sleep(1000);
        for (int i = 0; i < WATCHED + RECORDS; i++) {
            char now[160] = "";
            if (i < RECORDS) describe_record(game, i, now, sizeof now);
            else describe_file(game, &k_watched[i - RECORDS], now, sizeof now);
            if (!strcmp(now, last[i])) continue;
            strcpy(last[i], now);
            say("[%llu s] %s: %s", (unsigned long long)((GetTickCount64() - start) / 1000),
                i < RECORDS ? k_records[i].label : k_watched[i - RECORDS].label, now);
            lines++;
        }
    }
    return 0;
}

/* ---- the colour of the 205's rims ----
 *
 * Ctrl+J: next colour, Ctrl+Shift+J: the one before. The game makes a 205 from one of two recipes, where the colour of
 * the rims is drawn with a table of a hundred numbers: the fifteen stock colours below, then white three times more. As
 * written it holds the four whites only, in an order no other table has. It is looked for in the game's memory (only when
 * a key was pressed, or when another colour was kept from last time) and filled with the number of the colour asked for.
 * A 205 already there keeps its colour: another has to appear. The order is the one of ownparts.py, which wrote the recipes. */
static const char *const k_colours[] = {"argent", "blanc", "anthracite", "noir", "or", "bronze", "jaune", "orange", "rouge orange", "rouge sombre", "rose", "violet", "bleu", "turquoise", "vert"};
#define COLOURS (int)(sizeof k_colours / sizeof *k_colours)
#define WHITE 1 /* the colour of the recipes as written */
#define TURN 15 /* the length of its disorder */
#define DRAW 100
static const uint8_t k_disorder[TURN] = {1, 16, 15, 17, 17, 1, 15, 16, 1, 1, 17, 15, 15, 16, 17};
#define PLACES 64
#define LOOK (1u << 20)
static uint64_t g_places[PLACES];
static int g_place_count;

static void draw_table(int colour, uint8_t *table) {
    for (int i = 0; i < DRAW; i++) table[i] = colour == WHITE ? k_disorder[i % TURN] : (uint8_t)colour;
}

static int in_our_files(uint64_t at) {
    for (int i = 0; i < g_count; i++) {
        uint64_t from = (uint64_t)(uintptr_t)g_parts[i].starts;
        uint64_t to = (uint64_t)(uintptr_t)g_parts[i].new_bytes + g_parts[i].new_length;
        if (at >= from && at < to) return 1;
    }
    return 0;
}

/* Adds every place holding the table as the recipe has it. Reads only, through ReadProcessMemory. */
static int find_tables(void) {
    uint8_t whole[DRAW];
    uint64_t turns[TURN];
    draw_table(WHITE, whole);
    for (int i = 0; i < TURN; i++) memcpy(&turns[i], whole + i, 8);
    uint64_t *buffer = VirtualAlloc(NULL, LOOK, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    MEMORY_BASIC_INFORMATION m, stack;
    int added = 0;
    if (!buffer || !VirtualQuery(&m, &stack, sizeof stack)) return 0;
    for (uint8_t *p = NULL; VirtualQuery(p, &m, sizeof m) == sizeof m; p = (uint8_t *)m.BaseAddress + m.RegionSize) {
        /* ordinary memory that can be written: no program, no graphics memory (write-combined, very slow to read) */
        if (m.State != MEM_COMMIT || m.Type == MEM_IMAGE || (m.Protect != PAGE_READWRITE && m.Protect != PAGE_EXECUTE_READWRITE) ||
            m.AllocationBase == buffer || m.AllocationBase == stack.AllocationBase) continue;
        for (uint64_t done = 0; done < m.RegionSize; done += LOOK) {
            SIZE_T want = m.RegionSize - done < LOOK ? m.RegionSize - done : LOOK, got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), (uint8_t *)m.BaseAddress + done, buffer, want, &got)) continue;
            for (SIZE_T i = 0; i < got / 8; i++) {
                if (!buffer[i] || buffer[i] & 0xE0E0E0E0E0E0E0E0ull) continue;
                for (int k = 0; k < TURN; k++) {
                    if (buffer[i] != turns[k]) continue;
                    uint64_t at = (uint64_t)(uintptr_t)m.BaseAddress + done + 8 * i - k;
                    uint8_t now[DRAW];
                    int known = in_our_files(at) || g_place_count == PLACES;
                    for (int j = 0; j < g_place_count; j++) known |= g_places[j] == at;
                    if (!known && peek(at, now, DRAW) && !memcmp(now, whole, DRAW)) g_places[g_place_count++] = at, added++;
                }
            }
        }
    }
    VirtualFree(buffer, 0, MEM_RELEASE);
    return added;
}

/* Fills the tables found for the colour `to`, each checked again (as the recipe has it, or as last filled); a place that
 * no longer holds one is forgotten. How many took it. */
static int paint_rims(int was, int to) {
    uint8_t whole[DRAW], last[DRAW], next[DRAW], now[DRAW];
    draw_table(WHITE, whole);
    draw_table(was, last);
    draw_table(to, next);
    int n = 0;
    for (int i = 0; i < g_place_count; i++) {
        SIZE_T put = 0;
        if (!peek(g_places[i], now, DRAW) || (memcmp(now, whole, DRAW) && memcmp(now, last, DRAW))) continue;
        if (WriteProcessMemory(GetCurrentProcess(), (void *)(uintptr_t)g_places[i], next, DRAW, &put) && put == DRAW) g_places[n++] = g_places[i];
    }
    g_place_count = n;
    return n;
}

static int kept_colour(void) {
    char word[32] = "";
    FILE *f = _wfopen(g_colour_file, L"r");
    if (!f) return WHITE;
    if (!fgets(word, sizeof word, f)) word[0] = 0;
    fclose(f);
    word[strcspn(word, "\r\n")] = 0;
    for (int i = 0; i < COLOURS; i++)
        if (!_stricmp(word, k_colours[i])) return i;
    return WHITE;
}

static void keep_colour(int colour) {
    FILE *f = _wfopen(g_colour_file, L"w");
    if (!f) return;
    fprintf(f, "%s\n", k_colours[colour]);
    fclose(f);
}

static int pressed(int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; }

static int ours_in_front(void) {
    DWORD pid = 0;
    HWND w = GetForegroundWindow();
    return w && GetWindowThreadProcessId(w, &pid) && pid == GetCurrentProcessId();
}

static DWORD WINAPI watch_colour(LPVOID unused) {
    (void)unused;
    int colour = kept_colour(), was = WHITE, held = 0;
    ULONGLONG looked = 0;
    say("rims: %s, kept from last time", k_colours[colour]);
    for (;;) {
        Sleep(30);
        int down = pressed('J') && pressed(VK_CONTROL) && ours_in_front(), asked = down && !held;
        held = down;
        if (asked) {
            colour = (colour + (pressed(VK_SHIFT) ? COLOURS - 1 : 1)) % COLOURS;
            keep_colour(colour);
        }
        /* without a key, the sheets are only followed when they have to say something else than what was installed */
        if (!asked && (colour == WHITE || !g_sheet_read || GetTickCount64() - looked < 8000)) continue;
        int n = g_sheet_read ? 0 : paint_rims(was, colour);
        if (!n) {
            ULONGLONG start = GetTickCount64();
            InterlockedExchange(&g_sheet_read, 0);
            int added = find_tables();
            n = paint_rims(was, colour);
            looked = GetTickCount64();
            say("rims: looked through memory in %llu ms, %d new place(s)", (unsigned long long)(looked - start), added);
        }
        was = colour;
        say("rims: %s, put in %d place(s)", k_colours[colour], n);
        if (!asked) continue;
        if (n) Beep(colour == WHITE ? 800 : 1200, colour == WHITE ? 160 : 70); /* longer and lower: white again */
        else Beep(250, 400);                                                     /* not found */
    }
    return 0;
}

static void start_colour(void) {
    for (int i = 0; i < g_patch_count; i++)
        if (!_wcsicmp(g_patches[i].name, L"peugeot205_fiches.carpatch")) {
            g_sheets = &g_patches[i];
            HANDLE t = CreateThread(NULL, 0, watch_colour, NULL, 0, NULL);
            if (t) {
                SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
                CloseHandle(t);
            }
            return;
        }
}

static void start_watch(void *base) {
    /* start_colour(); the game does not take the wheel colour of a car made from its recipes: off, the rims are white in the sheets */
    for (int i = 0; i < g_patch_count; i++)
        if (!_wcsicmp(g_patches[i].name, L"peugeot205_modele.carpatch")) {
            HANDLE t = CreateThread(NULL, 0, watch_car, base, 0, NULL);
            if (t) CloseHandle(t);
            return;
        }
}

/* ---- DirectStorage ----
 *
 * The launcher asks for its factory once, before any read: DStorageGetFactory is followed from the moment the library is
 * loaded, and there the .carpatch files are opened and IDStorageQueue::EnqueueRequest is replaced in the queues' class.
 * (That this is the place to look: found by players of Larp More Better 0.9.) Offsets and slots are those of dstorage.h. */
typedef struct { void **vt; } Com;
#define SLOT(o, i, type) ((type)((Com *)(o))->vt[i])
typedef HRESULT(WINAPI *QueryFn)(void *, const GUID *, void **);
typedef ULONG(WINAPI *ReleaseFn)(void *);
typedef HRESULT(WINAPI *FactoryFn)(const GUID *, void **);
typedef HRESULT(WINAPI *CreateQueueFn)(void *, const void *, const GUID *, void **);
typedef HRESULT(WINAPI *OpenFileFn)(void *, const wchar_t *, const GUID *, void **);
typedef HRESULT(WINAPI *FileInfoFn)(void *, BY_HANDLE_FILE_INFORMATION *);
typedef struct {
    uint8_t compression, zero[7];
    uint64_t types; /* bit 0: the source (0: a file); bits 1 to 7: the destination (0: memory) */
    void *file;
    uint64_t offset;
    uint32_t size, pad;
    uint8_t *to; /* for a destination in memory */
    uint32_t to_size, pad2;
    uint8_t rest[24];
    uint32_t whole, pad3; /* once decompressed */
    uint64_t tag;
    const char *name;
} Request; /* DSTORAGE_REQUEST */
typedef char request_is_104_bytes[sizeof(Request) == 104 && offsetof(Request, to) == 40 && offsetof(Request, whole) == 80 ? 1 : -1];
typedef void(WINAPI *EnqueueFn)(void *, const Request *);

static const GUID k_factory = {0x6924ea0c, 0xc3cd, 0x4826, {0xb1, 0x0a, 0xf6, 0x4f, 0x4e, 0xd9, 0x27, 0xc1}};
static const GUID k_file = {0x5de95e7b, 0x955a, 0x4868, {0xa7, 0x3c, 0x24, 0x3b, 0x29, 0xf4, 0xb8, 0xda}};
static const GUID k_queues[4] = {{0xcfdbd83f, 0x9e06, 0x4fda, {0x8e, 0xa5, 0x69, 0x04, 0x21, 0x37, 0xf4, 0x9b}},
                                 {0xdd2f482c, 0x5eff, 0x41e8, {0x9c, 0x9e, 0xd2, 0x37, 0x4b, 0x27, 0x81, 0x28}},
                                 {0xb1c9d643, 0x3a49, 0x44a2, {0xb4, 0x6f, 0x65, 0x36, 0x49, 0x47, 0x0d, 0x18}},
                                 {0xdeb54c52, 0xeca8, 0x46b3, {0x82, 0xa7, 0x03, 0x1b, 0x72, 0x26, 0x26, 0x53}}};
static FactoryFn g_factory;
static struct { void **vt; EnqueueFn real; } g_queues[4];
static volatile LONG g_queue_count, g_streaming, g_given, g_missed;

/* The archive behind a file of DirectStorage, opened once more for the check: found again by its number on its volume. */
static HANDLE open_again(const BY_HANDLE_FILE_INFORMATION *i) {
    wchar_t volume[MAX_PATH];
    HANDLE found = INVALID_HANDLE_VALUE, all = FindFirstVolumeW(volume, MAX_PATH);
    if (all == INVALID_HANDLE_VALUE) return found;
    do {
        DWORD serial = 0;
        if (!GetVolumeInformationW(volume, NULL, 0, &serial, NULL, NULL, NULL, 0) || serial != i->dwVolumeSerialNumber) continue;
        HANDLE root = CreateFileW(volume, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (root == INVALID_HANDLE_VALUE) continue;
        FILE_ID_DESCRIPTOR id = {sizeof id, FileIdType};
        id.FileId.HighPart = (LONG)i->nFileIndexHigh;
        id.FileId.LowPart = i->nFileIndexLow;
        found = OpenFileById(root, &id, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, 0);
        CloseHandle(root);
    } while (found == INVALID_HANDLE_VALUE && FindNextVolumeW(all, volume, MAX_PATH));
    FindVolumeClose(all);
    return found;
}

static int usable_streamed(const BY_HANDLE_FILE_INFORMATION *i, Patch *p) {
    if (p->state) return p->state == 1;
    HANDLE h = open_again(i);
    int ok = usable(h, p); /* a handle that is none: "cannot be checked" */
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return ok;
}

/* Sends on what the request asks for, patched; 0 when nothing of it is (or can be). */
static int redirect(void *queue, const Request *q, EnqueueFn real) {
    uint64_t at = q->offset, end = at + q->size;
    if (q->types & 1 || !q->file || !q->size || at >= g_last || end <= g_first) return 0;
    Part *mine[16];
    BY_HANDLE_FILE_INFORMATION info;
    uint64_t size = 0;
    int n = 0, whole = -1;
    EACH_MEETING(i, at, end) {
        Part *r = &g_parts[i];
        if (at >= r->offset + r->new_length || end <= r->offset || !answers(r, at)) continue;
        if (!size) { /* asked each time: a file's address may be used again for another */
            if (FAILED(SLOT(q->file, 4, FileInfoFn)(q->file, &info))) return 0;
            size = (uint64_t)info.nFileSizeHigh << 32 | info.nFileSizeLow;
        }
        if (size != r->patch->archive_size || !r->patch->streamed || !usable_streamed(&info, r->patch)) continue;
        if (n == 16) return 0;
        whole = at >= r->offset && end <= r->offset + r->new_length ? n : -1; /* the last one that answers wins */
        mine[n++] = r;
    }
    if (!n) return 0;
    Request p = *q;
    if (whole == n - 1) {
        Part *r = mine[whole];
        p.file = r->patch->streamed;
        p.offset = (uint64_t)(r->new_bytes - r->patch->data) + (at - r->offset);
        real(queue, &p);
        if (InterlockedIncrement(&r->hits) == 1 && InterlockedIncrement(&g_told) <= 200)
            say("%ls: part %d streamed (%u bytes at +%llu)", r->patch->name, (int)(r - g_parts) - r->patch->first, q->size, (unsigned long long)(at - r->offset));
        return 1;
    }
    if (q->compression || (q->types >> 1 & 0x7F) || q->to_size != q->size || (q->whole && q->whole != q->size)) {
        if (InterlockedIncrement(&g_missed) <= 8)
            say("a streamed read only partly patched was left alone (%u bytes at %llu, compression %u)", q->size, (unsigned long long)at, q->compression);
        return 0;
    }
    /* plain bytes: in pieces, each from the last part that has it, or from the archive */
    while (at < end) {
        Part *r = NULL;
        uint64_t to = end;
        for (int i = 0; i < n; i++) {
            if (mine[i]->offset > at) to = min(to, mine[i]->offset);
            else if (at < mine[i]->offset + mine[i]->new_length) r = mine[i], to = min(to, mine[i]->offset + mine[i]->new_length);
        }
        p.file = r ? r->patch->streamed : q->file;
        p.offset = r ? (uint64_t)(r->new_bytes - r->patch->data) + (at - r->offset) : at;
        p.to = q->to + (at - q->offset);
        p.size = p.to_size = (uint32_t)(to - at);
        p.whole = q->whole ? p.size : 0;
        real(queue, &p);
        at = to;
    }
    return 1;
}

static void WINAPI enqueue_hook(void *queue, const Request *q) {
    EnqueueFn real = g_queues[0].real;
    for (LONG i = 0; i < g_queue_count; i++)
        if (g_queues[i].vt == ((Com *)queue)->vt) real = g_queues[i].real;
    DWORD error = GetLastError();
    int done = q && redirect(queue, q, real);
    SetLastError(error);
    if (!done) real(queue, q);
    else InterlockedIncrement(&g_given);
}

typedef BOOL(WINAPI *ReadFileFn)(HANDLE, void *, DWORD, DWORD *, OVERLAPPED *);
static ReadFileFn g_read_file;
static BOOL WINAPI not_ours(HANDLE file, void *buffer, DWORD length, DWORD *got, OVERLAPPED *o) {
    t_not_ours++;
    BOOL ok = g_read_file(file, buffer, length, got, o);
    t_not_ours--;
    return ok;
}

static void *replace_import(HMODULE module, const char *library, const char *name, void *with);

/* Before the launcher has the factory in hand. */
static void start_streaming(void *any) {
    void *factory = NULL, *queue = NULL;
    if (FAILED(SLOT(any, 0, QueryFn)(any, &k_factory, &factory))) return;
    /* its own reads of the archives, in blocks of its choosing, are left as they are */
    HMODULE core = GetModuleHandleW(L"dstoragecore.dll");
    if (core) g_read_file = (ReadFileFn)replace_import(core, NULL, "ReadFile", (void *)not_ours);
    int opened = 0;
    for (int i = 0; i < g_patch_count; i++) {
        HRESULT hr = SLOT(factory, 4, OpenFileFn)(factory, g_patches[i].path, &k_file, &g_patches[i].streamed);
        if (SUCCEEDED(hr) && g_patches[i].streamed) opened++;
        else {
            g_patches[i].streamed = NULL;
            say("%ls: DirectStorage cannot open it (0x%08lX)", g_patches[i].name, hr);
        }
    }
    /* a queue of ours, only for the table of functions of its class */
    struct { uint64_t source; uint16_t capacity; int8_t priority; const char *name; void *device; } d = {0, 128, 0, NULL, NULL};
    HRESULT hr = SLOT(factory, 3, CreateQueueFn)(factory, &d, &k_queues[0], &queue);
    for (int i = 0; SUCCEEDED(hr) && queue && i < 4; i++) {
        void *q = NULL;
        if (FAILED(SLOT(queue, 0, QueryFn)(queue, &k_queues[i], &q)) || !q) continue;
        void **vt = ((Com *)q)->vt;
        int known = 0;
        for (LONG k = 0; k < g_queue_count; k++) known |= g_queues[k].vt == vt;
        DWORD old;
        if (!known && VirtualProtect(&vt[3], sizeof *vt, PAGE_READWRITE, &old)) {
            g_queues[g_queue_count].vt = vt;
            g_queues[g_queue_count].real = (EnqueueFn)vt[3];
            InterlockedIncrement(&g_queue_count);
            InterlockedExchangePointer(&vt[3], (void *)enqueue_hook);
            VirtualProtect(&vt[3], sizeof *vt, old, &old);
        }
        SLOT(q, 2, ReleaseFn)(q);
    }
    if (queue) SLOT(queue, 2, ReleaseFn)(queue);
    SLOT(factory, 2, ReleaseFn)(factory);
    say("DirectStorage followed: %s (%d of %d patches open)", g_queue_count ? "yes" : "NO", opened, g_patch_count);
}

static HRESULT WINAPI factory_hook(const GUID *iid, void **out) {
    HRESULT hr = g_factory(iid, out);
    if (SUCCEEDED(hr) && out && *out && !InterlockedExchange(&g_streaming, 1)) start_streaming(*out);
    return hr;
}

/* Makes the library's export lead to factory_hook. Only touches memory: may be called while it is being loaded. */
static void follow_factory(uint8_t *base) {
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;
    if (!rva || g_factory) return;
    IMAGE_EXPORT_DIRECTORY *x = (IMAGE_EXPORT_DIRECTORY *)(base + rva);
    DWORD *names = (DWORD *)(base + x->AddressOfNames), *functions = (DWORD *)(base + x->AddressOfFunctions);
    WORD *numbers = (WORD *)(base + x->AddressOfNameOrdinals);
    for (DWORD i = 0; i < x->NumberOfNames; i++) {
        if (strcmp((char *)base + names[i], "DStorageGetFactory") != 0) continue;
        DWORD *slot = &functions[numbers[i]], old;
        /* an export is a distance from the library, below 4 GB: a jump to the hook, placed close after it */
        uint8_t *jump = NULL, *from = (uint8_t *)(((uintptr_t)base + nt->OptionalHeader.SizeOfImage + 0xFFFF) & ~(uintptr_t)0xFFFF);
        for (int k = 0; !jump && k < 0x7000; k++) jump = VirtualAlloc(from + ((uint64_t)k << 16), 16, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!jump) break;
        static const uint8_t code[6] = {0xFF, 0x25, 0, 0, 0, 0}; /* jmp [the next eight bytes] */
        void *to = (void *)factory_hook;
        memcpy(jump, code, 6);
        memcpy(jump + 6, &to, 8);
        if (!VirtualProtect(jump, 16, PAGE_EXECUTE_READ, &old) || !VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) break;
        g_factory = (FactoryFn)(void *)(base + *slot);
        InterlockedExchange((volatile LONG *)slot, (LONG)(uint32_t)(jump - base));
        VirtualProtect(slot, sizeof *slot, old, &old);
        return;
    }
    say("DirectStorage: cannot be followed");
}

/* DirectStorage was there before this mod: its factory may have been given already. */
static DWORD WINAPI late_streaming(LPVOID unused) {
    (void)unused;
    void *factory = NULL;
    if (GetModuleHandleW(L"dstoragecore.dll") && g_factory && SUCCEEDED(factory_hook(&k_factory, &factory)) && factory)
        SLOT(factory, 2, ReleaseFn)(factory);
    return 0;
}

typedef struct {
    ULONG flags;
    const UNICODE_STRING *full_name, *base_name;
    PVOID base;
    ULONG size;
} DllLoaded;

static volatile LONG g_game_found;

/* Turns the check off if the image at `base` is the game, told by the check itself: launchers give it other names, or none. */
static void try_game(uint8_t *base, int quiet) {
    MEMORY_BASIC_INFORMATION m;
    if (g_game_found || !VirtualQuery(base, &m, sizeof m) || !can_read(&m) || m.BaseAddress != base) return;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    if (m.RegionSize < 0x1000 || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 ||
        dos->e_lfanew + sizeof(IMAGE_NT_HEADERS) > m.RegionSize) return;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC ||
        nt->OptionalHeader.SizeOfImage < (64u << 20)) return;
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    if ((uint8_t *)(s + nt->FileHeader.NumberOfSections) > base + m.RegionSize) return;
    /* Hustler adds sections, and a mod may put the size of the game's own build back in the header: a section past that size
     * is fine as long as it lies in the same mapping. */
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        MEMORY_BASIC_INFORMATION e;
        if ((uint64_t)s[i].VirtualAddress + s[i].Misc.VirtualSize <= nt->OptionalHeader.SizeOfImage || !s[i].Misc.VirtualSize) continue;
        if (!VirtualQuery(base + s[i].VirtualAddress + s[i].Misc.VirtualSize - 1, &e, sizeof e) || e.AllocationBase != m.AllocationBase) return;
    }
    /* Windows' own files and the graphics driver's are never the game. Not GetModuleFileName: it may wait for a library
     * being loaded, whose notice waits for our lock */
    wchar_t file[MAX_PATH] = L"", *dir = file;
    if (m.Type == MEM_IMAGE && GetMappedFileNameW(GetCurrentProcess(), base, file, MAX_PATH)) {
        for (int k = 0; dir && k < 3; k++) dir = wcschr(dir + (k > 0), L'\\'); /* \Device\HarddiskVolume3\Windows */
        if (dir && !_wcsnicmp(dir, L"\\Windows\\", 9)) return;
    }
    signature_check_off(base, quiet);
    if (!g_unsigned_ok || InterlockedExchange(&g_game_found, 1)) return;
    start_watch(base);
}

/* Looks for a game that is in memory already: Bandaid and LMB map it before they load the mods, and it may not be a
 * library Windows knows of. (Idea and first version: sent by a player.) */
static void find_game(void) {
    MEMORY_BASIC_INFORMATION m;
    for (uint8_t *p = NULL; !g_game_found && VirtualQuery(p, &m, sizeof m) == sizeof m; p = (uint8_t *)m.BaseAddress + m.RegionSize)
        if (m.State == MEM_COMMIT && m.AllocationBase == m.BaseAddress) try_game((uint8_t *)m.BaseAddress, 1);
}

/* Larp (Vodka) and Bogdy (VIctory) map the game after the mods, as a library */
static VOID CALLBACK on_dll(ULONG reason, const DllLoaded *d, PVOID ctx) {
    (void)ctx;
    if (reason != 1) return;
    if (d->base_name && d->base_name->Buffer && d->base_name->Length == 24 && !_wcsnicmp(d->base_name->Buffer, L"dstorage.dll", 12)) {
        follow_factory(d->base);
        return;
    }
    if (g_game_found || d->size < (64u << 20)) return;
    int named = d->base_name && d->base_name->Buffer && d->base_name->Length >= 24 &&
                (!_wcsnicmp(d->base_name->Buffer, L"larp-image-", 11) || !_wcsnicmp(d->base_name->Buffer, L"bogdy-image-", 12));
    try_game(d->base, !named);
}

/* ---- startup ---- */

/* Puts `with` in `module`'s import table in place of `name` (of that library, or of any); what was there. */
static void *replace_import(HMODULE module, const char *library, const char *name, void *with) {
    uint8_t *base = (uint8_t *)module;
    if (!base) return NULL;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!rva) return NULL;
    for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + rva); d->Name; d++) {
        if ((library && _stricmp((char *)base + d->Name, library) != 0) || !d->OriginalFirstThunk) continue;
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + d->OriginalFirstThunk);
        IMAGE_THUNK_DATA *slots = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, slots++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME *by = (IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData);
            if (strcmp((char *)by->Name, name) != 0) continue;
            DWORD old;
            void **slot = (void **)&slots->u1.Function;
            if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) return NULL;
            void *was = InterlockedExchangePointer(slot, with);
            VirtualProtect(slot, sizeof *slot, old, &old);
            return was;
        }
    }
    return NULL;
}

/* Puts read_hook in `module`'s import table in place of ntdll's NtReadFile. */
static int watch_reads(HMODULE module) { return replace_import(module, "ntdll.dll", "NtReadFile", (void *)read_hook) != NULL; }

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(self);
    InitializeCriticalSection(&g_lock);
    wchar_t dir[MAX_PATH], path[MAX_PATH + 300];
    DWORD n = GetModuleFileNameW(self, dir, MAX_PATH);
    wchar_t *end = n && n < MAX_PATH ? wcsrchr(dir, L'\\') : NULL;
    if (!end) return TRUE;
    *end = 0;
    _snwprintf(path, MAX_PATH + 300, L"%ls\\carswap\\carswap.log", dir);
    g_log = _wfopen(path, L"w");
    _snwprintf(g_colour_file, MAX_PATH + 300, L"%ls\\carswap\\couleur_jantes.txt", dir);

    WIN32_FIND_DATAW fd;
    _snwprintf(path, MAX_PATH + 300, L"%ls\\carswap\\*.carpatch", dir);
    HANDLE find = FindFirstFileW(path, &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            _snwprintf(path, MAX_PATH + 300, L"%ls\\carswap\\%ls", dir, fd.cFileName);
            if (gives_way(dir, fd.cFileName)) say("%ls: not needed, another one holds these names", fd.cFileName);
            else load_patch(path, fd.cFileName);
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    if (!g_count) {
        say("no active car: nothing is changed");
        return TRUE;
    }
    make_index();
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    uint32_t flags = 0;
    for (int i = 0; i < g_patch_count; i++) flags |= g_patches[i].flags;
    g_read = (ReadFn)(void *)GetProcAddress(ntdll, "NtReadFile");
    if (!g_read) return TRUE;
    if (flags & NEEDS_UNSIGNED) find_game();
    typedef LONG(NTAPI * Register)(ULONG, VOID(CALLBACK *)(ULONG, const DllLoaded *, PVOID), PVOID, PVOID *);
    Register reg = (Register)(void *)GetProcAddress(ntdll, "LdrRegisterDllNotification");
    PVOID cookie;
    if (!reg || reg(0, on_dll, NULL, &cookie) != 0) say("the game's loading cannot be followed");
    HMODULE streaming = GetModuleHandleW(L"dstorage.dll");
    if (streaming) {
        follow_factory((uint8_t *)streaming);
        /* a program that names it in its own import table (CNF) was given its address before this mod could change the export */
        if (g_factory && replace_import(GetModuleHandleW(NULL), "dstorage.dll", "DStorageGetFactory", (void *)factory_hook))
            say("DirectStorage: followed from the program's own table");
        HANDLE t = CreateThread(NULL, 0, late_streaming, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
    int streamed = watch_reads(GetModuleHandleW(NULL)), tables = watch_reads(GetModuleHandleW(L"kernelbase.dll"));
    /* a launcher may keep its reading in a library of its own (Hustler: hustler_game.dll). Beside the program first, whether or
     * not the program reads too; and when nobody was found there, anywhere but in Windows and in the mods folder. */
    HMODULE all[1024];
    DWORD size = 0;
    wchar_t file[MAX_PATH], windows[MAX_PATH], home[MAX_PATH];
    UINT w = GetWindowsDirectoryW(windows, MAX_PATH);
    DWORD h = GetModuleFileNameW(NULL, home, MAX_PATH);
    while (h && home[h - 1] != L'\\') h--;
    size_t mods = wcslen(dir);
    if (w && w < MAX_PATH && h && EnumProcessModules(GetCurrentProcess(), all, sizeof all, &size))
        for (int beside = 1; beside >= 0; beside--)
            for (DWORD i = 0; i < size / sizeof *all && i < 1024 && (beside || !streamed); i++) {
                if (all[i] == self || all[i] == GetModuleHandleW(NULL) || !GetModuleFileNameW(all[i], file, MAX_PATH)) continue;
                if (!_wcsnicmp(file, windows, w) || !_wcsnicmp(file, dir, mods)) continue;
                if (beside && (_wcsnicmp(file, home, h) || wcschr(file + h, L'\\'))) continue;
                if (!watch_reads(all[i])) continue;
                streamed++;
                say("reads followed in %ls", file);
            }
    say("ready (streamed reads: %s, table reads: %s)", streamed ? "yes" : "NO", tables ? "yes" : "NO");
    return TRUE;
}
