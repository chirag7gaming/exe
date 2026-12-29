/* Tiny PE32 loader + x86 interpreter. Unknown things stop with a message. */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <time.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define MEM_SIZE  (16u << 20)
#define API_BASE  0xF0000000u   /* IAT entries point here */
#define MAX_API   256
enum { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };

static uint8_t mem[MEM_SIZE];
static uint32_t base, r[8], eip, at, last_error;
static int zf, napi;
static char api[MAX_API][64];

static _Noreturn void die(const char *fmt, ...) {
    va_list a; va_start(a, fmt);
    fprintf(stderr, "engine: "); vfprintf(stderr, fmt, a);
    fprintf(stderr, " (at 0x%08x)\n", at); exit(2);
}
#define HOT static inline __attribute__((always_inline))
HOT uint8_t *ptr(uint32_t addr, uint32_t len) {
    uint32_t off = addr - base;
    if (__builtin_expect(off >= MEM_SIZE || len > MEM_SIZE - off, 0)) die("bad memory access 0x%08x", addr);
    return mem + off;
}
/* assumes a little-endian host (ARM Android and x86 are) */
HOT uint32_t rd32(uint32_t a) { uint32_t v; memcpy(&v, ptr(a, 4), 4); return v; }
HOT void wr32(uint32_t a, uint32_t v) { memcpy(ptr(a, 4), &v, 4); }
static void push(uint32_t v) { r[ESP] -= 4; wr32(r[ESP], v); }
static uint32_t pop(void) { uint32_t v = rd32(r[ESP]); r[ESP] += 4; return v; }
HOT uint8_t f8(void) { return *ptr(eip++, 1); }
HOT uint32_t f32(void) { uint32_t v = rd32(eip); eip += 4; return v; }
static uint32_t s8(void) { return (uint32_t)(int32_t)(int8_t)f8(); }

typedef struct { int reg, rm, is_mem; uint32_t addr; } ModRM;
/* Thread block behind FS. Only the fields filled in load() are offered. */
static uint32_t teb; static int use_fs;
static uint32_t fs_addr(uint32_t off) {
    if (off != 0 && off != 4 && off != 8 && off != 0x18) die("FS:[0x%x] is not supported yet", off);
    return teb + off;
}
HOT ModRM modrm(void) {
    uint8_t b = f8(); int mod = b >> 6;
    ModRM m = { (b >> 3) & 7, b & 7, mod != 3, 0 };
    if (!m.is_mem) return m;
    if (m.rm == 4) {                       /* SIB byte */
        uint8_t s = f8(); int idx = (s >> 3) & 7, bs = s & 7;
        if (idx != 4) m.addr += r[idx] << (s >> 6);
        if (bs == 5 && mod == 0) m.addr += f32(); else m.addr += r[bs];
    } else if (m.rm == 5 && mod == 0) m.addr = f32();
    else m.addr = r[m.rm];
    if (mod == 1) m.addr += s8();
    if (mod == 2) m.addr += f32();
    if (use_fs) m.addr = fs_addr(m.addr);
    return m;
}
static uint32_t get(ModRM m) { return m.is_mem ? rd32(m.addr) : r[m.rm]; }

static int cf, sf, of;
static uint8_t pf_byte;
#define PARITY (!__builtin_parity(pf_byte))
#define SET_PF(x) (pf_byte = (x) ? 0 : 1)     /* 0 has even parity, 1 has odd */
HOT void result_flags(uint32_t v, int bits) {
    uint32_t mask = bits == 32 ? 0xFFFFFFFFu : (1u << bits) - 1;
    zf = (v & mask) == 0; sf = (v >> (bits - 1)) & 1; pf_byte = v & 0xFF;
}
/* 0 ADD, 1 OR, 2 ADC, 3 SBB, 4 AND, 5 SUB, 6 XOR, 7 CMP */
HOT uint32_t arith(int op, uint32_t a, uint32_t b, int bits) {
    uint32_t mask = bits == 32 ? 0xFFFFFFFFu : (1u << bits) - 1, top = 1u << (bits - 1), v;
    a &= mask; b &= mask;
    if (op == 0 || op == 2) {
        uint64_t wide = (uint64_t)a + b + (op == 2 ? cf : 0);
        v = (uint32_t)wide & mask; cf = wide > mask; of = (~(a ^ b) & (a ^ v) & top) != 0;
    } else if (op == 3 || op == 5 || op == 7) {
        uint64_t take = (uint64_t)b + (op == 3 ? cf : 0);
        v = (uint32_t)(a - take) & mask; cf = a < take; of = ((a ^ b) & (a ^ v) & top) != 0;
    } else {
        v = op == 1 ? a | b : op == 4 ? a & b : a ^ b; cf = of = 0;
    }
    result_flags(v, bits);
    return v;
}
/* the 16 x86 conditions, used by Jcc, SETcc and CMOVcc */
static int cond(int c) {
    int t;
    switch (c >> 1) {
    case 0: t = of; break;              case 1: t = cf; break;
    case 2: t = zf; break;              case 3: t = cf || zf; break;
    case 4: t = sf; break;              case 5: t = PARITY; break;
    case 6: t = sf != of; break;        default: t = zf || sf != of; break;
    }
    return (c & 1) ? !t : t;
}

/* ---- Windows API, real behaviour only ---- */
static uint32_t arg(int i) { return rd32(r[ESP] + 4 * i); }
/* ---- files: C:\ is the ./sandbox folder, nothing outside it ---- */
#define MAX_FILES 32
#define H_FILE 0x100u
static struct { int fd, access; } files[MAX_FILES];   /* fd is stored +1 */

static int file_slot(uint32_t h) {
    uint32_t i = h - H_FILE;
    return i < MAX_FILES && files[i].fd ? (int)i : -1;
}
static uint32_t refuse(const char *name, const char *why, uint32_t err) {
    fprintf(stderr, "[sandbox] refused %s: %s\n", name, why);
    last_error = err; return 0xFFFFFFFFu;
}
/* App mode (EXE_UI set): questions go out on stderr as lines starting with
   \001, answers come back on stdin as lines starting with \002. Other input
   that arrives meanwhile is kept for the program. */
static int ui;
static char stash[4096]; static size_t sn, sp;
static int next_byte(char *c) {
    if (sp < sn) { *c = stash[sp++]; return 1; }
    sp = sn = 0;
    return (int)read(0, c, 1);
}
static int reply(void) {
    char line[512], c; size_t n = 0;
    while (read(0, &c, 1) == 1) {
        if (n < sizeof line) line[n++] = c;
        if (c != '\n') continue;
        if (n > 1 && line[0] == 2) {
            if (line[1] == 'y' || line[1] == 'n' || line[1] == 'c') return line[1];
            n = 0; continue;                 /* a stray window event */
        }
        if (n <= sizeof stash - sn) { memcpy(stash + sn, line, n); sn += n; }
        n = 0;
    }
    return 0;
}
enum { ALLOW, ASK, BLOCK };
static int file_policy = ALLOW;

/* Asks on the terminal, not stdin, so the program's input is not eaten.
   No terminal or any answer but y means no. */
static int permitted(const char *name, int wr) {
    if (file_policy != ASK) return file_policy == ALLOW;
    if (ui) {
        fprintf(stderr, "\001ASK\t%c\t%s\n", wr ? 'W' : 'R', name);
        return reply() == 'y';
    }
    FILE *t = fopen("/dev/tty", "r+");
    if (!t) return 0;
    fprintf(t, "[ask] let the program %s %s ? (y/n) ", wr ? "WRITE" : "read", name);
    fflush(t);
    char line[16] = "";
    int ok = fgets(line, sizeof line, t) && (line[0] == 'y' || line[0] == 'Y');
    fclose(t);
    return ok;
}

/* Opens one path part at a time and never follows links.
   Names are case-sensitive here, unlike on Windows. */
static uint32_t open_file(const char *name, uint32_t access, uint32_t how) {
    char path[512]; const char *p = name; int i = 0;
    for (const char *c = name; *c; c++)          /* no terminal escape tricks */
        if ((unsigned char)*c < 32 || *c == 127) return refuse("(unprintable name)", "bad path", 123);
    while (i < MAX_FILES && files[i].fd) i++;
    if (i == MAX_FILES) return refuse(name, "too many open files", 4);
    if ((p[0] == 'C' || p[0] == 'c') && p[1] == ':') p += 2;
    else if (p[0] == '\\' || p[0] == '/' || strchr(p, ':')) return refuse(name, "only C: exists", 5);
    if (strlen(p) >= sizeof path || strchr(p, ':')) return refuse(name, "bad path", 123);
    strcpy(path, p);
    int rd = (access & 0x80000000u) != 0, wr = (access & 0x40000000u) != 0, fl;
    switch (how) {
    case 1: fl = O_CREAT | O_EXCL; break;  case 2: fl = O_CREAT | O_TRUNC; break;
    case 3: fl = 0; break;                 case 4: fl = O_CREAT; break;
    case 5: fl = O_TRUNC; break;           default: return refuse(name, "bad disposition", 87);
    }
    if (!wr && (fl & O_TRUNC)) return refuse(name, "truncate needs write access", 5);
    for (const char *c = path; *c; c += strcspn(c, "\\/"), c += *c != 0)
        if (strcspn(c, "\\/") == 2 && !strncmp(c, "..", 2)) return refuse(name, "'..' is not allowed", 5);
    if (!permitted(name, wr)) return refuse(name, "blocked by you", 5);
    const char *root = getenv("EXE_SANDBOX");       /* the app picks C: */
    if (!root || !*root) root = "sandbox";
    mkdir(root, 0700);
    int dir = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW), fd = -1;
    if (dir < 0) return refuse(name, "no sandbox folder", 3);
    char *save, *part = strtok_r(path, "\\/", &save);
    while (part) {
        char *next = strtok_r(NULL, "\\/", &save);
        if (!strcmp(part, "..")) { close(dir); return refuse(name, "'..' is not allowed", 5); }
        if (next) {
            int d = openat(dir, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
            close(dir); dir = d;
            if (dir < 0) return refuse(name, "folder not found", 3);
        } else fd = openat(dir, part, fl | (wr ? (rd ? O_RDWR : O_WRONLY) : O_RDONLY)
                           | O_NOFOLLOW | O_NONBLOCK, 0600);
        part = next;
    }
    int err = errno; close(dir);
    struct stat st;
    if (fd >= 0 && (fstat(fd, &st) || !S_ISREG(st.st_mode))) { close(fd); fd = -1; err = EACCES; }
    if (fd < 0) return refuse(name, strerror(err), err == ENOENT ? 2 : err == EEXIST ? 80 : 5);
    files[i].fd = fd + 1; files[i].access = (rd ? 1 : 0) | (wr ? 2 : 0);
    last_error = 0;
    fprintf(stderr, "[sandbox] opened %s (%s)\n", name, wr ? "write" : "read");
    return H_FILE + i;
}

/* One line per call. A terminal's Enter becomes CR LF, as on a Windows
   console. Piped input passes unchanged and ends with ERROR_BROKEN_PIPE. */
