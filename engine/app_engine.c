/* Tiny PE32 loader + x86 interpreter. Unknown things stop with a message. */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
static uint8_t *ptr(uint32_t addr, uint32_t len) {
    uint32_t off = addr - base;
    if (off >= MEM_SIZE || len > MEM_SIZE - off) die("bad memory access 0x%08x", addr);
    return mem + off;
}
/* assumes a little-endian host (ARM Android and x86 are) */
static uint32_t rd32(uint32_t a) { uint32_t v; memcpy(&v, ptr(a, 4), 4); return v; }
static void wr32(uint32_t a, uint32_t v) { memcpy(ptr(a, 4), &v, 4); }
static void push(uint32_t v) { r[ESP] -= 4; wr32(r[ESP], v); }
static uint32_t pop(void) { uint32_t v = rd32(r[ESP]); r[ESP] += 4; return v; }
static uint8_t f8(void) { return *ptr(eip++, 1); }
static uint32_t f32(void) { uint32_t v = rd32(eip); eip += 4; return v; }
static uint32_t s8(void) { return (uint32_t)(int32_t)(int8_t)f8(); }

typedef struct { int reg, rm, is_mem; uint32_t addr; } ModRM;
static ModRM modrm(void) {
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
    return m;
}
static uint32_t get(ModRM m) { return m.is_mem ? rd32(m.addr) : r[m.rm]; }
static void set(ModRM m, uint32_t v) { if (m.is_mem) wr32(m.addr, v); else r[m.rm] = v; }