static uint32_t read_stdin(uint32_t h, uint32_t buf, uint32_t len, uint32_t got) {
    static int pending_lf;
    uint32_t n = 0; int tty = isatty(0); ssize_t k = 1; char c;
    if (got) wr32(got, 0);
    if (file_slot(h) >= 0) {
        int i = file_slot(h);
        if (!(files[i].access & 1)) { last_error = 5; return 0; }
        k = read(files[i].fd - 1, ptr(buf, len), len);
        if (k < 0) { last_error = 30; return 0; }
        if (got) wr32(got, (uint32_t)k);
        return 1;
    }
    if (h != 1) { last_error = 6; return 0; }
    if (pending_lf && len) { *ptr(buf, 1) = '\n'; n = 1; pending_lf = 0; }
    else while (n < len && (k = next_byte(&c)) == 1) {
        if (c == '\n' && tty) {
            *ptr(buf + n++, 1) = '\r';
            if (n < len) *ptr(buf + n++, 1) = '\n'; else pending_lf = 1;
            break;
        }
        *ptr(buf + n++, 1) = c;
        if (c == '\n') break;
    }
    if (k < 0) { last_error = 29; return 0; }
    if (!n && len && !tty) { last_error = 109; return 0; }
    if (got) wr32(got, n);
    return 1;
}
static const char *str(uint32_t a);
/* MessageBoxA, translated to the terminal. It waits for a real answer.
   Returns 0 (failure) if there is nobody to ask. */
static void show(FILE *t, const char *x) {      /* drop control characters */
    for (; *x; x++) fputc((unsigned char)*x >= 32 && *x != 127 ? *x : ' ', t);
}
static uint32_t message_box(uint32_t text, uint32_t title, uint32_t type) {
    int kind = type & 15;
    if (kind != 0 && kind != 1 && kind != 3 && kind != 4) die("unsupported MessageBox type %d", kind);
    if (ui) {
        fprintf(stderr, "\001BOX\t%d\t", kind);
        show(stderr, title ? str(title) : "Error"); fputc('\t', stderr);
        if (text) show(stderr, str(text));
        fputc('\n', stderr);
        int c = reply();
        if (!c) { last_error = 6; return 0; }
        return kind == 3 ? (c == 'y' ? 6 : c == 'n' ? 7 : 2) : kind == 0 ? 1 : kind == 1 ? (c == 'y' ? 1 : 2) : (c == 'y' ? 6 : 7);
    }
    FILE *t = fopen("/dev/tty", "r+");
    if (!t) { last_error = 6; return 0; }
    fputs("\n+-- ", t); show(t, title ? str(title) : "Error");
    fputs("\n| ", t); if (text) show(t, str(text));
    const char *ask = kind == 3 ? "[y] Yes  [n] No  [c] Cancel" : kind == 4 ? "[y] Yes  [n] No" : kind == 1 ? "[o] OK  [c] Cancel" : "[Enter] OK";
    uint32_t res = 0; char line[16];
    while (!res) {
        fprintf(t, "\n+-- %s: ", ask); fflush(t);
        if (!fgets(line, sizeof line, t)) break;
        char c = line[0] | 32;
        if (kind == 0) res = 1;
        else if (kind == 1) res = c == 'o' ? 1 : c == 'c' ? 2 : 0;
        else res = c == 'y' ? 6 : c == 'n' ? 7 : c == 'c' && kind == 3 ? 2 : 0;
    }
    fclose(t);
    return res;
}
/* ---- C runtime (msvcrt): cdecl, so the caller removes the arguments ---- */
#define SENTINEL 0xEFFFFFF0u
#define HEAP_LO (4u << 20)
#define HEAP_HI (12u << 20)
static void step(void);
static void call_api(int id);
static void run_until(uint32_t stop) {
    while (eip != stop) {
        if (eip >= API_BASE) {
            if (eip - API_BASE >= (uint32_t)napi) die("jump to nowhere");
            call_api(eip - API_BASE);
        } else step();
    }
}
/* run one of the program's own functions, then come back */
static void call_guest(uint32_t fn) {
    uint32_t keep = eip, sp = r[ESP];
    push(SENTINEL); eip = fn; run_until(SENTINEL);
    eip = keep; r[ESP] = sp;
}
/* first-fit heap; each block is [size | used bit][4 spare][data] */
static uint32_t heap(uint32_t n) {
    if (n > HEAP_HI - HEAP_LO) return 0;
    uint32_t need = ((n + 7) & ~7u) + 8, p = base + HEAP_LO;
    while (p < base + HEAP_HI) {
        uint32_t h = rd32(p), size = h & ~1u;
        if (!(h & 1)) {
            while (p + size < base + HEAP_HI && !(rd32(p + size) & 1)) size += rd32(p + size);
            if (size >= need) {
                if (size - need >= 16) { wr32(p + need, size - need); size = need; }
                wr32(p, size | 1); return p + 8;
            }
            wr32(p, size);
        }
        p += size;
    }
    return 0;
}
static void heap_free(uint32_t a) {
    if (!a) return;
    if (a < base + HEAP_LO + 8 || a >= base + HEAP_HI || !(rd32(a - 8) & 1)) die("bad free(0x%08x)", a);
    wr32(a - 8, rd32(a - 8) & ~1u);
}
static uint32_t dup_str(const char *s) {
    uint32_t n = strlen(s) + 1, a = heap(n);
    if (!a) die("out of memory");
    memcpy(ptr(a, n), s, n); return a;
}
static uint32_t errno_at, fmode_at, commode_at, iob_at, atexit_fn[64], exit_filter;
static int natexit;
static uint32_t rand_seed = 1;
static char prog_name[256];
/* streams: 0..2 are stdin, stdout, stderr (_iob); the rest come from fopen */
static struct { uint32_t at, handle; int binary; } streams[3 + MAX_FILES];
static int stream_of(uint32_t a) {
    for (int i = 0; i < 3 + MAX_FILES; i++) if (a && streams[i].at == a) return i;
    die("unknown FILE pointer 0x%08x", a); return 0;
}
static int stream_put(int s, const char *p, uint32_t n) {
    uint32_t h = streams[s].handle;
    for (uint32_t i = 0; i < n; i++) {
        char two[2] = { '\r', p[i] };                       /* text mode: \n -> \r\n */
        int nl = p[i] == '\n' && !streams[s].binary;
        const char *from = nl ? two : p + i; size_t len = nl ? 2 : 1;
        if (h == 2 || h == 3) { if (fwrite(from, 1, len, h == 2 || ui ? stdout : stderr) != len) return 0; }
        else if (file_slot(h) < 0 || !(files[file_slot(h)].access & 2)
                 || write(files[file_slot(h)].fd - 1, from, len) != (ssize_t)len) return 0;
    }
    fflush(NULL);
    return 1;
}
static int stream_get(int s) {                              /* one byte, or -1 */
    uint32_t h = streams[s].handle; char c; ssize_t k;
    do {
        if (h == 1) k = next_byte(&c);
        else if (file_slot(h) >= 0 && (files[file_slot(h)].access & 1)) k = read(files[file_slot(h)].fd - 1, &c, 1);
        else return -1;
    } while (k == 1 && c == '\r' && !streams[s].binary);
    return k == 1 ? (unsigned char)c : -1;
}
/* printf: integers, characters and strings; floating point is not done yet */
static uint32_t format(int s, const char *f, uint32_t va) {
    uint32_t total = 0;
    while (*f) {
        if (*f != '%') { if (!stream_put(s, f, 1)) return (uint32_t)-1; f++; total++; continue; }
        char spec[32] = "%", out[1100]; int k = 1, width = -1, prec = -1;
        f++;
        while (*f && strchr("-+ #0", *f) && k < 6) spec[k++] = *f++;
        if (*f == '*') { width = (int)rd32(va); va += 4; f++; } else if (*f >= '0' && *f <= '9') width = (int)strtol(f, (char **)&f, 10);
        if (*f == '.') { f++; if (*f == '*') { prec = (int)rd32(va); va += 4; f++; } else prec = (int)strtol(f, (char **)&f, 10); }
        while (*f == 'l' || *f == 'h') { if (f[0] == 'l' && f[1] == 'l') die("64-bit printf is not supported"); f++; }
        if (width > 512 || prec > 512 || width < -512) die("printf width too large");
        if (width != -1) k += snprintf(spec + k, sizeof spec - k, "%d", width);
        if (prec >= 0) k += snprintf(spec + k, sizeof spec - k, ".%d", prec);
        char c = *f++; spec[k] = c; spec[k + 1] = 0;
        int n;
        if (c == '%') n = snprintf(out, sizeof out, "%%");
        else if (c && strchr("diuxXoc", c)) { n = snprintf(out, sizeof out, spec, rd32(va)); va += 4; }
        else if (c == 's') {
            uint32_t a = rd32(va); va += 4;
            const char *x = a ? str(a) : "(null)";
            if (k == 1) { if (!stream_put(s, x, strlen(x))) return (uint32_t)-1; total += strlen(x); continue; }
            n = snprintf(out, sizeof out, spec, x);
        } else if (c && strchr("fFeEgG", c)) {
            double d; memcpy(&d, ptr(va, 8), 8); va += 8;
            n = snprintf(out, sizeof out, spec, d);
        } else die("unsupported printf format %%%c", c);
        if (n >= (int)sizeof out) die("printf field too long");
        if (!stream_put(s, out, n)) return (uint32_t)-1;
        total += n;
    }
    return total;
}
static void quit(int code) {
    while (natexit) call_guest(atexit_fn[--natexit]);
    fflush(NULL); exit(code);
}
static uint32_t c_fopen(const char *name, const char *mode) {
    int plus = strchr(mode, '+') != NULL, s = 3;
    uint32_t access, how;
    if (mode[0] == 'r') { access = 0x80000000u | (plus ? 0x40000000u : 0); how = 3; }
    else if (mode[0] == 'w') { access = 0x40000000u | (plus ? 0x80000000u : 0); how = 2; }
    else if (mode[0] == 'a') { access = 0x40000000u | (plus ? 0x80000000u : 0); how = 4; }
    else { wr32(errno_at, 22); return 0; }
    while (s < 3 + MAX_FILES && streams[s].at) s++;
    if (s == 3 + MAX_FILES) { wr32(errno_at, 24); return 0; }
    uint32_t h = open_file(name, access, how);
    if (h == 0xFFFFFFFFu) { wr32(errno_at, last_error == 2 || last_error == 3 ? 2 : 13); return 0; }
    if (mode[0] == 'a') fcntl(files[file_slot(h)].fd - 1, F_SETFL, O_APPEND);
    uint32_t a = heap(32);
    if (!a) die("out of memory");
    streams[s].at = a; streams[s].handle = h; streams[s].binary = strchr(mode, 'b') != NULL;
    return a;
}
static int crt(const char *n, uint32_t *out) {
    uint32_t a = 0, b = 0, c = 0, v = 0;
    if (!strcmp(n, "_initterm")) {
        for (a = arg(0), b = arg(1); a < b; a += 4) if (rd32(a)) call_guest(rd32(a));
    }
    else if (!strcmp(n, "__set_app_type") || !strcmp(n, "__setusermatherr")
             || !strcmp(n, "_lock") || !strcmp(n, "_unlock")) v = 0;   /* one thread */
    else if (!strcmp(n, "__p__fmode")) v = fmode_at;
    else if (!strcmp(n, "__p__commode")) v = commode_at;
    else if (!strcmp(n, "_errno")) v = errno_at;
    else if (!strcmp(n, "__p__acmdln")) {                 /* the command line: just the program */
        static uint32_t at_;
        if (!at_) { at_ = heap(4); wr32(at_, dup_str(prog_name)); }
        v = at_;
    }
    else if (!strcmp(n, "_ismbblead")) v = 0;
    else if (!strcmp(n, "_ismbcspace")) v = arg(0) == ' ' || (arg(0) >= 9 && arg(0) <= 13);
    else if (!strcmp(n, "__getmainargs")) {
        uint32_t argv = heap(8), env = heap(4);
        wr32(argv, dup_str(prog_name)); wr32(argv + 4, 0); wr32(env, 0);
        wr32(arg(0), 1); wr32(arg(1), argv); wr32(arg(2), env);
    }
    else if (!strcmp(n, "_onexit")) { if (natexit < 64) v = atexit_fn[natexit++] = arg(0); }
    else if (!strcmp(n, "signal")) v = 0;               /* no signals are ever raised */
    else if (!strcmp(n, "_cexit")) { while (natexit) call_guest(atexit_fn[--natexit]); fflush(NULL); }
    else if (!strcmp(n, "exit")) quit((int)arg(0));
    else if (!strcmp(n, "_amsg_exit")) die("C runtime error %u", arg(0));
    else if (!strcmp(n, "abort")) die("the program called abort()");
    else if (!strcmp(n, "malloc")) v = heap(arg(0));
    else if (!strcmp(n, "calloc")) {
        uint64_t t = (uint64_t)arg(0) * arg(1);
        if (t <= HEAP_HI && (v = heap(t)) && t) memset(ptr(v, t), 0, t);
    }
    else if (!strcmp(n, "free")) heap_free(arg(0));
    else if (!strcmp(n, "memcpy")) { a = arg(0); if (arg(2)) memmove(ptr(a, arg(2)), ptr(arg(1), arg(2)), arg(2)); v = a; }
    else if (!strcmp(n, "memset")) { a = arg(0); if (arg(2)) memset(ptr(a, arg(2)), arg(1), arg(2)); v = a; }
    else if (!strcmp(n, "strlen")) v = strlen(str(arg(0)));
    else if (!strcmp(n, "strcspn")) v = strcspn(str(arg(0)), str(arg(1)));
    else if (!strcmp(n, "strchr")) {
        const char *s = str(arg(0)), *p = strchr(s, (int)arg(1)); v = p ? arg(0) + (p - s) : 0;
    }
    else if (!strcmp(n, "strncmp")) {
        for (a = arg(0), b = arg(1), c = arg(2); c; a++, b++, c--) {
            int d = *ptr(a, 1) - *ptr(b, 1);
            if (d || !*ptr(a, 1)) { v = d < 0 ? (uint32_t)-1 : d > 0; break; }
        }
    }
    else if (!strcmp(n, "srand")) rand_seed = arg(0);
    else if (!strcmp(n, "rand")) { rand_seed = rand_seed * 214013u + 2531011u; v = (rand_seed >> 16) & 0x7FFF; }
    else if (!strcmp(n, "atoi")) v = (uint32_t)strtol(str(arg(0)), NULL, 10);
    else if (!strcmp(n, "wcslen")) { for (a = arg(0); *ptr(a, 1) || *ptr(a + 1, 1); a += 2) v++; }
    else if (!strcmp(n, "fopen")) v = c_fopen(str(arg(0)), str(arg(1)));
    else if (!strcmp(n, "fclose")) {
        int s = stream_of(arg(0));
        if (s >= 3) { int i = file_slot(streams[s].handle); if (i >= 0) { close(files[i].fd - 1); files[i].fd = 0; }
                      heap_free(streams[s].at); streams[s].at = 0; }
    }
    else if (!strcmp(n, "fflush")) v = fflush(NULL) ? (uint32_t)-1 : 0;
    else if (!strcmp(n, "fputc")) { char ch = arg(0); v = stream_put(stream_of(arg(1)), &ch, 1) ? (uint8_t)ch : (uint32_t)-1; }
    else if (!strcmp(n, "fwrite")) {
        uint64_t t = (uint64_t)arg(1) * arg(2);
        if (t > MEM_SIZE) die("fwrite too large");
        v = !t || stream_put(stream_of(arg(3)), (char *)ptr(arg(0), t), t) ? arg(2) : 0;
    }
    else if (!strcmp(n, "puts")) { const char *s = str(arg(0)); v = stream_put(1, s, strlen(s)) && stream_put(1, "\n", 1) ? 0 : (uint32_t)-1; }
    else if (!strcmp(n, "fgets")) {
        int s = stream_of(arg(2)), ch = 0, len = (int)arg(1), i = 0;
        a = arg(0);
        while (i < len - 1 && ch != '\n' && (ch = stream_get(s)) >= 0) *ptr(a + i++, 1) = ch;
        if (i) { *ptr(a + i, 1) = 0; v = a; }
    }
    else if (!strcmp(n, "fprintf")) v = format(stream_of(arg(0)), str(arg(1)), r[ESP] + 8);
    else if (!strcmp(n, "vfprintf")) v = format(stream_of(arg(0)), str(arg(1)), arg(2));
    else if (!strcmp(n, "strerror")) v = dup_str(strerror((int)arg(0)));
    else if (!strcmp(n, "perror")) {
        const char *s = str(arg(0)), *e = strerror((int)rd32(errno_at));
        stream_put(2, s, strlen(s)); stream_put(2, ": ", 2); stream_put(2, e, strlen(e)); stream_put(2, "\n", 1);
    }
    else if (!strcmp(n, "setlocale")) {
        a = arg(1);
        if (!a || !*str(a) || !strcmp(str(a), "C")) v = dup_str("C");
    }
    else if (!strcmp(n, "localeconv")) {
        v = heap(48); b = dup_str("."); c = dup_str("");
        for (a = 0; a < 10; a++) wr32(v + 4 * a, a ? c : b);
        memset(ptr(v + 40, 8), 127, 8);
    }
    else return 0;
    *out = v; return 1;
}
/* some imports are variables, not functions */
static uint32_t data_import(const char *n) {
    if (!strcmp(n, "_iob")) return iob_at;
    if (!strcmp(n, "__initenv")) { uint32_t a = heap(4); wr32(a, 0); return a; }
    if (!strcmp(n, "__mb_cur_max")) { uint32_t a = heap(4); wr32(a, 1); return a; }
    return 0;
}
static void crt_init(void) {
    wr32(base + HEAP_LO, HEAP_HI - HEAP_LO);
    errno_at = heap(4); fmode_at = heap(4); commode_at = heap(4); iob_at = heap(96);
    wr32(errno_at, 0); wr32(fmode_at, 0); wr32(commode_at, 0);
    for (int i = 0; i < 3; i++) { streams[i].at = iob_at + 32 * i; streams[i].handle = i + 1; }
}

/* ---- router: requests to open things are handed to the app ---- */
static unsigned calls[MAX_API];
static void report(void) {
    for (int i = 0; i < napi; i++)
        if (calls[i]) fprintf(stderr, "\001CALL\t%s\t%u\n", api[i], calls[i]);
}
static int has_end(const char *s, const char *end) {
    size_t a = strlen(s), b = strlen(end);
    return a >= b && !strcasecmp(s + a - b, end);
}
static void unquote(char *out, size_t size, const char *s, size_t n) {
    if (n && *s == '"') { s++; n--; if (n && s[n - 1] == '"') n--; }
    if (n >= size) die("command line too long");
    memcpy(out, s, n); out[n] = 0;
}
static int is_notepad(const char *p) {
    const char *leaf = strrchr(p, '\\'); leaf = leaf ? leaf + 1 : p;
    return !strcasecmp(leaf, "notepad") || !strcasecmp(leaf, "notepad.exe");
}
/* 33 = handed over, 2 = not found, 5 = refused */
static uint32_t open_in_app(const char *kind, const char *path) {
    if (!ui) return 2;                            /* no screens in a terminal */
    if (*path) {
        uint32_t h = open_file(path, 0x80000000u, 3);   /* sandbox rules and your policy apply */
        if (h == 0xFFFFFFFFu) return last_error == 2 ? 2 : 5;
        int i = file_slot(h);
        if (i >= 0) { close(files[i].fd - 1); files[i].fd = 0; }
    }
    fprintf(stderr, "\001OPEN\t%s\t%s\n", kind, path);
    return 33;
}
static uint32_t win_exec(const char *cmd) {
    char prog[512], rest[512];
    size_t n = *cmd == '"' ? strcspn(cmd + 1, "\"") + 2 : strcspn(cmd, " ");
    if (n > strlen(cmd)) n = strlen(cmd);
    unquote(prog, sizeof prog, cmd, n);
    const char *a = cmd + n + strspn(cmd + n, " ");
    unquote(rest, sizeof rest, a, strlen(a));
    return is_notepad(prog) ? open_in_app("note", rest) : 2;
}
static uint32_t shell_open(const char *file, const char *params) {
    for (const char *c = file; *c; c++) if ((unsigned char)*c < 32) return 2;
    if (!strncasecmp(file, "http://", 7) || !strncasecmp(file, "https://", 8) || !strncasecmp(file, "mailto:", 7)) {
        if (!ui) return 2;
        fprintf(stderr, "\001URL\t%s\n", file);   /* the app asks before opening */
        return 33;
    }
    if (is_notepad(file)) { char p[512]; unquote(p, sizeof p, params, strlen(params)); return open_in_app("note", p); }
    if (has_end(file, ".htm") || has_end(file, ".html")) return open_in_app("html", file);
    if (has_end(file, ".txt")) return open_in_app("note", file);
    return 31;                                    /* no program for this type */
}