static int cf, sf, of, pf;
static void result_flags(uint32_t v, int bits) {
    uint32_t mask = bits == 32 ? 0xFFFFFFFFu : (1u << bits) - 1;
    zf = (v & mask) == 0; sf = (v >> (bits - 1)) & 1; pf = !__builtin_parity(v & 0xFF);
}
/* 0 ADD, 1 OR, 2 ADC, 3 SBB, 4 AND, 5 SUB, 6 XOR, 7 CMP */
static uint32_t arith(int op, uint32_t a, uint32_t b, int bits) {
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
static void alu(int op, uint32_t a, uint32_t b, ModRM *dst, int reg) {
    uint32_t v = arith(op, a, b, 32);
    if (op != 7) { if (dst) set(*dst, v); else r[reg] = v; }
}
/* the 16 x86 conditions, used by Jcc, SETcc and CMOVcc */
static int cond(int c) {
    int t;
    switch (c >> 1) {
    case 0: t = of; break;              case 1: t = cf; break;
    case 2: t = zf; break;              case 3: t = cf || zf; break;
    case 4: t = sf; break;              case 5: t = pf; break;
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
        if (n > 1 && line[0] == 2) return line[1];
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
    mkdir("sandbox", 0700);
    int dir = open("sandbox", O_RDONLY | O_DIRECTORY | O_NOFOLLOW), fd = -1;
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
    if (kind != 0 && kind != 1 && kind != 4) die("unsupported MessageBox type %d", kind);
    if (ui) {
        fprintf(stderr, "\001BOX\t%d\t", kind);
        show(stderr, title ? str(title) : "Error"); fputc('\t', stderr);
        if (text) show(stderr, str(text));
        fputc('\n', stderr);
        int c = reply();
        if (!c) { last_error = 6; return 0; }
        return kind == 0 ? 1 : kind == 1 ? (c == 'y' ? 1 : 2) : (c == 'y' ? 6 : 7);
    }
    FILE *t = fopen("/dev/tty", "r+");
    if (!t) { last_error = 6; return 0; }
    fputs("\n+-- ", t); show(t, title ? str(title) : "Error");
    fputs("\n| ", t); if (text) show(t, str(text));
    const char *ask = kind == 4 ? "[y] Yes  [n] No" : kind == 1 ? "[o] OK  [c] Cancel" : "[Enter] OK";
    uint32_t res = 0; char line[16];
    while (!res) {
        fprintf(t, "\n+-- %s: ", ask); fflush(t);
        if (!fgets(line, sizeof line, t)) break;
        char c = line[0] | 32;
        if (kind == 0) res = 1;
        else if (kind == 1) res = c == 'o' ? 1 : c == 'c' ? 2 : 0;
        else res = c == 'y' ? 6 : c == 'n' ? 7 : 0;
    }
    fclose(t);
    return res;
}
static void call_api(int id) {
    const char *n = api[id];
    uint32_t ret = pop(), result; int args;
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
    uint32_t imp = F(opt + 104, 4);
    for (uint32_t d = base + imp; imp && rd32(d + 12); d += 20) {
        uint32_t iat = base + rd32(d + 16);
        uint32_t names = rd32(d) ? base + rd32(d) : iat;
        for (; rd32(names); names += 4, iat += 4) {
            uint32_t e = rd32(names);
            if (napi == MAX_API) die("too many imports");
            if (e >> 31) snprintf(api[napi], 64, "ordinal %u", e & 0xFFFF);
            else snprintf(api[napi], 64, "%s", str(base + e + 2));
            wr32(iat, API_BASE + napi++);
        }
    }
    eip = base + F(opt + 16, 4);
    r[ESP] = base + MEM_SIZE - 64;
}

static void run(void) {
    for (;;) {
        if (eip >= API_BASE) {
            if (eip - API_BASE >= (uint32_t)napi) die("jump to nowhere");
            call_api(eip - API_BASE); continue;
        }
        at = eip;
        uint8_t op = f8(); ModRM m; uint32_t v;
        if (op >= 0x50 && op <= 0x57) { push(r[op - 0x50]); continue; }
        if (op >= 0x58 && op <= 0x5F) { v = pop(); r[op - 0x58] = v; continue; }
        if (op >= 0xB8 && op <= 0xBF) { r[op - 0xB8] = f32(); continue; }
        if (op >= 0x40 && op <= 0x4F) {          /* INC / DEC leave CF alone */
            int keep = cf;
            r[op & 7] = arith(op < 0x48 ? 0 : 5, r[op & 7], 1, 32); cf = keep; continue; }
        if (op >= 0x70 && op <= 0x7F) { v = s8(); if (cond(op & 15)) eip += v; continue; }
        if (op < 0x40 && (op & 7) == 5) { alu(op >> 3, r[EAX], f32(), NULL, EAX); continue; }
        switch (op) {
        case 0xA1: r[EAX] = rd32(f32()); break;             /* MOV EAX, [addr] */
        case 0xA3: wr32(f32(), r[EAX]); break;
        case 0x0F: {
            uint8_t o2 = f8();
            if (o2 >= 0x80 && o2 <= 0x8F) { v = f32(); if (cond(o2 & 15)) eip += v; }
            else if (o2 >= 0x40 && o2 <= 0x4F) { m = modrm(); v = get(m); if (cond(o2 & 15)) r[m.reg] = v; }
            else if (o2 >= 0x90 && o2 <= 0x9F) {
                m = modrm(); uint8_t b = cond(o2 & 15);
                if (m.is_mem) *ptr(m.addr, 1) = b;
                else { int sh = m.rm > 3 ? 8 : 0; r[m.rm & 3] = (r[m.rm & 3] & ~(0xFFu << sh)) | ((uint32_t)b << sh); }
            } else die("unsupported instruction 0x0f 0x%02x", o2);
            break;
        }
        case 0x90: break;
        case 0x3C: arith(7, r[EAX], f8(), 8); break;                 /* CMP AL, imm8 */
        case 0x8A: {                                             /* MOV r8, r/m8 */
            m = modrm();
            uint8_t b = m.is_mem ? *ptr(m.addr, 1) : (uint8_t)(r[m.rm & 3] >> (m.rm > 3 ? 8 : 0));
            int sh = m.reg > 3 ? 8 : 0;
            r[m.reg & 3] = (r[m.reg & 3] & ~(0xFFu << sh)) | ((uint32_t)b << sh);
            break;
        }
        case 0x68: push(f32()); break;
        case 0x6A: push(s8()); break;
        case 0x89: m = modrm(); set(m, r[m.reg]); break;
        case 0x8B: m = modrm(); r[m.reg] = get(m); break;
        case 0x8D: m = modrm(); if (!m.is_mem) die("bad LEA"); r[m.reg] = m.addr; break;
        case 0xC7: m = modrm(); if (m.reg) die("unsupported C7 /%d", m.reg); set(m, f32()); break;
        case 0x01: case 0x09: case 0x11: case 0x19: case 0x21: case 0x29: case 0x31: case 0x39:
            m = modrm(); alu(op >> 3, get(m), r[m.reg], &m, 0); break;
        case 0x03: case 0x0B: case 0x13: case 0x1B: case 0x23: case 0x2B: case 0x33: case 0x3B:
            m = modrm(); alu(op >> 3, r[m.reg], get(m), NULL, m.reg); break;
        case 0x81: case 0x83:
            m = modrm(); v = op == 0x81 ? f32() : s8(); alu(m.reg, get(m), v, &m, 0); break;
        case 0x85: m = modrm(); arith(4, get(m), r[m.reg], 32); break;
        case 0xEB: v = s8(); eip += v; break;
        case 0xE9: v = f32(); eip += v; break;
        case 0xE8: v = f32(); push(eip); eip += v; break;
        case 0xC3: eip = pop(); break;
        case 0xC9: r[ESP] = r[EBP]; r[EBP] = pop(); break;
        case 0xFF:
            m = modrm(); v = get(m);
            if (m.reg == 2) { push(eip); eip = v; }
            else if (m.reg == 4) eip = v;
            else if (m.reg == 6) push(v);
            else die("unsupported FF /%d", m.reg);
            break;
        default: die("unsupported instruction 0x%02x", op);
        }
    }
}

int main(int argc, char **argv) {
    const char *prog = argv[argc - 1];
    if (argc == 3 && !strcmp(argv[1], "--files=allow")) file_policy = ALLOW;
    else if (argc == 3 && !strcmp(argv[1], "--files=ask")) file_policy = ASK;
    else if (argc == 3 && !strcmp(argv[1], "--files=block")) file_policy = BLOCK;
    else if (argc != 2) {
        fprintf(stderr, "usage: %s [--files=allow|ask|block] program.exe\n", argv[0]); return 1; }
    ui = getenv("EXE_UI") != NULL;
    load(prog); run(); return 0;
}