/* ---- windows: the app draws them, the engine keeps the Windows behaviour ---- */
#define MAX_WIN 64
#define H_WIN 0x10000u
static struct { int used, kind, visible, dirty, erase, w, h, x, y; uint32_t style, checked, parent, proc, id, bg, brush, pen, fg, bk; int bkmode; char *text; } wins[MAX_WIN];
#define H_DC 0x20000u
#define H_OBJ 0x30000u
#define H_STOCK 0x40000u
#define BEIGE 0xD8E9ECu                       /* colours are 0x00BBGGRR */
static struct { int used, pen; uint32_t color; } objs[64];
static uint32_t class_bg[16];
/* colour of a brush or pen; -1 means draw nothing */
static int32_t color_of(uint32_t h) {
    if (h - H_OBJ < 64 && objs[h - H_OBJ].used) return (int32_t)objs[h - H_OBJ].color;
    switch (h - H_STOCK) {
    case 0: case 6: return 0xFFFFFF;  case 1: return 0xC0C0C0;  case 2: return 0x808080;
    case 3: return 0x404040;          case 4: case 7: return 0; default: return -1;
    }
}
static uint32_t make_object(int pen, uint32_t color) {
    for (int i = 0; i < 64; i++) if (!objs[i].used) { objs[i].used = 1; objs[i].pen = pen; objs[i].color = color & 0xFFFFFF; return H_OBJ + i; }
    last_error = 8; return 0;
}
static uint32_t background(uint32_t v) {       /* hbrBackground: a system colour or a brush */
    if (v == 6) return 0xFFFFFF;
    if (v >= H_OBJ) return (uint32_t)color_of(v);
    return BEIGE;
}
static void draw(int i, const char *op, int a, int b, int c, int d, int32_t fill, int32_t line) {
    fprintf(stderr, "\001DRAW\t%u\t%s\t%d\t%d\t%d\t%d\t%d\t%d\n", H_WIN + i, op, a, b, c, d, fill, line);
}
static void set_check(int i, int on) {
    wins[i].checked = on != 0;
    fprintf(stderr, "\001WIN\tcheck\t%u\t%d\n", H_WIN + i, on != 0);
}
static void set_text(int i, const char *t) {
    free(wins[i].text); wins[i].text = strdup(t);
    fprintf(stderr, "\001WIN\thex\t%u\t", H_WIN + i);
    for (; *t; t++) if (*t != '\r') fprintf(stderr, "%02x", (unsigned char)*t);
    fputc('\n', stderr);
}
static struct { char name[64]; uint32_t proc; } classes[16];
static struct { uint32_t h, msg, wp, lp, ch; } queue[32];
static uint32_t pending_char;                 /* what TranslateMessage will post */
static struct { uint32_t h, id, ms; int64_t due; } timers[8];
static int64_t now_ms(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
/* menus are built by the program, then sent to the app when attached */
#define H_MENU 0x50000u
static struct { int used; char title[48]; } popups[16];
static struct { int menu; uint32_t id; char text[48]; } items[96];
static int npop, nitem;
static int nclass, qlen, quitting;
static uint32_t quit_code;
static int win_index(uint32_t h) {
    uint32_t i = h - H_WIN;
    return i < MAX_WIN && wins[i].used ? (int)i : -1;
}
static uint32_t send_message(uint32_t h, uint32_t msg, uint32_t wp, uint32_t lp) {
    int i = win_index(h);
    if (i < 0 || !wins[i].proc) return 0;
    uint32_t sp = r[ESP];
    push(lp); push(wp); push(msg); push(h);
    call_guest(wins[i].proc);
    r[ESP] = sp;
    return r[EAX];
}
static void post(uint32_t h, uint32_t msg, uint32_t wp, uint32_t lp) {
    if (qlen == 32) return;
    queue[qlen].ch = 0; queue[qlen].h = h; queue[qlen].msg = msg; queue[qlen].wp = wp; queue[qlen++].lp = lp;
}
static void destroy(uint32_t h) {
    int i = win_index(h);
    if (i < 0) return;
    send_message(h, 2 /* WM_DESTROY */, 0, 0);
    free(wins[i].text); wins[i].text = NULL;
    for (int k = 0; k < MAX_WIN; k++) if (wins[k].used && wins[k].parent == h) destroy(H_WIN + k);
    wins[i].used = 0;
    for (int k = 0; k < 8; k++) if (timers[k].h == h) timers[k].h = 0;
    fprintf(stderr, "\001WIN\tdel\t%u\n", H_WIN + i);
}
static uint32_t register_class(uint32_t proc, uint32_t name, uint32_t bg) {
    if (nclass == 16) { last_error = 8; return 0; }
    snprintf(classes[nclass].name, 64, "%s", str(name));
    classes[nclass].proc = proc; class_bg[nclass] = background(bg);
    return 0xC000 + nclass++;
}
static int menu_index(uint32_t h) {
    uint32_t i = h - H_MENU;
    return i < (uint32_t)npop && popups[i].used ? (int)i : -1;
}
/* a menu bar holds popups; each popup holds commands */
static void send_menu(int i) {
    int bar = menu_index(wins[i].id);
    if (bar < 0) return;
    for (int k = 0; k < nitem; k++) {
        if (items[k].menu != bar) continue;
        int sub_ = menu_index(items[k].id);
        if (sub_ < 0) { fprintf(stderr, "\001WIN\tmenu\t%u\t%s\t%u\t%s\n", H_WIN + i, "Menu", items[k].id, items[k].text); continue; }
        for (int j = 0; j < nitem; j++)
            if (items[j].menu == sub_ && items[j].text[0])
                fprintf(stderr, "\001WIN\tmenu\t%u\t%s\t%u\t%s\n", H_WIN + i, items[k].text, items[j].id, items[j].text);
    }
}
/* Open/Save dialog: the app lists the files of C: and answers "\002f name" */
static uint32_t file_dialog(uint32_t ofn, int save) {
    if (!ui) return 0;
    uint32_t buf = rd32(ofn + 28), max = rd32(ofn + 32);
    fprintf(stderr, "\001PICK\t%s\n", save ? "save" : "open");
    char line[300], c; size_t n = 0;
    while (read(0, &c, 1) == 1) {
        if (n < sizeof line - 1) line[n++] = c;
        if (c != '\n') continue;
        line[n - 1] = 0;
        if (line[0] == 2 && line[1] == 'f') {
            const char *name = line + 3;
            if (!line[2] || !*name || strpbrk(name, "\\/:") || !strcmp(name, "..") || strlen(name) + 4 > max) return 0;
            snprintf((char *)ptr(buf, max), max, "C:\\%s", name);
            return 1;
        }
        n = 0;                                    /* stray window events are dropped */
    }
    return 0;
}
static void fire_timers(void) {
    int64_t t = now_ms();
    for (int k = 0; k < 8; k++)
        if (timers[k].h && t >= timers[k].due) { timers[k].due = t + timers[k].ms; post(timers[k].h, 0x113, timers[k].id, 0); }
}
static int next_timer(void) {                     /* ms until one is due, or -1 */
    int64_t best = -1, t = now_ms();
    for (int k = 0; k < 8; k++)
        if (timers[k].h) { int64_t d = timers[k].due > t ? timers[k].due - t : 0; if (best < 0 || d < best) best = d; }
    return (int)best;
}
static uint32_t create_window(void) {
    uint32_t cls = arg(1), text = arg(2), style = arg(3), parent = arg(8), id = arg(9), param = arg(11);
    int x = (int)arg(4), y = (int)arg(5), w = (int)arg(6), h = (int)arg(7), i = 0, kind = 0;
    uint32_t proc = 0, bg = BEIGE;
    if (!ui) { last_error = 1400; fputs("engine: windows need the app\n", stderr); return 0; }
    const char *name = cls > 0xFFFF ? str(cls) : NULL;
    for (int k = 0; k < nclass; k++)
        if (name ? !strcasecmp(name, classes[k].name) : cls == 0xC000u + k) { kind = 'w'; proc = classes[k].proc; bg = class_bg[k]; }
    if (!kind && name && !strcasecmp(name, "BUTTON")) {
        int st = style & 15;
        kind = st <= 1 ? 'b' : st == 2 || st == 3 ? 'k' : st == 4 || st == 9 ? 'r' : st == 7 ? 's' : 0;
        if (!kind) { fputs("engine: this button style is not supported\n", stderr); last_error = 50; return 0; }
    }
    if (!kind && name && !strcasecmp(name, "STATIC")) kind = 's';
    if (!kind && name && !strcasecmp(name, "EDIT")) kind = 'e';
    if (!kind) { fprintf(stderr, "engine: window class %s is not supported\n", name ? name : "(atom)"); last_error = 1407; return 0; }
    while (i < MAX_WIN && wins[i].used) i++;
    if (i == MAX_WIN) { last_error = 8; return 0; }
    if (x == INT32_MIN) x = y = 20;
    if (w == INT32_MIN) { w = 320; h = 240; }
    wins[i].used = 1; wins[i].kind = kind; wins[i].parent = parent; wins[i].proc = proc; wins[i].id = id;
    wins[i].visible = (style & 0x10000000u) != 0;         /* WS_VISIBLE */
    uint32_t hwnd = H_WIN + i;
    wins[i].style = style; wins[i].checked = 0;
    wins[i].x = x; wins[i].y = y; wins[i].w = w; wins[i].h = h; wins[i].bg = bg; wins[i].dirty = proc != 0; wins[i].erase = 1;
    wins[i].brush = H_STOCK + 0; wins[i].pen = H_STOCK + 7; wins[i].fg = 0; wins[i].bk = 0xFFFFFF; wins[i].bkmode = 2;
    free(wins[i].text); wins[i].text = strdup(text ? str(text) : "");
    fprintf(stderr, "\001WIN\tnew\t%u\t%u\t%c\t%d\t%d\t%d\t%d\t%d\t", hwnd, parent, kind, x, y, w, h, wins[i].visible);
    if (text) show(stderr, str(text));
    fputc('\n', stderr);
    if (kind == 'w') draw(i, "clear", 0, 0, 0, 0, bg, -1);
    if (kind == 'w' && !parent && id >= H_MENU) send_menu(i);
    if (proc) {                                           /* WM_CREATE with its CREATESTRUCT */
        uint32_t cs = heap(48);
        if (!cs) die("out of memory");
        uint32_t v[12] = { param, arg(10), id, parent, (uint32_t)h, (uint32_t)w, (uint32_t)y, (uint32_t)x, style, text, cls, arg(0) };
        for (int k = 0; k < 12; k++) wr32(cs + 4 * k, v[k]);
        uint32_t res = send_message(hwnd, 1, 0, cs);
        heap_free(cs);
        if (res == 0xFFFFFFFFu) { destroy(hwnd); return 0; }
    }
    return hwnd;
}
/* waits for one thing from the app; other input is kept for the program */
static void wait_event(int timeout) {
    static char line[20000]; char c; size_t n = 0;
    fflush(NULL);
    for (;;) {
        struct pollfd in = { 0, POLLIN, 0 };
        if (!n && poll(&in, 1, timeout) == 0) return;
        if (read(0, &c, 1) != 1) break;
        if (n < sizeof line - 1) line[n++] = c;
        if (c != '\n') continue;
        line[n] = 0;
        if (line[0] == 2 && line[1] && strchr("cxtmkn", line[1])) {
            char *p = line + 2;
            uint32_t h = strtoul(p, &p, 10); int i = win_index(h);
            n = 0;
            if (i < 0) continue;
            if (line[1] == 'x') post(h, 0x10, 0, 0);
            else if (line[1] == 'n') post(h, 0x111, (uint32_t)strtoul(p, &p, 10) & 0xFFFF, 0);   /* menu */
            else if (line[1] == 'k') {                  /* key: virtual code, then character */
                uint32_t vk = strtoul(p, &p, 10), ch = strtoul(p, &p, 10);
                if (vk) { post(h, 0x100, vk & 0xFF, 1); if (qlen) queue[qlen - 1].ch = ch & 0xFF; post(h, 0x101, vk & 0xFF, 0xC0000001u); }
                else if (ch) post(h, 0x102, ch & 0xFF, 1);
            }
            else if (line[1] == 'c') {
                int st = wins[i].style & 15;
                if (st == 3) set_check(i, !wins[i].checked);
                if (st == 9) {                          /* auto radio: clear its neighbours */
                    for (int k = 0; k < MAX_WIN; k++)
                        if (wins[k].used && wins[k].parent == wins[i].parent && (wins[k].style & 15) == 9 && wins[k].kind == 'r') set_check(k, 0);
                    set_check(i, 1);
                }
                post(wins[i].parent, 0x111, wins[i].id & 0xFFFF, h);
            }
            else if (line[1] == 'm') {                   /* mouse */
                uint32_t msg = strtoul(p, &p, 10); int x = (int)strtol(p, &p, 10), y = (int)strtol(p, &p, 10);
                if (msg < 0x200 || msg > 0x202) continue;
                post(h, msg, msg != 0x202, (uint32_t)(y & 0xFFFF) << 16 | (x & 0xFFFF));
            } else {                                     /* a text box changed: hex bytes */
                while (*p == ' ') p++;
                size_t len = strcspn(p, "\r\n"); char *t = malloc(len + 1); size_t k = 0;
                if (!t) die("out of memory");
                for (size_t q = 0; q + 1 < len; q += 2) {
                    char two[3] = { p[q], p[q + 1], 0 }; char ch = (char)strtoul(two, NULL, 16);
                    if (ch == '\n') t[k++] = '\r';
                    if (ch) t[k++] = ch;
                }
                t[k] = 0; free(wins[i].text); wins[i].text = t;
                post(wins[i].parent, 0x111, 0x300u << 16 | (wins[i].id & 0xFFFF), h);   /* EN_CHANGE */
            }
            return;
        }
        if (n <= sizeof stash - sn) { memcpy(stash + sn, line, n); sn += n; }
        n = 0;
    }
    die("the app stopped sending window events");
}
static int painting(void) {                  /* a window that still needs WM_PAINT */
    for (int i = 0; i < MAX_WIN; i++) if (wins[i].used && wins[i].dirty && wins[i].visible) return i;
    return -1;
}
/* drawing calls (user32 and gdi32) */
static int gdi(const char *n, uint32_t *result) {
    int args, i = -1; uint32_t v = 1;
    #define DC() do { i = win_index(H_WIN + (arg(0) - H_DC)); if (i < 0) { last_error = 6; v = 0; } } while (0)
    if (!strcmp(n, "BeginPaint")) {
        args = 2; i = win_index(arg(0)); v = 0;
        if (i >= 0) {
            memset(ptr(arg(1), 64), 0, 64);
            wr32(arg(1), H_DC + i); wr32(arg(1) + 16, wins[i].w); wr32(arg(1) + 20, wins[i].h);
            if (wins[i].erase) draw(i, "clear", 0, 0, 0, 0, wins[i].bg, -1);
            wins[i].dirty = wins[i].erase = 0; v = H_DC + i;
        }
    }
    else if (!strcmp(n, "EndPaint")) args = 2;
    else if (!strcmp(n, "GetDC")) { args = 1; i = win_index(arg(0)); v = i >= 0 ? H_DC + i : 0; }
    else if (!strcmp(n, "ReleaseDC")) args = 2;
    else if (!strcmp(n, "InvalidateRect")) {
        args = 3; i = win_index(arg(0));
        if (i >= 0) { wins[i].dirty = 1; wins[i].erase |= arg(2) != 0; } else v = 0;
    }
    else if (!strcmp(n, "GetClientRect")) {
        args = 2; i = win_index(arg(0));
        if (i >= 0) {
            int h = wins[i].kind == 'w' ? (wins[i].h - 30 > 40 ? wins[i].h - 30 : 40) : wins[i].h;
            wr32(arg(1), 0); wr32(arg(1) + 4, 0); wr32(arg(1) + 8, wins[i].w); wr32(arg(1) + 12, h);
        } else v = 0;
    }
    else if (!strcmp(n, "CreateSolidBrush")) { args = 1; v = make_object(0, arg(0)); }
    else if (!strcmp(n, "CreatePen")) { args = 3; v = make_object(1, arg(2)); }
    else if (!strcmp(n, "GetStockObject")) { args = 1; v = arg(0) <= 8 ? H_STOCK + arg(0) : 0; }
    else if (!strcmp(n, "DeleteObject")) { args = 1; if (arg(0) - H_OBJ < 64) objs[arg(0) - H_OBJ].used = 0; }
    else if (!strcmp(n, "SelectObject")) {
        args = 2; DC();
        if (i >= 0) {
            uint32_t o = arg(1), k = o - H_STOCK;
            int pen = o - H_OBJ < 64 ? objs[o - H_OBJ].pen : k >= 6 && k <= 8;
            if (o - H_OBJ >= 64 && k > 8) { last_error = 6; v = 0; }
            else if (pen) { v = wins[i].pen; wins[i].pen = o; }
            else { v = wins[i].brush; wins[i].brush = o; }
        }
    }
    else if (!strcmp(n, "SetTextColor")) { args = 2; DC(); if (i >= 0) { v = wins[i].fg; wins[i].fg = arg(1) & 0xFFFFFF; } }
    else if (!strcmp(n, "SetBkColor")) { args = 2; DC(); if (i >= 0) { v = wins[i].bk; wins[i].bk = arg(1) & 0xFFFFFF; } }
    else if (!strcmp(n, "SetBkMode")) { args = 2; DC(); if (i >= 0) { v = wins[i].bkmode; wins[i].bkmode = arg(1); } }
    else if (!strcmp(n, "Rectangle") || !strcmp(n, "Ellipse")) {
        args = 5; DC();
        if (i >= 0) draw(i, *n == 'R' ? "rect" : "oval", arg(1), arg(2), arg(3), arg(4), color_of(wins[i].brush), color_of(wins[i].pen));
    }
    else if (!strcmp(n, "FillRect")) {
        args = 3; DC();
        if (i >= 0) { uint32_t q = arg(1); draw(i, "rect", rd32(q), rd32(q + 4), rd32(q + 8), rd32(q + 12),
                                            (int32_t)(arg(2) >= H_OBJ ? (uint32_t)color_of(arg(2)) : background(arg(2))), -1); }
    }
    else if (!strcmp(n, "MoveToEx")) {
        args = 4; DC();
        if (i >= 0) { if (arg(3)) { wr32(arg(3), wins[i].x); wr32(arg(3) + 4, wins[i].y); } wins[i].x = arg(1); wins[i].y = arg(2); }
    }
    else if (!strcmp(n, "LineTo")) {
        args = 3; DC();
        if (i >= 0) { draw(i, "line", wins[i].x, wins[i].y, arg(1), arg(2), -1, color_of(wins[i].pen)); wins[i].x = arg(1); wins[i].y = arg(2); }
    }
    else if (!strcmp(n, "SetPixel")) {
        args = 4; DC(); v = arg(3);
        if (i >= 0) draw(i, "rect", arg(1), arg(2), arg(1) + 1, arg(2) + 1, arg(3) & 0xFFFFFF, -1);
    }
    else if (!strcmp(n, "TextOutA")) {
        args = 5; DC();
        if (i >= 0) {
            int len = (int)arg(4);
            if (len < 0 || len > 4096) die("bad TextOut length");
            const unsigned char *t = len ? ptr(arg(3), len) : NULL;
            fprintf(stderr, "\001DRAW\t%u\ttext\t%d\t%d\t0\t0\t%d\t%d\t", H_WIN + i, (int)arg(1), (int)arg(2),
                    wins[i].bkmode == 2 ? (int)wins[i].bk : -1, (int)wins[i].fg);
            for (int k = 0; k < len; k++) fputc(t[k] >= 32 && t[k] != 127 ? t[k] : ' ', stderr);
            fputc('\n', stderr);
        }
    }
    else return 0;
    r[ESP] += 4 * args; *result = v; return 1;
}
static int user32(const char *n, uint32_t *result) {      /* stdcall: pops its own arguments */
    int args; uint32_t v = 0;
    if (!strcmp(n, "RegisterClassA")) { args = 1; v = register_class(rd32(arg(0) + 4), rd32(arg(0) + 36), rd32(arg(0) + 28)); }
    else if (!strcmp(n, "RegisterClassExA")) { args = 1; v = register_class(rd32(arg(0) + 8), rd32(arg(0) + 40), rd32(arg(0) + 32)); }
    else if (!strcmp(n, "CreateWindowExA")) { args = 12; v = create_window(); }
    else if (!strcmp(n, "ShowWindow")) {
        int i = win_index(arg(0)); args = 2;
        if (i >= 0) { v = wins[i].visible; wins[i].visible = arg(1) != 0;
                      fprintf(stderr, "\001WIN\tshow\t%u\t%d\n", arg(0), wins[i].visible); }
    }
    else if (!strcmp(n, "UpdateWindow")) {
        int i = win_index(arg(0)); args = 1; v = i >= 0;
        if (v && wins[i].dirty && wins[i].visible) send_message(arg(0), 0x0F, 0, 0);
    }
    else if (!strcmp(n, "SetWindowTextA")) {
        int i = win_index(arg(0)); args = 2; v = i >= 0;
        if (v) set_text(i, str(arg(1))); else last_error = 1400;
    }
    else if (!strcmp(n, "GetWindowTextLengthA")) { int i = win_index(arg(0)); args = 1; if (i >= 0) v = strlen(wins[i].text); }
    else if (!strcmp(n, "GetWindowTextA")) {
        int i = win_index(arg(0)), max = (int)arg(2); args = 3;
        if (i >= 0 && max > 0) {
            v = strlen(wins[i].text); if (v > (uint32_t)max - 1) v = max - 1;
            memcpy(ptr(arg(1), v + 1), wins[i].text, v); *ptr(arg(1) + v, 1) = 0;
        }
    }
    else if (!strcmp(n, "GetDlgItem")) {
        args = 2;
        for (int k = 0; k < MAX_WIN; k++) if (wins[k].used && wins[k].parent == arg(0) && wins[k].id == arg(1)) v = H_WIN + k;
    }
    else if (!strcmp(n, "GetMessageA") || !strcmp(n, "PeekMessageA")) {
        int peek = n[0] == 'P', remove = !peek || (arg(4) & 1);
        args = peek ? 5 : 4;
        if (peek) wait_event(0);
        while (!qlen && !quitting) {
            fire_timers();
            if (qlen || painting() >= 0 || peek) break;
            wait_event(next_timer());
        }
        uint32_t m = arg(0);
        memset(ptr(m, 28), 0, 28);
        if (qlen) {
            wr32(m, queue[0].h); wr32(m + 4, queue[0].msg); wr32(m + 8, queue[0].wp); wr32(m + 12, queue[0].lp);
            pending_char = queue[0].ch;
            if (remove) memmove(queue, queue + 1, --qlen * sizeof queue[0]);
            v = 1;
        } else if (quitting) { wr32(m + 4, 0x12); wr32(m + 8, quit_code); v = peek; if (remove) quitting = 0; }
        else if (painting() >= 0) { wr32(m, H_WIN + painting()); wr32(m + 4, 0x0F); v = 1; }
    }
    else if (!strcmp(n, "TranslateMessage")) {
        uint32_t m = arg(0); args = 1;
        if (rd32(m + 4) == 0x100 && pending_char) { post(rd32(m), 0x102, pending_char, 1); pending_char = 0; v = 1; }
    }
    else if (!strcmp(n, "DispatchMessageA")) {
        uint32_t m = arg(0); args = 1;
        v = send_message(rd32(m), rd32(m + 4), rd32(m + 8), rd32(m + 12));
    }
    else if (!strcmp(n, "DefWindowProcA")) { args = 4; int i = win_index(arg(0));
        if (arg(1) == 0x10) destroy(arg(0)); else if (arg(1) == 0x0F && i >= 0) wins[i].dirty = 0; }
    else if (!strcmp(n, "SetTimer")) {
        int k = 0; args = 4;
        if (arg(3)) die("timer callbacks are not supported; use WM_TIMER");
        while (k < 8 && timers[k].h && !(timers[k].h == arg(0) && timers[k].id == arg(1))) k++;
        if (k < 8 && win_index(arg(0)) >= 0) {
            timers[k].h = arg(0); timers[k].id = arg(1); timers[k].ms = arg(2) < 15 ? 15 : arg(2);
            timers[k].due = now_ms() + timers[k].ms; v = arg(1) ? arg(1) : 1;
        }
    }
    else if (!strcmp(n, "KillTimer")) {
        args = 2;
        for (int k = 0; k < 8; k++) if (timers[k].h == arg(0) && timers[k].id == arg(1)) { timers[k].h = 0; v = 1; }
    }
    else if (!strcmp(n, "lstrlenA")) { args = 1; v = arg(0) ? strlen(str(arg(0))) : 0; }
    else if (!strcmp(n, "GetTickCount")) { args = 0; v = (uint32_t)now_ms(); }
    else if (!strcmp(n, "SetFocus")) { args = 1; v = 0; }     /* the touched window has the keys */
    else if (!strcmp(n, "CreateMenu") || !strcmp(n, "CreatePopupMenu")) {
        args = 0; if (npop < 16) { popups[npop].used = 1; v = H_MENU + npop++; }
    }
    else if (!strcmp(n, "AppendMenuA")) {
        int m = menu_index(arg(0)); args = 4;
        if (m >= 0 && nitem < 96) {
            items[nitem].menu = m; items[nitem].id = arg(2);
            const char *t = (arg(1) & 0x800) || !arg(3) ? "" : str(arg(3));   /* separators have no text */
            int k = 0;
            for (; *t && k < 47; t++) if (*t != '&' && (unsigned char)*t >= 32) items[nitem].text[k++] = *t;
            items[nitem++].text[k] = 0; v = 1;
        }
    }
    else if (!strcmp(n, "SetMenu")) {
        int i = win_index(arg(0)); args = 2;
        if (i >= 0) { wins[i].id = arg(1); send_menu(i); v = 1; }
    }
    else if (!strcmp(n, "SendMessageA")) {
        int i = win_index(arg(0)); args = 4;
        if (i < 0) last_error = 1400;
        else if (wins[i].proc) v = send_message(arg(0), arg(1), arg(2), arg(3));
        else if (arg(1) == 0xF0) v = wins[i].checked;
        else if (arg(1) == 0xF1) set_check(i, arg(2) == 1);
        else die("SendMessage 0x%x to a control is not supported", arg(1));
    }
    else if (!strcmp(n, "CheckDlgButton") || !strcmp(n, "IsDlgButtonChecked") || !strcmp(n, "CheckRadioButton")) {
        args = n[0] == 'I' ? 2 : n[5] == 'D' ? 3 : 4;
        for (int k = 0; k < MAX_WIN; k++) {
            if (!wins[k].used || wins[k].parent != arg(0)) continue;
            if (n[0] == 'I') { if (wins[k].id == arg(1)) v = wins[k].checked; }
            else if (args == 3) { if (wins[k].id == arg(1)) { set_check(k, arg(2) == 1); v = 1; } }
            else if (wins[k].id >= arg(1) && wins[k].id <= arg(2)) { set_check(k, wins[k].id == arg(3)); v = 1; }
        }
    }
    else if (!strcmp(n, "GetOpenFileNameA") || !strcmp(n, "GetSaveFileNameA")) { args = 1; v = file_dialog(arg(0), n[3] == 'S'); }
    else if (!strcmp(n, "DestroyWindow")) { args = 1; v = win_index(arg(0)) >= 0; destroy(arg(0)); }
    else if (!strcmp(n, "PostQuitMessage")) { args = 1; quitting = 1; quit_code = arg(0); }
    else if (!strcmp(n, "GetStartupInfoA")) { args = 1; memset(ptr(arg(0), 68), 0, 68); wr32(arg(0), 68); }
    else if (!strcmp(n, "LoadCursorA") || !strcmp(n, "LoadIconA")) { args = 2; v = 1; }   /* the app draws its own */
    else return 0;
    r[ESP] += 4 * args; *result = v; return 1;
}

static void call_api(int id) {
    const char *n = api[id];
    uint32_t ret = pop(), result; int args;
    calls[id]++;
    if (user32(n, &result) || gdi(n, &result)) { r[EAX] = result; eip = ret; return; }
    if (crt(n, &result)) { r[EAX] = result; eip = ret; return; }
    if (!strcmp(n, "GetStdHandle")) {
        uint32_t which = arg(0); args = 1;
        if (which == (uint32_t)-10) result = 1;
        else if (which == (uint32_t)-11) result = 2;
        else if (which == (uint32_t)-12) result = 3;
        else { result = 0xFFFFFFFFu; last_error = 87; }
    } else if (!strcmp(n, "WriteFile")) {
        uint32_t h = arg(0), buf = arg(1), len = arg(2), written = arg(3);
        args = 5; result = 0;
        if (arg(4)) die("overlapped WriteFile is not supported");
        if (written) wr32(written, 0);
        if (h == 2 || h == 3) {
            FILE *f = h == 2 || ui ? stdout : stderr;   /* app: stderr is the engine's */
            size_t done = fwrite(ptr(buf, len), 1, len, f);
            if (fflush(f) == 0 && done == len) result = 1; else last_error = 29;
            if (result && written) wr32(written, len);
        } else if (file_slot(h) >= 0) {
            int i = file_slot(h);
            if (!(files[i].access & 2)) last_error = 5;
            else {
                ssize_t k = write(files[i].fd - 1, ptr(buf, len), len);
                if (k < 0) last_error = 29;
                else { result = 1; if (written) wr32(written, (uint32_t)k); }
            }
        } else last_error = 6;
    } else if (!strcmp(n, "ReadFile")) {
        args = 5; result = read_stdin(arg(0), arg(1), arg(2), arg(3));
        if (arg(4)) die("overlapped ReadFile is not supported");
    } else if (!strcmp(n, "CreateFileA")) {
        args = 7; result = open_file(str(arg(0)), arg(1), arg(4));
    } else if (!strcmp(n, "CloseHandle")) {
        int i = file_slot(arg(0)); args = 1; result = 0;
        if (i >= 0) { close(files[i].fd - 1); files[i].fd = 0; result = 1; }
        else last_error = 6;
    } else if (!strcmp(n, "MessageBoxA")) {
        args = 4; result = message_box(arg(1), arg(2), arg(3));
    } else if (!strcmp(n, "InitializeCriticalSection") || !strcmp(n, "EnterCriticalSection")
               || !strcmp(n, "LeaveCriticalSection") || !strcmp(n, "DeleteCriticalSection")) {
        args = 1; result = 0;                              /* one thread */
    } else if (!strcmp(n, "SetUnhandledExceptionFilter")) {
        args = 1; result = exit_filter; exit_filter = arg(0);
    } else if (!strcmp(n, "GetModuleHandleA") || !strcmp(n, "GetModuleHandleW")) {
        args = 1; result = arg(0) ? 0 : base; if (arg(0)) last_error = 126;
    } else if (!strcmp(n, "LoadLibraryA")) { args = 1; result = 0; last_error = 126; }
    else if (!strcmp(n, "GetProcAddress")) { args = 2; result = 0; last_error = 127; }
    else if (!strcmp(n, "FreeLibrary")) { args = 1; result = 0; last_error = 6; }
    else if (!strcmp(n, "TlsGetValue")) { args = 1; result = 0; last_error = 0; }   /* nothing stored */
    else if (!strcmp(n, "Sleep")) { args = 1; result = 0; usleep(arg(0) > 60000 ? 60000000u : arg(0) * 1000u); }
    else if (!strcmp(n, "GetCurrentDirectoryA")) {       /* the sandbox root */
        args = 2; result = 4;
        if (arg(0) >= 4) { memcpy(ptr(arg(1), 4), "C:\\", 4); result = 3; }
    } else if (!strcmp(n, "WinExec")) {
        args = 2; result = win_exec(str(arg(0)));
    } else if (!strcmp(n, "ShellExecuteA")) {
        args = 6; result = shell_open(str(arg(2)), arg(3) ? str(arg(3)) : "");
    } else if (!strcmp(n, "GetLastError")) { args = 0; result = last_error; }
    else if (!strcmp(n, "ExitProcess")) exit((int)arg(0));
    else die("unsupported API %s", n);
    r[ESP] += 4 * args; r[EAX] = result; eip = ret;        /* stdcall */
}

/* ---- loader ---- */
static uint8_t *file; static long fsize;
static uint32_t F(long off, int n) {
    uint32_t v = 0;
    if (off < 0 || off + n > fsize) die("truncated or damaged .exe");
    memcpy(&v, file + off, n); return v;
}
static const char *str(uint32_t a) {
    const char *s = (const char *)ptr(a, 1);
    if (!memchr(s, 0, MEM_SIZE - (a - base))) die("unterminated string");
    return s;
}
static void load(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); fsize = ftell(f); rewind(f);
    if (fsize < 64 || !(file = malloc(fsize)) || fread(file, 1, fsize, f) != (size_t)fsize) die("cannot read file");
    fclose(f);
    long pe = F(0x3C, 4);
    if (F(0, 2) != 0x5A4D || F(pe, 4) != 0x4550) die("not a Windows .exe");
    if (F(pe + 4, 2) != 0x14C || F(pe + 24, 2) != 0x10B) die("only 32-bit x86 .exe is supported");
    int nsec = F(pe + 6, 2);
    long opt = pe + 24, sec = opt + F(pe + 20, 2);
    base = F(opt + 28, 4);
    for (int i = 0; i < nsec; i++, sec += 40) {
        uint32_t va = F(sec + 12, 4), size = F(sec + 16, 4), raw = F(sec + 20, 4);
        uint32_t vsize = F(sec + 8, 4);
        if (vsize && size > vsize) size = vsize;
        if (size > (uint32_t)fsize || raw > (uint32_t)fsize - size) die("bad section");
        memcpy(ptr(base + va, size), file + raw, size);
    }
    if (F(opt + 56, 4) > HEAP_LO) die("program is too large");
    crt_init();
    const char *leaf = strrchr(path, '/');
    snprintf(prog_name, sizeof prog_name, "C:\\%s", leaf ? leaf + 1 : path);
    uint32_t imp = F(opt + 104, 4);
    for (uint32_t d = base + imp; imp && rd32(d + 12); d += 20) {
        uint32_t iat = base + rd32(d + 16);
        uint32_t names = rd32(d) ? base + rd32(d) : iat;
        for (; rd32(names); names += 4, iat += 4) {
            uint32_t e = rd32(names);
            if (napi == MAX_API) die("too many imports");
            if (e >> 31) snprintf(api[napi], 64, "ordinal %u", e & 0xFFFF);
            else snprintf(api[napi], 64, "%s", str(base + e + 2));
            uint32_t var = data_import(api[napi]);
            if (var) wr32(iat, var); else wr32(iat, API_BASE + napi++);
        }
    }
    eip = base + F(opt + 16, 4);
    teb = base + MEM_SIZE - 0x1000;
    wr32(teb, 0xFFFFFFFFu);          /* no exception handlers yet */
    wr32(teb + 4, teb);              /* stack base */
    wr32(teb + 8, teb - (1u << 20)); /* stack limit */
    wr32(teb + 0x18, teb);           /* self */
    r[ESP] = teb - 64; wr32(r[ESP], SENTINEL);
}

/* ---- operands of 8, 16 or 32 bits ---- */
HOT uint32_t rg(int i, int n) {
    if (n == 8) return (r[i & 3] >> (i > 3 ? 8 : 0)) & 0xFF;
    return n == 16 ? r[i] & 0xFFFF : r[i];
}
HOT void wg(int i, uint32_t v, int n) {
    if (n == 8) { int s = i > 3 ? 8 : 0; r[i & 3] = (r[i & 3] & ~(0xFFu << s)) | ((v & 0xFF) << s); }
    else if (n == 16) r[i] = (r[i] & 0xFFFF0000u) | (v & 0xFFFF);
    else r[i] = v;
}
HOT uint32_t rd(ModRM m, int n) {
    uint32_t v = 0;
    if (!m.is_mem) return rg(m.rm, n);
    memcpy(&v, ptr(m.addr, n / 8), n / 8); return v;
}
HOT void wr(ModRM m, uint32_t v, int n) {
    if (m.is_mem) memcpy(ptr(m.addr, n / 8), &v, n / 8); else wg(m.rm, v, n);
}
static uint32_t imm(int n) {
    if (n == 8) return f8();
    if (n == 16) { uint32_t lo = f8(); return lo | (uint32_t)f8() << 8; }
    return f32();
}
static int64_t sx(uint32_t v, int n) { return n == 8 ? (int8_t)v : n == 16 ? (int16_t)v : (int32_t)v; }

static uint32_t shift(int op, uint32_t v, int count, int n) {
    uint32_t mask = n == 32 ? 0xFFFFFFFFu : (1u << n) - 1, res;
    count &= 31; v &= mask;
    if (!count) return v;                        /* flags unchanged */
    if (op == 0 || op == 1) {                    /* ROL, ROR */
        int c = count % n;
        if (op == 1) c = (n - c) % n;
        res = c ? ((v << c) | (v >> (n - c))) & mask : v;
        if (op == 0) { cf = res & 1; of = ((res >> (n - 1)) & 1) ^ cf; }
        else { cf = (res >> (n - 1)) & 1; of = cf ^ ((res >> (n - 2)) & 1); }
        return res;
    }
    if (op == 4 || op == 6) {                    /* SHL */
        cf = count <= n ? (v >> (n - count)) & 1 : 0;
        res = (v << count) & mask; of = ((res >> (n - 1)) & 1) ^ cf;
    } else if (op == 5) {                        /* SHR */
        cf = (v >> (count - 1)) & 1; res = v >> count; of = (v >> (n - 1)) & 1;
    } else if (op == 7) {                        /* SAR */
        int64_t s = sx(v, n);
        cf = (s >> (count - 1)) & 1; res = (uint32_t)(s >> count) & mask; of = 0;
    } else { die("RCL/RCR are not supported"); return 0; }
    result_flags(res, n);
    return res;
}
static uint32_t imul(uint32_t a, uint32_t b, int n) {
    int64_t full = sx(a, n) * sx(b, n);
    cf = of = full != sx((uint32_t)full, n);
    return (uint32_t)full;
}
static void group3(ModRM m, int n) {             /* TEST NOT NEG MUL IMUL DIV IDIV */
    uint32_t v = rd(m, n), acc = rg(EAX, n), hi = n == 8 ? rg(4, 8) : rg(EDX, n);
    switch (m.reg) {
    case 0: case 1: arith(4, v, imm(n), n); return;
    case 2: wr(m, ~v, n); return;
    case 3: wr(m, arith(5, 0, v, n), n); return;
    case 4: case 5: {
        uint64_t full = m.reg == 4 ? (uint64_t)acc * v : (uint64_t)(sx(acc, n) * sx(v, n));
        uint32_t lo = (uint32_t)full, up = (uint32_t)(full >> n);
        if (m.reg == 4) cf = of = ((up & (n == 32 ? 0xFFFFFFFFu : (1u << n) - 1)) != 0);
        else cf = of = (int64_t)full != sx(lo, n);
        if (n == 8) wg(EAX, (uint32_t)full, 16);
        else { wg(EAX, lo, n); wg(EDX, up, n); }
        return;
    }
    default: break;
    }
    if (!v) die("division by zero");
    uint64_t top = ((uint64_t)hi << n) | acc;
    uint32_t q, rem;
    if (m.reg == 6) {
        if (top / v >> n) die("division overflow");
        q = (uint32_t)(top / v); rem = (uint32_t)(top % v);
    } else {
        int64_t num = n == 32 ? (int64_t)top : n == 16 ? (int32_t)(uint32_t)top : (int16_t)top, d = sx(v, n);
        if (d == -1 && num == INT64_MIN) die("division overflow");
        if (num / d != sx((uint32_t)(num / d), n)) die("division overflow");
        q = (uint32_t)(num / d); rem = (uint32_t)(num % d);
    }
    wg(EAX, q, n);
    if (n == 8) wg(4, rem, 8); else wg(EDX, rem, n);
}

/* ---- x87 floating point, held as double (real x87 keeps more bits) ---- */
static double st[8]; static int ftop; static uint16_t fcc, fcw = 0x37F;
#define ST(i) st[(ftop + (i)) & 7]
static void fpush(double v) { ftop = (ftop - 1) & 7; st[ftop] = v; }
static void fpop(void) { ftop = (ftop + 1) & 7; }
static double fround(double v) {
    switch ((fcw >> 10) & 3) { case 0: return rint(v); case 1: return floor(v); case 2: return ceil(v); }
    return trunc(v);
}
static void fcompare(double a, double b) {
    fcc = (a != a || b != b) ? 0x4500 : a < b ? 0x100 : a == b ? 0x4000 : 0;
}
static void fcomi_flags(double a, double b) {
    int un = a != a || b != b;
    zf = un || a == b; SET_PF(un); cf = un || a < b; of = sf = 0;
}
static double fop(int k, double a, double b) {
    switch (k) { case 0: return a + b; case 1: return a * b; case 4: return a - b;
                 case 5: return b - a; case 6: return a / b; default: return b / a; }
}
static void store_int(uint32_t at_, double v, int bytes) {
    double lim = ldexp(1.0, bytes * 8 - 1);
    int64_t x = (v == v && v >= -lim && v < lim) ? (int64_t)v : bytes == 8 ? INT64_MIN : -(int64_t)lim;
    memcpy(ptr(at_, bytes), &x, bytes);
}
static double load_int(uint32_t a, int bytes) {
    int64_t x = 0; memcpy(&x, ptr(a, bytes), bytes);
    return bytes == 2 ? (double)(int16_t)x : bytes == 4 ? (double)(int32_t)x : (double)x;
}
static double load80(uint32_t a) {
    uint64_t m; uint16_t se; memcpy(&m, ptr(a, 10), 8); memcpy(&se, ptr(a + 8, 2), 2);
    int e = se & 0x7FFF;
    double v = e == 0x7FFF ? ((m << 1) ? NAN : INFINITY) : ldexp((double)m, e - 16446);
    return (se & 0x8000) ? -v : v;
}
static void store80(uint32_t a, double v) {
    uint16_t se = signbit(v) ? 0x8000 : 0; uint64_t m = 0; int e;
    if (v != v) { se |= 0x7FFF; m = 0xC000000000000000ull; }
    else if (isinf(v)) { se |= 0x7FFF; m = 0x8000000000000000ull; }
    else if (v != 0) { double f = frexp(fabs(v), &e); m = (uint64_t)ldexp(f, 64); se |= e + 16382; }
    memcpy(ptr(a, 10), &m, 8); memcpy(ptr(a + 8, 2), &se, 2);
}
static void arith_st(int k, double v) {          /* D8/DA/DC/DE with a memory operand */
    if (k == 2 || k == 3) { fcompare(ST(0), v); if (k == 3) fpop(); }
    else ST(0) = fop(k, ST(0), v);
}
static void fpu(int op) {
    uint8_t b = *ptr(eip, 1);
    if (b < 0xC0) {
        ModRM m = modrm(); uint32_t a = m.addr; int k = m.reg; float f; double d;
        switch (op) {
        case 0xD8: memcpy(&f, ptr(a, 4), 4); arith_st(k, f); return;
        case 0xDC: memcpy(&d, ptr(a, 8), 8); arith_st(k, d); return;
        case 0xDA: arith_st(k, load_int(a, 4)); return;
        case 0xDE: arith_st(k, load_int(a, 2)); return;
        case 0xD9:
            if (k == 0) { memcpy(&f, ptr(a, 4), 4); fpush(f); return; }
            if (k == 2 || k == 3) { f = ST(0); memcpy(ptr(a, 4), &f, 4); if (k == 3) fpop(); return; }
            if (k == 5) { memcpy(&fcw, ptr(a, 2), 2); return; }
            if (k == 7) { memcpy(ptr(a, 2), &fcw, 2); return; }
            break;
        case 0xDD:
            if (k == 0) { memcpy(&d, ptr(a, 8), 8); fpush(d); return; }
            if (k == 1) { store_int(a, trunc(ST(0)), 8); fpop(); return; }
            if (k == 2 || k == 3) { d = ST(0); memcpy(ptr(a, 8), &d, 8); if (k == 3) fpop(); return; }
            if (k == 7) { uint16_t w = fcc | ftop << 11; memcpy(ptr(a, 2), &w, 2); return; }
            break;
        case 0xDB: case 0xDF: {
            int bytes = op == 0xDB ? 4 : 2;
            if (k == 0) { fpush(load_int(a, bytes)); return; }
            if (k >= 1 && k <= 3) { store_int(a, k == 1 ? trunc(ST(0)) : fround(ST(0)), bytes); if (k != 2) fpop(); return; }
            if (op == 0xDF && k == 5) { fpush(load_int(a, 8)); return; }
            if (op == 0xDF && k == 7) { store_int(a, fround(ST(0)), 8); fpop(); return; }
            if (op == 0xDB && k == 5) { fpush(load80(a)); return; }
            if (op == 0xDB && k == 7) { store80(a, ST(0)); fpop(); return; }
            break;
        }
        }
        die("unsupported floating point instruction %02x /%d", op, k);
    }
    eip++;
    int i = b & 7, g = (b >> 3) & 7;
    if (op == 0xD8) { arith_st(g, ST(i)); return; }
    if (op == 0xDC || op == 0xDE) {
        if (op == 0xDE && b == 0xD9) { fcompare(ST(0), ST(1)); fpop(); fpop(); return; }
        if (g != 2 && g != 3) {
            int k = g >= 4 ? g ^ 1 : g;          /* sub/div are swapped in this form */
            ST(i) = fop(k, ST(i), ST(0)); if (op == 0xDE) fpop(); return;
        }
    }
    if (op == 0xD9) {
        if (g == 0) { double v = ST(i); fpush(v); return; }
        if (g == 1) { double v = ST(i); ST(i) = ST(0); ST(0) = v; return; }
        const double k[] = {1.0, 3.321928094887362, 1.4426950408889634, 3.141592653589793,
                            0.3010299956639812, 0.6931471805599453, 0.0};
        if (b >= 0xE8 && b <= 0xEE) { fpush(k[b - 0xE8]); return; }
        switch (b) {
        case 0xD0: return;
        case 0xE0: ST(0) = -ST(0); return;
        case 0xE1: ST(0) = fabs(ST(0)); return;
        case 0xE4: fcompare(ST(0), 0.0); return;
        case 0xE5: {                             /* FXAM */
            int c = fpclassify(ST(0));
            fcc = c == FP_NAN ? 0x100 : c == FP_INFINITE ? 0x500 : c == FP_ZERO ? 0x4000 : c == FP_SUBNORMAL ? 0x4400 : 0x400;
            if (signbit(ST(0))) fcc |= 0x200;
            return;
        }
        case 0xFA: ST(0) = sqrt(ST(0)); return;
        case 0xFC: ST(0) = fround(ST(0)); return;
        case 0xFE: ST(0) = sin(ST(0)); fcc &= ~0x400; return;
        case 0xFF: ST(0) = cos(ST(0)); fcc &= ~0x400; return;
        }
    }
    if ((op == 0xDA || op == 0xDB) && g < 4) {   /* FCMOVcc */
        int c = g == 0 ? cf : g == 1 ? zf : g == 2 ? cf || zf : PARITY;
        if (op == 0xDB) c = !c;
        if (c) ST(0) = ST(i);
        return;
    }
    if (op == 0xDA && b == 0xE9) { fcompare(ST(0), ST(1)); fpop(); fpop(); return; }
    if (op == 0xDB && b == 0xE2) { return; }
    if (op == 0xDB && b == 0xE3) { fcw = 0x37F; fcc = 0; ftop = 0; return; }
    if (op == 0xDB && (g == 5 || g == 6)) { fcomi_flags(ST(0), ST(i)); return; }
    if (op == 0xDF && (g == 5 || g == 6)) { fcomi_flags(ST(0), ST(i)); fpop(); return; }
    if (op == 0xDF && b == 0xE0) { wg(EAX, fcc | ftop << 11, 16); return; }
    if (op == 0xDD) {
        if (g == 0) return;
        if (g == 2 || g == 3) { ST(i) = ST(0); if (g == 3) fpop(); return; }
        if (g == 4 || g == 5) { fcompare(ST(0), ST(i)); if (g == 5) fpop(); return; }
    }
    die("unsupported floating point instruction %02x %02x", op, b);
}

static void step(void) {
    at = eip;
    uint8_t op = f8(); ModRM m; uint32_t v; int osize = 32, rep = 0;
    use_fs = 0;
    while (op == 0x66 || op == 0x64 || op == 0xF0 || op == 0x2E || op == 0x3E || op == 0x26 || op == 0x36 || op == 0xF2 || op == 0xF3) {
        if (op >= 0xF2 && op <= 0xF3) rep = op;
        if (op == 0x66) osize = 16; else if (op == 0x64) use_fs = 1;   /* other segments are flat */
        op = f8(); }
    if (osize == 16 && ((op >= 0x50 && op <= 0x7F) || (op >= 0xC2 && op <= 0xC3) || op >= 0xE8)
        && op != 0x69 && op != 0x6B && op != 0xF7 && op != 0xFF && op != 0xF6 && op != 0xFE)
        die("unsupported 16-bit form of 0x%02x", op);
    if (op < 0x40 && (op & 7) < 6) {             /* ADD OR ADC SBB AND SUB XOR CMP */
        int k = op >> 3, form = op & 7, n = (form & 1) ? osize : 8;
        if (form < 4) {
            m = modrm();
            uint32_t a = form < 2 ? rd(m, n) : rg(m.reg, n), b = form < 2 ? rg(m.reg, n) : rd(m, n);
            v = arith(k, a, b, n);
            if (k != 7) { if (form < 2) wr(m, v, n); else wg(m.reg, v, n); }
        } else { v = arith(k, rg(EAX, n), imm(n), n); if (k != 7) wg(EAX, v, n); }
        return;
    }
    if (op >= 0x40 && op <= 0x4F) {              /* INC / DEC leave CF alone */
        int keep = cf;
        wg(op & 7, arith(op < 0x48 ? 0 : 5, rg(op & 7, osize), 1, osize), osize); cf = keep; return; }
    if (op >= 0x50 && op <= 0x57) { push(r[op - 0x50]); return; }
    if (op >= 0x58 && op <= 0x5F) { v = pop(); r[op - 0x58] = v; return; }
    if (op >= 0x70 && op <= 0x7F) { v = s8(); if (cond(op & 15)) eip += v; return; }
    if (op >= 0xB0 && op <= 0xB7) { wg(op & 7, f8(), 8); return; }
    if (op >= 0xB8 && op <= 0xBF) { wg(op & 7, imm(osize), osize); return; }
    int n = (op & 1) ? osize : 8;                /* width for paired opcodes */
    if ((op >= 0xA4 && op <= 0xA7) || (op >= 0xAA && op <= 0xAF)) {   /* MOVS CMPS STOS LODS SCAS */
        int k = n / 8, kind = op & ~1;
        while (!rep || r[ECX]) {
            ModRM src = { 0, 0, 1, r[ESI] }, dst = { 0, 0, 1, r[EDI] };
            if (kind == 0xA4) { wr(dst, rd(src, n), n); r[ESI] += k; r[EDI] += k; }
            else if (kind == 0xA6) { arith(7, rd(src, n), rd(dst, n), n); r[ESI] += k; r[EDI] += k; }
            else if (kind == 0xAA) { wr(dst, rg(EAX, n), n); r[EDI] += k; }
            else if (kind == 0xAC) { wg(EAX, rd(src, n), n); r[ESI] += k; }
            else { arith(7, rg(EAX, n), rd(dst, n), n); r[EDI] += k; }
            if (!rep) break;
            r[ECX]--;
            if ((kind == 0xA6 || kind == 0xAE) && zf != (rep == 0xF3)) break;
        }
        return;
    }
    switch (op) {
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF: fpu(op); break;
    case 0x9B: break;                            /* FWAIT */
    case 0x9E: v = rg(4, 8); sf = v >> 7 & 1; zf = v >> 6 & 1; SET_PF(v >> 2 & 1); cf = v & 1; break;   /* SAHF */
    case 0x90: break;
    case 0xFC: break;                            /* CLD: already forward */
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
        v = r[EAX]; wg(EAX, r[op & 7], osize); wg(op & 7, v, osize); break;
    case 0x68: push(f32()); break;
    case 0x6A: push(s8()); break;
    case 0x69: case 0x6B:
        m = modrm(); v = op == 0x69 ? imm(osize) : s8(); wg(m.reg, imul(rd(m, osize), v, osize), osize); break;
    case 0x80: case 0x81: case 0x83:
        m = modrm(); v = op == 0x81 ? imm(n) : op == 0x83 ? s8() : f8();
        v = arith(m.reg, rd(m, n), v, n); if (m.reg != 7) wr(m, v, n); break;
    case 0x84: case 0x85: m = modrm(); arith(4, rd(m, n), rg(m.reg, n), n); break;
    case 0x86: case 0x87: m = modrm(); v = rd(m, n); wr(m, rg(m.reg, n), n); wg(m.reg, v, n); break;
    case 0x88: case 0x89: m = modrm(); wr(m, rg(m.reg, n), n); break;
    case 0x8A: case 0x8B: m = modrm(); wg(m.reg, rd(m, n), n); break;
    case 0x8D: if (use_fs) die("LEA with FS"); m = modrm(); if (!m.is_mem) die("bad LEA"); wg(m.reg, m.addr, osize); break;
    case 0x98: wg(EAX, (uint32_t)sx(rg(EAX, osize / 2), osize / 2), osize); break;
    case 0x99: wg(EDX, sx(rg(EAX, osize), osize) < 0 ? 0xFFFFFFFFu : 0, osize); break;
    case 0xA0: case 0xA1: v = f32(); if (use_fs) v = fs_addr(v); { ModRM a = { 0, 0, 1, v }; wg(EAX, rd(a, n), n); } break;
    case 0xA2: case 0xA3: v = f32(); if (use_fs) v = fs_addr(v); { ModRM a = { 0, 0, 1, v }; wr(a, rg(EAX, n), n); } break;
    case 0xA8: case 0xA9: arith(4, rg(EAX, n), imm(n), n); break;
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        m = modrm();
        int c = op < 0xD0 ? f8() : op < 0xD2 ? 1 : (int)rg(ECX, 8);
        wr(m, shift(m.reg, rd(m, n), c, n), n); break;
    }
    case 0xC2: { uint32_t k = imm(16); eip = pop(); r[ESP] += k; break; }
    case 0xC3: eip = pop(); break;
    case 0xC6: case 0xC7: m = modrm(); if (m.reg) die("unsupported C6/C7 form"); wr(m, imm(n), n); break;
    case 0xC9: r[ESP] = r[EBP]; r[EBP] = pop(); break;
    case 0xE8: v = f32(); push(eip); eip += v; break;
    case 0xE9: v = f32(); eip += v; break;
    case 0xEB: v = s8(); eip += v; break;
    case 0xF6: case 0xF7: m = modrm(); group3(m, n); break;
    case 0xFE: case 0xFF:
        m = modrm();
        if (m.reg < 2) { int keep = cf; wr(m, arith(m.reg ? 5 : 0, rd(m, n), 1, n), n); cf = keep; break; }
        if (op == 0xFE || osize == 16) die("unsupported FE/FF form");
        v = get(m);
        if (m.reg == 2) { push(eip); eip = v; }
        else if (m.reg == 4) eip = v;
        else if (m.reg == 6) push(v);
        else die("unsupported FF /%d", m.reg);
        break;
    case 0x0F: {
        uint8_t o2 = f8();
        if (o2 >= 0x80 && o2 <= 0x8F && osize == 32) { v = f32(); if (cond(o2 & 15)) eip += v; }
        else if (o2 >= 0x40 && o2 <= 0x4F) { m = modrm(); v = rd(m, osize); if (cond(o2 & 15)) wg(m.reg, v, osize); }
        else if (o2 >= 0x90 && o2 <= 0x9F) { m = modrm(); wr(m, cond(o2 & 15), 8); }
        else if (o2 == 0xB0 || o2 == 0xB1) {     /* CMPXCHG */
            int w = o2 == 0xB0 ? 8 : osize; m = modrm(); v = rd(m, w);
            arith(7, rg(EAX, w), v, w);
            if (zf) wr(m, rg(m.reg, w), w); else wg(EAX, v, w);
        }
        else if (o2 == 0x1F) { use_fs = 0; m = modrm(); }          /* multi-byte NOP */
        else if (o2 == 0xBC || o2 == 0xBD) {     /* BSF, BSR */
            m = modrm(); v = rd(m, osize); zf = !v;
            if (v) wg(m.reg, o2 == 0xBC ? __builtin_ctz(v) : 31 - __builtin_clz(v), osize);
        }
        else if (o2 == 0xA3 || o2 == 0xAB || o2 == 0xB3 || o2 == 0xBB || o2 == 0xBA) {   /* BT BTS BTR BTC */
            m = modrm(); int k = o2 == 0xBA ? m.reg - 4 : (o2 >> 3) - 0x14;
            uint32_t bit = o2 == 0xBA ? f8() : rg(m.reg, osize);
            if (k < 0 || k > 3) die("bad bit instruction");
            if (m.is_mem && o2 != 0xBA) m.addr += ((int32_t)sx(bit, osize) >> (osize == 32 ? 5 : 4)) * (osize / 8);
            bit &= osize - 1; v = rd(m, osize); cf = (v >> bit) & 1;
            if (k) wr(m, k == 1 ? v | 1u << bit : k == 2 ? v & ~(1u << bit) : v ^ 1u << bit, osize);
        }
        else if (o2 == 0xA4 || o2 == 0xA5 || o2 == 0xAC || o2 == 0xAD) {                 /* SHLD, SHRD */
            m = modrm(); int c = ((o2 & 1) ? rg(ECX, 8) : f8()) & 31;
            if (osize != 32) die("16-bit SHLD/SHRD is not supported");
            if (c) {
                uint32_t x = rd(m, 32), y = r[m.reg], res;
                if (o2 < 0xAC) { res = x << c | y >> (32 - c); cf = x >> (32 - c) & 1; }
                else { res = x >> c | y << (32 - c); cf = x >> (c - 1) & 1; }
                of = (res ^ x) >> 31; result_flags(res, 32); wr(m, res, 32);
            }
        }
        else if (o2 >= 0xC8 && o2 <= 0xCF) r[o2 & 7] = __builtin_bswap32(r[o2 & 7]);
        else if (o2 == 0xC0 || o2 == 0xC1) {     /* XADD */
            int w = o2 == 0xC0 ? 8 : osize; m = modrm(); v = rd(m, w);
            uint32_t total = arith(0, v, rg(m.reg, w), w); wg(m.reg, v, w); wr(m, total, w);
        }
        else if (o2 == 0xAF) { m = modrm(); wg(m.reg, imul(rg(m.reg, osize), rd(m, osize), osize), osize); }
        else if (o2 == 0xB6 || o2 == 0xB7) { m = modrm(); wg(m.reg, rd(m, o2 == 0xB6 ? 8 : 16), osize); }
        else if (o2 == 0xBE || o2 == 0xBF) {
            int from = o2 == 0xBE ? 8 : 16; m = modrm(); wg(m.reg, (uint32_t)sx(rd(m, from), from), osize);
        } else die("unsupported instruction 0x0f 0x%02x", o2);
        break;
    }
    default: die("unsupported instruction 0x%02x", op);
    }
}
static void run(void) { run_until(SENTINEL); quit((int)r[EAX]); }

int main(int argc, char **argv) {
    const char *prog = argv[argc - 1];
    if (argc == 3 && !strcmp(argv[1], "--files=allow")) file_policy = ALLOW;
    else if (argc == 3 && !strcmp(argv[1], "--files=ask")) file_policy = ASK;
    else if (argc == 3 && !strcmp(argv[1], "--files=block")) file_policy = BLOCK;
    else if (argc != 2) {
        fprintf(stderr, "usage: %s [--files=allow|ask|block] program.exe\n", argv[0]); return 1; }
    ui = getenv("EXE_UI") != NULL;
    static char err_buf[1 << 14];
    if (ui) setvbuf(stderr, err_buf, _IOLBF, sizeof err_buf);
    if (ui) atexit(report);
    load(prog); run(); return 0;
}
