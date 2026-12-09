/**
 * @file unit.c
 * @brief whoson's unit and scenario tests, built and run on z/OS.
 *
 * SPDX-License-Identifier: MIT
 * SPDX-FileCopyrightText: 2026 Sean Kurtz
 *
 * @details This file compiles whoson.c itself, with its three test seams
 * (CB_PTR, PS_GETPSENT, PS_COMMAND) pointed at stand-ins:
 *
 * - common storage is a static 8 MB buffer in which the tests lay out a PSA
 *   pointer, a CVT, an ASVT and ASCB/CSCB/ASSB blocks, big-endian and with
 *   EBCDIC names, as z/OS has them. An address outside the buffer, below 16,
 *   or inside a hole the test declares raises SIGSEGV synchronously, which
 *   is what a read of a freed block does on z/OS, so whoson's own guard has
 *   to turn it into a skipped row;
 * - the process table is an array the test fills;
 * - ps is /bin/sh running `cat` of a file the test writes, followed by an
 *   exit status the test chooses, or a path that does not exist.
 *
 * Everything else is real: the C runtime, __e2a_l(), file tags, character
 * conversion, spawn(), getpwuid(). tests/run.sh runs this binary under the
 * Language Environment heap checker, so every path exercised here -- error
 * paths included -- is also checked for leaks and heap damage.
 *
 * Output is TAP-like: "ok N - name" or "not ok N - name" with the reason, and
 * a last line "unit: P passed, F failed".
 */

#include <sys/ps.h>

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

static uintptr_t fake_cb(uint32_t addr, size_t len);
static int fake_getpsent(int token, W_PSPROC *ps, size_t len);
static const char *const *fake_ps_argv(void);

#define CB_PTR(addr, len) fake_cb((addr), (len))
#define PS_GETPSENT fake_getpsent
#define PS_ARGV fake_ps_argv()
// NOLINTNEXTLINE(readability-identifier-naming): renames whoson's main.
#define main whoson_main
int whoson_main(int argc, char **argv);
// NOLINTNEXTLINE(bugprone-suspicious-include): the unit under test.
#include "../whoson.c"
#undef main

#include <limits.h>
#include <sys/types.h>

/* ---------------------------------------------------------------------- */
/* The test framework.                                                    */

static int n_pass;
static int n_fail;
static int n_test;
static bool cur_failed;
static char cur_why[512];

static void flush_stdout(void);

/** @brief Record a failed check; the first reason is the one reported. */
static void fail_at(int line, const char *fmt, ...) PRINTFLIKE(2, 3);

static void fail_at(int line, const char *fmt, ...) {
    va_list ap;
    int n;

    if (cur_failed)
        return;
    cur_failed = true;
    n = snprintf(cur_why, sizeof(cur_why), "line %d: ", line);
    if (n < 0 || (size_t)n >= sizeof(cur_why))
        return;
    va_start(ap, fmt);
    vsnprintf(cur_why + n, sizeof(cur_why) - (size_t)n, fmt, ap);
    va_end(ap);
}

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond))                                                           \
            fail_at(__LINE__, "%s", #cond);                                    \
    } while (0)
#define CHECK_EQ_INT(got, want)                                                \
    do {                                                                       \
        long long g_ = (long long)(got);                                       \
        long long w_ = (long long)(want);                                      \
        if (g_ != w_)                                                          \
            fail_at(__LINE__, "%s == %lld, want %lld", #got, g_, w_);          \
    } while (0)
#define CHECK_STR(got, want)                                                   \
    do {                                                                       \
        const char *g_ = (got);                                                \
        const char *w_ = (want);                                               \
        if (g_ == nullptr || strcmp(g_, w_) != 0)                              \
            fail_at(__LINE__, "%s == [%s], want [%s]", #got,                   \
                    g_ ? g_ : "(null)", w_);                                   \
    } while (0)
#define CHECK_HAS(hay, needle)                                                 \
    do {                                                                       \
        if (strstr((hay), (needle)) == nullptr)                                \
            fail_at(__LINE__, "[%.200s] lacks [%s]", (hay), (needle));         \
    } while (0)

/** @brief Run one test function and print its result line. */
static void run_test(const char *name, void (*fn)(void)) {
    cur_failed = false;
    cur_why[0] = '\0';
    n_test++;
    fn();
    if (cur_failed) {
        n_fail++;
        printf("not ok %d - %s\n#   %s\n", n_test, name, cur_why);
    } else {
        n_pass++;
        printf("ok %d - %s\n", n_test, name);
    }
    flush_stdout();
}

#define TEST(fn) run_test(#fn, fn)

/** @brief fflush(stdout). On z/OS stdout is a macro over a fixed address,
 * which the analyzer reports at every use; this is the one place. */
static void flush_stdout(void) {
    // NOLINTNEXTLINE(clang-analyzer-core.FixedAddressDereference): stdout.
    fflush(stdout);
}

/** @brief Point target at newfd, and return a copy of what target was, or
 * -1 (the test fails) when either descriptor is unusable. */
static int redirect(int target, int newfd) {
    int saved;

    flush_stdout();
    if (newfd < 0) {
        fail_at(__LINE__, "no descriptor to redirect to: %s", strerror(errno));
        return -1;
    }
    saved = dup(target);
    if (saved < 0 || dup2(newfd, target) < 0) {
        fail_at(__LINE__, "cannot redirect %d: %s", target, strerror(errno));
        if (saved >= 0)
            close(saved);
        return -1;
    }
    return saved;
}

/** @brief Undo redirect(). */
static void restore(int target, int saved) {
    if (saved < 0)
        return;
    flush_stdout();
    dup2(saved, target);
    close(saved);
}

/** @brief Send stderr to /dev/null; restore() it afterwards. */
static int stderr_off(void) {
    int devnull = open("/dev/null", O_WRONLY);
    int saved = redirect(STDERR_FILENO, devnull);

    if (devnull >= 0)
        close(devnull);
    return saved;
}

/* ---------------------------------------------------------------------- */
/* Common storage.                                                        */

static constexpr uint32_t fk_size = 0x800000U;
static constexpr uint32_t fk_cvt = 0x1000U;
static constexpr uint32_t fk_asvt = 0x2000U;
static constexpr uint32_t fk_ascb = 0x100000U;
static constexpr uint32_t fk_cscb = 0x300000U;
static constexpr uint32_t fk_assb = 0x400000U;
static constexpr uint32_t fk_names = 0x600000U;
static constexpr unsigned fk_max_asid = 4096;

alignas(8) static unsigned char fk_mem[fk_size];
alignas(8) static unsigned char fk_dummy[8];
static uint32_t fk_hole_lo;
static uint32_t fk_hole_hi;
static unsigned long fk_faults;

static uintptr_t fake_cb(uint32_t addr, size_t len) {
    uint64_t end = (uint64_t)addr + len;

    if (addr < 16 || end > fk_size || (addr < fk_hole_hi && end > fk_hole_lo)) {
        fk_faults++;
        /* What z/OS does for a read of storage that is gone: a
         * synchronous SIGSEGV, which whoson's guard catches. Unguarded,
         * the handler exits; with no handler, the process dies. */
        raise(SIGSEGV);
        return (uintptr_t)fk_dummy;
    }
    return (uintptr_t)(fk_mem + addr);
}

static void be8(uint32_t a, uint8_t v) {
    fk_mem[a] = v;
}

static void be16(uint32_t a, uint16_t v) {
    fk_mem[a] = (unsigned char)(v >> 8);
    fk_mem[a + 1] = (unsigned char)v;
}

static void be32(uint32_t a, uint32_t v) {
    be16(a, (uint16_t)(v >> 16));
    be16(a + 2, (uint16_t)v);
}

static void be64(uint32_t a, uint64_t v) {
    be32(a, (uint32_t)(v >> 32));
    be32(a + 4, (uint32_t)v);
}

/** @brief Store an 8-byte EBCDIC name, blank-padded, as MVS does. */
static void ebc_name(uint32_t a, const char *name) {
    char tmp[8];
    size_t len = strlen(name);

    memset(tmp, ' ', sizeof(tmp));
    memcpy(tmp, name, len < sizeof(tmp) ? len : sizeof(tmp));
    __a2e_l(tmp, sizeof(tmp));
    memcpy(fk_mem + a, tmp, sizeof(tmp));
}

static uint32_t ascb_at(unsigned asid) {
    return fk_ascb + (asid - 1) * 0x200U;
}

static uint32_t cscb_at(unsigned asid) {
    return fk_cscb + (asid - 1) * 0x100U;
}

static uint32_t assb_at(unsigned asid) {
    return fk_assb + (asid - 1) * 0x200U;
}

static uint32_t jbni_at(unsigned asid) {
    return fk_names + (asid - 1) * 0x20U;
}

static uint32_t jbns_at(unsigned asid) {
    return jbni_at(asid) + 0x10U;
}

static uint32_t entry_at(unsigned asid) {
    return fk_asvt + asvt_enty_off + 4U * (asid - 1);
}

/** @brief An empty system: PSA -> CVT -> ASVT with maxu free entries. */
static void fk_reset(unsigned maxu) {
    memset(fk_mem, 0, sizeof(fk_mem));
    fk_hole_lo = fk_hole_hi = 0;
    fk_faults = 0;
    be32(16, fk_cvt);
    be32(fk_cvt + cvt_asvt_off, fk_asvt);
    be32(fk_asvt + asvt_acronym_off, asvt_acronym);
    be32(fk_asvt + asvt_maxu_off, maxu);
}

static void fk_hole(uint32_t lo, uint32_t hi) {
    fk_hole_lo = lo;
    fk_hole_hi = hi;
}

/** @brief One address space, as the walk sees it. */
typedef struct fk_space {
    unsigned asid;    /**< 1..fk_max_asid */
    const char *jbni; /**< job name, nullptr for a zero pointer */
    const char *jbns; /**< started-as name, nullptr for a zero pointer */
    bool cscb;        /**< has a CSCB */
    const char *key;  /**< CHKEY */
    const char *cls;  /**< CHCLS */
    uint8_t trkid;    /**< CHTRKID */
    uint8_t chact;    /**< CHACT */
    uint32_t chunit;  /**< CHUNIT */
    uint32_t tsb;     /**< ASCBTSB */
    uint64_t ejst;    /**< TCB microseconds */
    uint64_t srbt;    /**< SRB microseconds */
    bool assb;        /**< has an ASSB */
    uint64_t asst;    /**< preemptable SRB microseconds */
    uint8_t cs2;      /**< ASCBCS2 */
    uint8_t flg3;     /**< ASCBFLG3 */
} fk_space;

static void fk_add(const fk_space *sp) {
    uint32_t a = ascb_at(sp->asid);

    be32(entry_at(sp->asid), a);
    be32(a, ascb_acronym);
    be16(a + (uint32_t)offsetof(ascb, ascbasid), (uint16_t)sp->asid);
    be32(a + (uint32_t)offsetof(ascb, ascbtsb), sp->tsb);
    be64(a + (uint32_t)offsetof(ascb, ascbejst), sp->ejst << 12);
    be64(a + (uint32_t)offsetof(ascb, ascbsrbt), sp->srbt << 12);
    be8(a + ascb_cs2_off, sp->cs2);
    be8(a + ascb_flg3_off, sp->flg3);
    if (sp->jbni != nullptr) {
        ebc_name(jbni_at(sp->asid), sp->jbni);
        be32(a + (uint32_t)offsetof(ascb, ascbjbni), jbni_at(sp->asid));
    }
    if (sp->jbns != nullptr) {
        ebc_name(jbns_at(sp->asid), sp->jbns);
        be32(a + (uint32_t)offsetof(ascb, ascbjbns), jbns_at(sp->asid));
    }
    if (sp->cscb) {
        uint32_t c = cscb_at(sp->asid);

        be32(a + (uint32_t)offsetof(ascb, ascbcscb), c);
        be8(c + (uint32_t)offsetof(cscb, chact), sp->chact);
        ebc_name(c + (uint32_t)offsetof(cscb, chkey),
                 sp->key != nullptr ? sp->key : "");
        ebc_name(c + (uint32_t)offsetof(cscb, chcls),
                 sp->cls != nullptr ? sp->cls : "");
        be32(c + (uint32_t)offsetof(cscb, chunit), sp->chunit);
        be8(c + (uint32_t)offsetof(cscb, chtrkid), sp->trkid);
        be16(c + (uint32_t)offsetof(cscb, chasid), (uint16_t)sp->asid);
        be32(c + (uint32_t)offsetof(cscb, chcscbid), cscb_acronym);
    }
    if (sp->assb) {
        uint32_t s = assb_at(sp->asid);

        be32(a + (uint32_t)offsetof(ascb, ascbassb), s);
        be32(s, assb_acronym);
        be64(s + (uint32_t)offsetof(assb, assbasst), sp->asst << 12);
    }
}

/** @brief A TSO/E user with a CSCB, the common case. */
static void fk_tso(unsigned asid, const char *user, const char *proc,
                   uint64_t us) {
    fk_space sp = {.asid = asid,
                   .jbns = user,
                   .cscb = true,
                   .key = user,
                   .cls = proc,
                   .trkid = CSCB_TRKID_TSO,
                   .tsb = 0x00F00000U,
                   .ejst = us};

    fk_add(&sp);
}

/* ---------------------------------------------------------------------- */
/* The process table and ps.                                              */

typedef struct fk_proc {
    pid_t pid;
    pid_t ppid;
    uid_t euid;
    const char *path; /**< nullptr: the service returns no path */
} fk_proc;

static fk_proc fk_procs[16384];
static size_t fk_nprocs;
static int fk_ps_errno;

static int fake_getpsent(int token, W_PSPROC *ps, size_t len) {
    const fk_proc *p;

    if (fk_ps_errno != 0) {
        errno = fk_ps_errno;
        return -1;
    }
    if (len < sizeof(*ps) || token < 0 || (size_t)token >= fk_nprocs)
        return 0;
    p = &fk_procs[token];
    ps->ps_pid = p->pid;
    ps->ps_ppid = p->ppid;
    ps->ps_euid = p->euid;
    if (p->path != nullptr && ps->ps_pathptr != nullptr && ps->ps_pathlen > 0) {
        size_t n = strlen(p->path);

        if (n >= (size_t)ps->ps_pathlen)
            n = (size_t)ps->ps_pathlen - 1;
        memcpy(ps->ps_pathptr, p->path, n);
        ps->ps_pathptr[n] = '\0';
        ps->ps_pathlen = (int)n;
    } else {
        ps->ps_pathlen = 0; /* and the buffer is left as it was */
    }
    return token + 1;
}

static void fk_proc_add(pid_t pid, pid_t ppid, uid_t euid, const char *path) {
    if (fk_nprocs < sizeof(fk_procs) / sizeof(fk_procs[0]))
        fk_procs[fk_nprocs++] = (fk_proc){pid, ppid, euid, path};
}

static char tmpdir[PATH_MAX];
static char ps_file[PATH_MAX + 32];
static char ps_cmd[2 * PATH_MAX + 64];
static int ps_exit;
static const char *ps_path = "/bin/sh";
static const char *ps_args[4];

static const char *ps_tail;

static const char *const *fake_ps_argv(void) {
    if (ps_tail != nullptr)
        snprintf(ps_cmd, sizeof(ps_cmd), "cat '%s'; %s", ps_file, ps_tail);
    else
        snprintf(ps_cmd, sizeof(ps_cmd), "cat '%s'; exit %d", ps_file, ps_exit);
    ps_args[0] = ps_path;
    ps_args[1] = "-c";
    ps_args[2] = ps_cmd;
    ps_args[3] = nullptr;
    return ps_args;
}

/** @brief Write raw bytes to a file tagged as text in ccsid, so cat knows
 * what it holds and converts it for the pipe as ps would write it. */
static void write_file(const char *path, const char *data, size_t len,
                       unsigned short ccsid) {
    int fd;

    unlink(path);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        fail_at(__LINE__, "cannot create %s: %s", path, strerror(errno));
        return;
    }
    (void)tag_fd(fd, ccsid);
    (void)set_cvt(fd, SETCVTOFF, 0, 0);
    if (write_all(fd, data, len) != 0)
        fail_at(__LINE__, "cannot write %s", path);
    output_failed = false;
    close(fd);
}

/** @brief What ps prints next, and how it exits. */
static void fk_ps(const char *text, int status) {
    write_file(ps_file, text, strlen(text), 819);
    ps_exit = status;
}

/** @brief Same as fk_ps(), but the bytes are EBCDIC, as an untagged ps pipe
 * carries them. */
static void fk_ps_ebcdic(const char *text) {
    size_t len = strlen(text);
    char *e = malloc(len + 1);

    if (e == nullptr)
        return;
    memcpy(e, text, len + 1);
    __a2e_l(e, len);
    write_file(ps_file, e, len, 1047);
    free(e);
    ps_exit = 0;
}

/* ---------------------------------------------------------------------- */
/* Running whoson's main.                                                 */

typedef struct result {
    int status;
    char out[1 << 20];
    size_t outlen;
    char err[1 << 16];
    size_t errlen;
    unsigned short out_ccsid;
} result;

static result res;

/** @brief Read a file's raw bytes, with conversion off. */
static size_t read_raw(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY);
    size_t len = 0;

    if (fd < 0)
        return 0;
    (void)set_cvt(fd, SETCVTOFF, 0, 0);
    while (len + 1 < cap) {
        ssize_t n = read(fd, buf + len, cap - 1 - len);

        if (n <= 0)
            break;
        len += (size_t)n;
    }
    buf[len] = '\0';
    close(fd);
    return len;
}

static unsigned short file_ccsid(const char *path) {
    struct stat st;

    if (stat(path, &st) != 0)
        return 0;
    return st.st_tag.ft_ccsid;
}

/** @brief Run whoson's main with stdout and stderr captured in fresh,
 * untagged regular files, so its output arrives as ASCII. */
static void run_whoson(int argc, char **argv) {
    char outp[PATH_MAX + 32];
    char errp[PATH_MAX + 32];
    int saved_out;
    int saved_err;
    int fo;
    int fe;

    snprintf(outp, sizeof(outp), "%s/unit.out", tmpdir);
    snprintf(errp, sizeof(errp), "%s/unit.err", tmpdir);
    unlink(outp);
    unlink(errp);
    fo = open(outp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    fe = open(errp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    saved_out = redirect(STDOUT_FILENO, fo);
    saved_err = redirect(STDERR_FILENO, fe);
    if (fo >= 0)
        close(fo);
    if (fe >= 0)
        close(fe);
    output_failed = false;
    if (saved_out >= 0 && saved_err >= 0)
        res.status = whoson_main(argc, argv);
    else
        res.status = -1;
    restore(STDOUT_FILENO, saved_out);
    restore(STDERR_FILENO, saved_err);
    res.outlen = read_raw(outp, res.out, sizeof(res.out));
    res.errlen = read_raw(errp, res.err, sizeof(res.err));
    res.out_ccsid = file_ccsid(outp);
    unlink(outp);
    unlink(errp);
}

static void run0(void) {
    char *argv[] = {(char *)"whoson", nullptr};

    run_whoson(1, argv);
}

static size_t count_lines(const char *s) {
    size_t n = 0;

    for (; *s != '\0'; s++)
        if (*s == '\n')
            n++;
    return n;
}

/** @brief The table line whoson prints for these fields. */
static const char *line_for(const char *user, const char *type,
                            const char *asid, const char *job,
                            const char *logon, const char *pid,
                            const char *cpu) {
    static char buf[256];

    snprintf(buf, sizeof(buf),
             "%-8.8s %-6.6s %-4.4s %-8.8s %-10.10s %-8.8s %s\n", user, type,
             asid, job, logon, pid, cpu);
    return buf;
}

static const char header[] =
    "USER     TYPE   ASID JOBNAME  LOGONPROC  PID      CPU\n";

/** @brief A uid with no user, so the table shows it as a number. */
static uid_t ghost_uid;
static char ghost_name[16];

/** @brief The minimal system the walk accepts: one TSO user, a process
 * table with init, and a ps that lists it. */
static void fk_minimal(void) {
    fk_reset(4);
    fk_tso(1, "ALICE", "PROCA", 1000000);
    fk_nprocs = 0;
    fk_ps_errno = 0;
    fk_proc_add(1, 0, 0, "/usr/sbin/init");
    fk_ps("  PID ASID\n    1   1\n", 0);
}

/* ---------------------------------------------------------------------- */
/* Pure functions.                                                        */

static const char *cpu(uint64_t us) {
    static char buf[cpu_len];

    fmt_cpu(us, buf, sizeof(buf));
    return buf;
}

static void fmt_cpu_boundaries(void) {
    CHECK_STR(cpu(0), "0.00s");
    CHECK_STR(cpu(4999), "0.00s");
    CHECK_STR(cpu(5000), "0.01s");
    CHECK_STR(cpu(2340000), "2.34s");
    CHECK_STR(cpu(59994999), "59.99s");
    CHECK_STR(cpu(59995000), "1m00s");
    CHECK_STR(cpu(751000000), "12m31s");
    CHECK_STR(cpu(3599994999ULL), "59m59s");
    CHECK_STR(cpu(3600000000ULL), "1h00m");
    CHECK_STR(cpu(3723000000ULL), "1h02m");
    CHECK_STR(cpu(86399000000ULL), "23h59m");
    CHECK_STR(cpu(86400000000ULL), "1d00h");
    CHECK_STR(cpu(273600000000ULL), "3d04h");
}

static void fmt_cpu_extremes(void) {
    char small[4];
    char exact[cpu_len];

    /* The largest TOD accumulator, shifted as scan_one() shifts it. */
    fmt_cpu(UINT64_MAX >> 12, exact, sizeof(exact));
    CHECK(strlen(exact) < sizeof(exact) - 1);
    CHECK(exact[strlen(exact) - 1] == 'h');
    /* A buffer too small truncates; it never overruns. */
    memset(small, 'x', sizeof(small));
    fmt_cpu(751000000, small, sizeof(small));
    CHECK_STR(small, "12m");
}

static void zosmf_procs(void) {
    unsetenv("WHOSON_ZOSMF_PROCS");
    CHECK(logon_is_zosmf("IZUFPROC"));
    CHECK(!logon_is_zosmf("IZUFPRO"));
    CHECK(!logon_is_zosmf("IZUFPROCX"));
    CHECK(!logon_is_zosmf(""));
    CHECK(!logon_is_zosmf(nullptr));
    setenv("WHOSON_ZOSMF_PROCS", "", 1);
    CHECK(logon_is_zosmf("IZUFPROC"));
    setenv("WHOSON_ZOSMF_PROCS", " MYPROC ,\tOTHER\t,,", 1);
    CHECK(logon_is_zosmf("MYPROC"));
    CHECK(logon_is_zosmf("OTHER"));
    CHECK(!logon_is_zosmf("IZUFPROC"));
    CHECK(!logon_is_zosmf("MYPRO"));
    CHECK(!logon_is_zosmf(" MYPROC"));
    setenv("WHOSON_ZOSMF_PROCS", ",,,", 1);
    CHECK(!logon_is_zosmf("IZUFPROC"));
    setenv("WHOSON_ZOSMF_PROCS", "A,IZUFPROC", 1);
    CHECK(logon_is_zosmf("IZUFPROC"));
    unsetenv("WHOSON_ZOSMF_PROCS");
}

static void zosmf_procs_huge(void) {
    /* LE's setenv() refuses a value of 1 MB (EDC5048I); 32 KB is far past
     * anything a configuration would hold. */
    size_t n = 32000;
    char *big = malloc(n + 16);
    size_t i;

    if (big == nullptr) {
        fail_at(__LINE__, "out of memory");
        return;
    }
    for (i = 0; i < n; i++)
        big[i] = (i % 9 == 8) ? ',' : 'Q';
    memcpy(big + n, ",IZUFPROC", 10);
    if (setenv("WHOSON_ZOSMF_PROCS", big, 1) != 0) {
        fail_at(__LINE__, "setenv of %zu bytes: %s", n, strerror(errno));
        free(big);
        return;
    }
    CHECK(logon_is_zosmf("IZUFPROC"));
    CHECK(logon_is_zosmf("QQQQQQQQ"));
    CHECK(!logon_is_zosmf("QQQQQQQ"));
    unsetenv("WHOSON_ZOSMF_PROCS");
    free(big);
}

static void sshd_names(void) {
    CHECK(is_sshd("/usr/sbin/sshd"));
    CHECK(is_sshd("sshd"));
    CHECK(is_sshd("/usr/libexec/sshd-session"));
    CHECK(!is_sshd("/usr/sbin/sshd2"));
    CHECK(!is_sshd("/usr/sbin/xsshd"));
    CHECK(!is_sshd("/usr/sbin/sshd/"));
    CHECK(!is_sshd(""));
    CHECK(is_sftp_server("sftp-server"));
    CHECK(is_sftp_server("internal-sftp"));
    CHECK(!is_sftp_server("sftp"));
}

static void ps_header(void) {
    CHECK(is_header("PID ASID"));
    CHECK(is_header("   PID  ASID  "));
    CHECK(is_header("PID\tASID"));
    CHECK(!is_header("PIDS ASID"));
    CHECK(!is_header("PID"));
    CHECK(!is_header("ASID PID"));
    CHECK(!is_header(""));
}

static void ps_line_valid(void) {
    pid_t pid = 0;
    unsigned asid = 0;

    CHECK(parse_ps_line("1 1", &pid, &asid));
    CHECK_EQ_INT(pid, 1);
    CHECK_EQ_INT(asid, 1);
    CHECK(parse_ps_line("   83886459   4e   ", &pid, &asid));
    CHECK_EQ_INT(pid, 83886459);
    CHECK_EQ_INT(asid, 0x4E);
    CHECK(parse_ps_line("\t2147483647\tFFFF", &pid, &asid));
    CHECK_EQ_INT(pid, 2147483647);
    CHECK_EQ_INT(asid, 0xFFFF);
    CHECK(parse_ps_line("5 0", &pid, &asid));
    CHECK_EQ_INT(asid, 0);
}

static void ps_line_hostile(void) {
    static const char *const bad[] = {
        "",
        " ",
        "x 1",
        "1",
        "1 ",
        "0 1",
        "-1 1",
        "+1 1",
        "2147483648 1",
        "99999999999999999999999999 1",
        "1 10000",
        "1 FFFFFFFFFFFFFFFFFFFF",
        "1 -1",
        "1 g",
        "1 1 1",
        "1 1x",
        "1x 1",
        "1,1",
        "%n%n%n %s",
        "1\v1",
    };
    size_t i;
    pid_t pid = 77;
    unsigned asid = 77;

    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        if (parse_ps_line(bad[i], &pid, &asid))
            fail_at(__LINE__, "accepted [%s]", bad[i]);
    }
    CHECK_EQ_INT(pid, 77);
    CHECK_EQ_INT(asid, 77);
}

/** @brief parse_ps() on a copy, so a test can pass a string literal. */
static int parse_text(const char *text, pid_asid **map, size_t *n) {
    size_t len = strlen(text);
    char *buf = malloc(len + 1);
    int rc;

    *map = nullptr;
    *n = 0;
    if (buf == nullptr)
        return -2;
    memcpy(buf, text, len + 1);
    rc = parse_ps(buf, len, map, n);
    free(buf);
    return rc;
}

static void ps_parse_tables(void) {
    pid_asid *map = nullptr;
    size_t n = 0;
    /* The failures below write their message to stderr; keep it quiet. */
    int saved = stderr_off();

    CHECK_EQ_INT(parse_text("  PID ASID\n  1  1\n  7 1F\n", &map, &n), 0);
    CHECK_EQ_INT(n, 2);
    if (n == 2) {
        CHECK_EQ_INT(map[1].pid, 7);
        CHECK_EQ_INT(map[1].asid, 0x1F);
    }
    free(map);
    CHECK_EQ_INT(parse_text("PID ASID\r\n1 1\r\n2 2", &map, &n), 0);
    CHECK_EQ_INT(n, 2);
    free(map);
    CHECK_EQ_INT(parse_text("\n\n1 1\n\n", &map, &n), 0);
    CHECK_EQ_INT(n, 1);
    free(map);
    CHECK_EQ_INT(parse_text("PID ASID\n", &map, &n), -1);
    CHECK(map == nullptr);
    CHECK_EQ_INT(parse_text("", &map, &n), -1);
    CHECK(map == nullptr);
    CHECK_EQ_INT(parse_text("1 1\n2 2\ngarbage\n3 3\n", &map, &n), -1);
    CHECK(map == nullptr);
    CHECK_EQ_INT(n, 0);
    restore(STDERR_FILENO, saved);
}

static void ps_parse_embedded_nul(void) {
    char buf[] = "1 1\n2\0 2\n3 3\n";
    pid_asid *map = nullptr;
    size_t n = 0;
    int saved = stderr_off();

    /* "2" alone does not parse: the NUL ends the line's text. */
    CHECK_EQ_INT(parse_ps(buf, sizeof(buf) - 1, &map, &n), -1);
    restore(STDERR_FILENO, saved);
    free(map);
}

static void ps_parse_many(void) {
    size_t lines = 50000;
    size_t cap = lines * 24 + 32;
    char *buf = malloc(cap);
    size_t len = 0;
    size_t i;
    pid_asid *map = nullptr;
    size_t n = 0;

    if (buf == nullptr) {
        fail_at(__LINE__, "out of memory");
        return;
    }
    len += (size_t)snprintf(buf, cap, "  PID ASID\n");
    for (i = 1; i <= lines; i++)
        len +=
            (size_t)snprintf(buf + len, cap - len, "%zu %zX\n", i, i & 0xFFFFU);
    CHECK_EQ_INT(parse_ps(buf, len, &map, &n), 0);
    CHECK_EQ_INT(n, lines);
    if (n == lines)
        CHECK_EQ_INT(map[lines - 1].pid, (pid_t)lines);
    free(map);
    free(buf);
}

static void ebcdic_ps_text(void) {
    char text[] = "  PID ASID\n   42   2A\n";
    size_t len = strlen(text);

    __a2e_l(text, len);
    CHECK((unsigned char)text[2] >= 0x80);
    text_to_ascii(text, len);
    CHECK_STR(text, "  PID ASID\n   42   2A\n");
    /* ASCII is left alone. */
    text_to_ascii(text, len);
    CHECK_STR(text, "  PID ASID\n   42   2A\n");
}

static void names_from_storage(void) {
    char out[name_len];
    char one[1];
    char two[2];
    uint32_t a = 0x7000;

    fk_reset(1);
    ebc_name(a, "SKURTZ");
    read_name(a, out, sizeof(out));
    CHECK_STR(out, "SKURTZ");
    ebc_name(a, "ABCDEFGHIJ");
    read_name(a, out, sizeof(out));
    CHECK_STR(out, "ABCDEFGH");
    read_name(a, two, sizeof(two));
    CHECK_STR(two, "A");
    one[0] = 'x';
    read_name(a, one, sizeof(one));
    CHECK_EQ_INT(one[0], '\0');
    read_name(0, out, sizeof(out));
    CHECK_STR(out, "");
    /* A non-printable byte ends the name: nothing raw reaches the table. */
    ebc_name(a, "AB");
    be8(a + 2, 0x05); /* EBCDIC HT */
    read_name(a, out, sizeof(out));
    CHECK_STR(out, "AB");
    be8(a, 0x00);
    read_name(a, out, sizeof(out));
    CHECK_STR(out, "");
}

static void misaligned_reads(void) {
    uint32_t a = 0x7001;

    fk_reset(1);
    be64(a, 0x0102030405060708ULL);
    CHECK_EQ_INT(read_u8(a), 0x01);
    CHECK_EQ_INT(read_u16(a), 0x0102);
    CHECK_EQ_INT(read_u32(a), 0x01020304);
    CHECK(read_u64(a) == 0x0102030405060708ULL);
    CHECK_EQ_INT(read_u32(a + 1), 0x02030405);
    CHECK_EQ_INT(read_u32(a + 3), 0x04050607);
    be64(0x7008, 0x1112131415161718ULL);
    CHECK(read_u64(0x7008) == 0x1112131415161718ULL);
    CHECK_EQ_INT(read_u32(0x700C), 0x15161718);
    CHECK_EQ_INT(read_u16(0x700E), 0x1718);
}

static void row_order(void) {
    row r[4];

    memset(r, 0, sizeof(r));
    strcpy(r[0].user, "B");
    r[0].asid = 1;
    strcpy(r[1].user, "A");
    r[1].asid = 9;
    strcpy(r[2].user, "A");
    r[2].asid = 9;
    r[2].pid = 3;
    strcpy(r[3].user, "A");
    r[3].asid = 0;
    r[3].pid = 50;
    qsort(r, 4, sizeof(r[0]), cmp_rows);
    CHECK_EQ_INT(r[0].asid, 0);
    CHECK_EQ_INT(r[1].pid, 0);
    CHECK_EQ_INT(r[2].pid, 3);
    CHECK_STR(r[3].user, "B");
}

static void user_cache(void) {
    char out[name_len];
    const struct passwd *pw = getpwuid(getuid());
    char want[name_len];
    uid_t i;

    snprintf(want, sizeof(want), "%s", pw != nullptr ? pw->pw_name : "?");
    user_name(getuid(), out, sizeof(out));
    CHECK_STR(out, want);
    /* More uids than the cache holds: every answer stays right. */
    for (i = 0; i < 40; i++) {
        char exp[name_len];

        user_name(ghost_uid - i, out, sizeof(out));
        snprintf(exp, sizeof(exp), "%u", (unsigned)(ghost_uid - i));
        if (getpwuid(ghost_uid - i) == nullptr)
            CHECK_STR(out, exp);
    }
    user_name(getuid(), out, sizeof(out));
    CHECK_STR(out, want);
    /* A small buffer truncates. */
    user_name(ghost_uid, out, 4);
    CHECK_EQ_INT(strlen(out), 3);
}

static void outbuf_flushes(void) {
    char path[PATH_MAX + 32];
    int saved;
    int fd;
    outbuf *o = malloc(sizeof(*o));
    char *got = malloc(1 << 16);
    char line[600];
    size_t i;
    size_t len;

    if (o == nullptr || got == nullptr) {
        fail_at(__LINE__, "out of memory");
        free(o);
        free(got);
        return;
    }
    snprintf(path, sizeof(path), "%s/unit.buf", tmpdir);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    saved = redirect(STDOUT_FILENO, fd);
    if (fd >= 0)
        close(fd);
    o->len = 0;
    /* 100 lines of 100 bytes cross the 8 KB buffer; a 600-byte line is
     * cut to msg_len - 1. */
    for (i = 0; i < 100; i++)
        out_add(o, "%099zu\n", i);
    memset(line, 'L', sizeof(line) - 1);
    line[sizeof(line) - 1] = '\0';
    out_add(o, "%s", line);
    out_flush(o);
    restore(STDOUT_FILENO, saved);
    len = read_raw(path, got, 1 << 16);
    unlink(path);
    CHECK_EQ_INT(len, 100 * 100 + msg_len - 1);
    CHECK(memcmp(got, "000000", 6) == 0);
    CHECK(memcmp(got + 99 * 100, "000", 3) == 0);
    CHECK(got[100 * 100 - 1] == '\n');
    free(o);
    free(got);
}

/* ---------------------------------------------------------------------- */
/* The walk, through main.                                                */

/** @brief The system the README shows, plus every kind of entry the walk
 * has to skip. */
static void fk_typical(void) {
    fk_space master = {.asid = 1, .jbns = "*MASTER*"};
    fk_space zosmf = {.asid = 4,
                      .jbns = "IBMUSER",
                      .cscb = true,
                      .key = "IBMUSER",
                      .cls = "IZUFPROC",
                      .trkid = CSCB_TRKID_TSO,
                      .ejst = 221000000};
    fk_space batch = {.asid = 6,
                      .jbni = "BATCHJ1",
                      .jbns = "INIT",
                      .cscb = true,
                      .key = "BATCHJ1",
                      .cls = "A"};
    fk_space sshas = {.asid = 7,
                      .jbni = "SKURTZ7",
                      .jbns = "OMVS",
                      .ejst = 3700000000ULL,
                      .srbt = 23000000,
                      .assb = true};
    fk_space tsbonly = {
        .asid = 8, .jbns = "OPER1", .tsb = 0x00E00000U, .ejst = 2004999};

    fk_reset(9);
    fk_add(&master);
    be32(entry_at(2), 0x80000000U | ascb_at(2)); /* free ASID */
    {
        fk_space sk = {.asid = 3,
                       .jbns = "SKURTZ",
                       .cscb = true,
                       .key = "SKURTZ",
                       .cls = "SEANPROC",
                       .trkid = CSCB_TRKID_TSO,
                       .tsb = 0x00F00000U,
                       .ejst = 700000000,
                       .srbt = 50000000,
                       .assb = true,
                       .asst = 1000000};

        fk_add(&sk);
    }
    fk_add(&zosmf);
    /* ASID 5: a zero entry. */
    fk_add(&batch);
    fk_add(&sshas);
    fk_add(&tsbonly);
    fk_nprocs = 0;
    fk_ps_errno = 0;
    fk_proc_add(1, 0, 0, "/usr/sbin/init");
    fk_proc_add(100, 1, 0, "/usr/sbin/sshd");
    fk_proc_add(200, 100, 0, "/usr/sbin/sshd");
    fk_proc_add(300, 200, ghost_uid, "/bin/sh");
    fk_proc_add(401, 200, ghost_uid, "/usr/lib/sftp-server");
    fk_proc_add(500, 300, ghost_uid, "/bin/sh");
    fk_proc_add(600, 100, 0, "/usr/libexec/sshd-session");
    fk_proc_add(601, 600, ghost_uid, "/bin/bash");
    fk_ps("  PID ASID\n    1    1\n  100    6\n  200    7\n  300    7\n"
          "  401    7\n  500    7\n  600    9\n  601   7F\n",
          0);
}

static void table_typical(void) {
    char want[2048];

    fk_typical();
    unsetenv("WHOSON_ZOSMF_PROCS");
    run0();
    CHECK_EQ_INT(res.status, 0);
    CHECK_EQ_INT(res.errlen, 0);
    snprintf(want, sizeof(want), "%s", header);
    /* The ghost uid's name is digits, which sort before letters; the SSH
     * row without an ASID (601's ASID 7F is beyond ASVTMXU) comes first. */
    strcat(want, line_for(ghost_name, "SSH", "-", "-", "-", "601", "0.00s"));
    strcat(want,
           line_for(ghost_name, "SSH", "0007", "SKURTZ7", "-", "300", "1h02m"));
    strcat(want, line_for("IBMUSER", "z/OSMF", "0004", "IBMUSER", "IZUFPROC",
                          "-", "3m41s"));
    strcat(want,
           line_for("OPER1", "TSO/E", "0008", "OPER1", "-", "-", "2.00s"));
    strcat(want, line_for("SKURTZ", "TSO/E", "0003", "SKURTZ", "SEANPROC", "-",
                          "12m31s"));
    CHECK_STR(res.out, want);
    CHECK_EQ_INT(fk_faults, 0);
}

static void table_custom_zosmf(void) {
    fk_typical();
    setenv("WHOSON_ZOSMF_PROCS", "SEANPROC", 1);
    run0();
    unsetenv("WHOSON_ZOSMF_PROCS");
    CHECK_EQ_INT(res.status, 0);
    CHECK_HAS(res.out, line_for("SKURTZ", "z/OSMF", "0003", "SKURTZ",
                                "SEANPROC", "-", "12m31s"));
    CHECK_HAS(res.out, line_for("IBMUSER", "TSO/E", "0004", "IBMUSER",
                                "IZUFPROC", "-", "3m41s"));
}

static void table_debug(void) {
    fk_typical();
    setenv("WHOSON_DEBUG", "1", 1);
    run0();
    unsetenv("WHOSON_DEBUG");
    debug_on = false;
    CHECK_EQ_INT(res.status, 0);
    /* One line per TSO/E address space, and the table is unchanged. */
    CHECK_EQ_INT(count_lines(res.err), 3);
    CHECK_HAS(res.err, "whoson: ASID 0003 user=SKURTZ   logon=SEANPROC");
    CHECK_HAS(res.err, "tsb=00F00000");
    CHECK_EQ_INT(count_lines(res.out), 6);
}

static void stale_blocks_skipped(void) {
    fk_typical();
    /* ASCB eye-catcher gone: the block was freed. */
    be32(ascb_at(4), 0);
    /* ASID 8's ASCB now says it is ASID 9: reused for another space. */
    be16(ascb_at(8) + (uint32_t)offsetof(ascb, ascbasid), 9);
    run0();
    CHECK_EQ_INT(res.status, 0);
    CHECK(strstr(res.out, "IBMUSER") == nullptr);
    CHECK(strstr(res.out, "OPER1") == nullptr);
    CHECK_HAS(res.out, "SKURTZ   TSO/E  0003");
}

static void stale_cscb_ignored(void) {
    fk_typical();
    /* The CSCB now belongs to another address space: its userid and
     * procedure must not be used, and only ASCBTSB can say TSO/E. */
    be16(cscb_at(3) + (uint32_t)offsetof(cscb, chasid), 99);
    be16(cscb_at(4) + (uint32_t)offsetof(cscb, chasid), 99);
    run0();
    CHECK_EQ_INT(res.status, 0);
    CHECK_HAS(res.out, line_for("SKURTZ", "TSO/E", "0003", "SKURTZ", "-", "-",
                                "12m31s"));
    CHECK(strstr(res.out, "IBMUSER") == nullptr);
    fk_typical();
    be32(cscb_at(3) + (uint32_t)offsetof(cscb, chcscbid), 0);
    run0();
    CHECK_HAS(res.out, "SKURTZ   TSO/E  0003 SKURTZ   -");
}

static void bad_assb_ignored(void) {
    fk_typical();
    be32(assb_at(3), 0);
    run0();
    CHECK_EQ_INT(res.status, 0);
    /* 700 s + 50 s, without the 1 s of the ASSB. */
    CHECK_HAS(res.out, "SEANPROC   -        12m30s\n");
}

static void faults_skip_one_row(void) {
    /* Each of these reads faults; each costs one row and nothing else. */
    static const struct {
        uint32_t lo;
        uint32_t hi;
        const char *gone;
    } cases[] = {
        {0, 0, nullptr},
        {0x100000U + 0x200U * 2, 0x100000U + 0x200U * 3, "SKURTZ   TSO/E"},
        {0x300000U + 0x100U * 2, 0x300000U + 0x100U * 3, "SKURTZ   TSO/E"},
        {0x400000U + 0x200U * 2, 0x400000U + 0x200U * 3, "SKURTZ   TSO/E"},
        {0x600000U + 0x20U * 2, 0x600000U + 0x20U * 3, "SKURTZ   TSO/E"},
    };
    size_t i;

    for (i = 1; i < sizeof(cases) / sizeof(cases[0]); i++) {
        fk_typical();
        fk_hole(cases[i].lo, cases[i].hi);
        run0();
        if (res.status != 0)
            fail_at(__LINE__, "case %zu: status %d", i, res.status);
        if (fk_faults == 0)
            fail_at(__LINE__, "case %zu: no fault was raised", i);
        if (strstr(res.out, cases[i].gone) != nullptr)
            fail_at(__LINE__, "case %zu: row still listed", i);
        if (strstr(res.out, "IBMUSER  z/OSMF 0004") == nullptr)
            fail_at(__LINE__, "case %zu: a neighbour was lost", i);
    }
}

static void wild_pointers(void) {
    fk_typical();
    /* A name pointer at the very end of storage: the 8-byte read runs off
     * it. A CSCB pointer that is odd and points nowhere. An ASSB pointer
     * that is outside storage. */
    be32(ascb_at(3) + (uint32_t)offsetof(ascb, ascbjbns), fk_size - 3);
    be32(ascb_at(4) + (uint32_t)offsetof(ascb, ascbcscb), 0x7FFFFFFFU);
    be32(ascb_at(7) + (uint32_t)offsetof(ascb, ascbassb), 0x7FFFFFF1U);
    be32(ascb_at(8) + (uint32_t)offsetof(ascb, ascbjbni), 7);
    run0();
    CHECK_EQ_INT(res.status, 0);
    CHECK(fk_faults >= 4);
    CHECK(strstr(res.out, "SKURTZ   TSO/E") == nullptr);
    CHECK(strstr(res.out, "IBMUSER") == nullptr);
    CHECK(strstr(res.out, "OPER1") == nullptr);
    /* Only the SSH rows are left. 300 keeps the ASID ps gave it, but the
     * address space could not be read, so there is no job name or CPU. */
    CHECK_HAS(res.out, " SSH    0007 -        -          300      0.00s\n");
}

static void asvt_entries_unreadable(void) {
    fk_typical();
    /* ASVTMXU claims far more entries than there is storage for: the walk
     * must survive every one of those reads. */
    be32(fk_asvt + asvt_maxu_off, 0xFFFFU);
    fk_hole(entry_at(9), entry_at(0xFFFF) + 4);
    run0();
    CHECK_EQ_INT(res.status, 0);
    CHECK(fk_faults > 60000);
    CHECK_HAS(res.out, "SKURTZ   TSO/E  0003");
    CHECK_HAS(res.out, "OPER1    TSO/E  0008");
}

static void no_asvt(void) {
    static const char *const want = "whoson: cannot read the ASVT\n";

    fk_typical();
    be32(16, 0);
    run0();
    CHECK_EQ_INT(res.status, 1);
    CHECK_STR(res.err, want);
    CHECK_EQ_INT(res.outlen, 0);
    fk_typical();
    be32(16, fk_size + 0x1000U);
    run0();
    CHECK_EQ_INT(res.status, 1);
    CHECK_STR(res.err, want);
    fk_typical();
    be32(fk_asvt + asvt_acronym_off, 0);
    run0();
    CHECK_STR(res.err, want);
    fk_typical();
    be32(fk_asvt + asvt_maxu_off, 0x10000U); /* & 0xFFFF == 0 */
    run0();
    CHECK_STR(res.err, want);
    fk_typical();
    be32(fk_cvt + cvt_asvt_off, 0);
    run0();
    CHECK_STR(res.err, want);
}

static void no_spaces(void) {
    fk_typical();
    memset(fk_mem + entry_at(1), 0, 4 * 9);
    run0();
    CHECK_EQ_INT(res.status, 1);
    CHECK_STR(res.err, "whoson: no address spaces found\n");
    CHECK_EQ_INT(res.outlen, 0);
}

static void many_spaces(void) {
    unsigned i;

    fk_reset(fk_max_asid);
    for (i = 1; i <= fk_max_asid; i++) {
        char user[9];

        snprintf(user, sizeof(user), "U%04u", i);
        fk_tso(i, user, "PROC", i);
    }
    fk_nprocs = 0;
    fk_proc_add(1, 0, 0, "/usr/sbin/init");
    fk_ps("PID ASID\n1 1\n", 0);
    run0();
    CHECK_EQ_INT(res.status, 0);
    /* Far more than the 8 KB the table buffers before it writes. */
    CHECK_EQ_INT(count_lines(res.out), fk_max_asid + 1);
    CHECK_HAS(res.out, "U0001    TSO/E  0001 U0001    PROC");
    CHECK_HAS(res.out, "U4096    TSO/E  1000 U4096    PROC");
}

static void many_processes(void) {
    size_t i;
    char *ps;
    size_t cap = 16384 * 24;
    size_t len = 0;

    fk_typical();
    fk_nprocs = 0;
    fk_proc_add(1, 0, 0, "/usr/sbin/init");
    fk_proc_add(2, 1, 0, "/usr/sbin/sshd");
    for (i = 3; i < 16000; i++)
        fk_proc_add((pid_t)i, 2, ghost_uid, "/bin/sh");
    ps = malloc(cap);
    if (ps == nullptr) {
        fail_at(__LINE__, "out of memory");
        return;
    }
    len += (size_t)snprintf(ps, cap, "PID ASID\n");
    for (i = 1; i < 16000; i++)
        len += (size_t)snprintf(ps + len, cap - len, "%zu 7\n", i);
    write_file(ps_file, ps, len, 819);
    free(ps);
    ps_exit = 0;
    run0();
    CHECK_EQ_INT(res.status, 0);
    CHECK_EQ_INT(count_lines(res.out), 1 + 3 + 15997);
}

static void stale_path_not_sshd(void) {
    fk_typical();
    fk_nprocs = 0;
    fk_proc_add(1, 0, 0, "/usr/sbin/init");
    fk_proc_add(2, 1, 0, "/usr/sbin/sshd");
    /* 3 returns no path: it must not inherit "sshd" from 2's buffer. */
    fk_proc_add(3, 1, 0, nullptr);
    fk_proc_add(4, 3, ghost_uid, "/bin/sh");
    fk_ps("PID ASID\n1 1\n", 0);
    run0();
    CHECK_EQ_INT(res.status, 0);
    CHECK(strstr(res.out, " SSH ") == nullptr);
}

static void process_table_errors(void) {
    fk_typical();
    fk_ps_errno = EPERM;
    run0();
    fk_ps_errno = 0;
    CHECK_EQ_INT(res.status, 1);
    CHECK_HAS(res.err, "whoson: cannot read the process table: ");
    CHECK_EQ_INT(res.outlen, 0);
    fk_typical();
    fk_nprocs = 0;
    run0();
    CHECK_EQ_INT(res.status, 1);
    CHECK_STR(res.err, "whoson: the process table is empty\n");
}

static void ps_errors(void) {
    fk_typical();
    ps_exit = 3;
    run0();
    CHECK_EQ_INT(res.status, 1);
    CHECK_STR(res.err, "whoson: ps failed\n");
    fk_typical();
    fk_ps("PID ASID\n", 0);
    run0();
    CHECK_EQ_INT(res.status, 1);
    CHECK_STR(res.err, "whoson: ps returned no processes\n");
    fk_typical();
    fk_ps("PID ASID\n1 1\n1 1 1\n", 0);
    run0();
    CHECK_EQ_INT(res.status, 1);
    CHECK_STR(res.err, "whoson: cannot parse ps line: 1 1 1\n");
    CHECK_EQ_INT(res.outlen, 0);
}

static void ps_ebcdic_output(void) {
    fk_typical();
    fk_ps_ebcdic("  PID ASID\n    1    1\n  300    7\n");
    run0();
    CHECK_EQ_INT(res.status, 0);
    CHECK_HAS(res.out, " SSH    0007 SKURTZ7  -          300 ");
}

static void ps_hostile_line(void) {
    size_t n = 100000;
    char *big = malloc(n + 32);

    if (big == nullptr) {
        fail_at(__LINE__, "out of memory");
        return;
    }
    memcpy(big, "PID ASID\n", 9);
    memset(big + 9, '%', n);
    memcpy(big + 9 + n, "n\n", 3);
    fk_typical();
    fk_ps(big, 0);
    free(big);
    run0();
    CHECK_EQ_INT(res.status, 1);
    /* The message quotes at most 80 bytes of the line, literally. */
    CHECK_EQ_INT(res.errlen, strlen("whoson: cannot parse ps line: \n") + 80);
    CHECK_HAS(res.err, "%%%%%%%%");
}

static void ps_output_too_large(void) {
    size_t n = (16U << 20) + 2;
    char *big = malloc(n + 1);
    size_t i;

    if (big == nullptr) {
        fail_at(__LINE__, "out of memory");
        return;
    }
    for (i = 0; i < n; i += 2) {
        big[i] = '1';
        big[i + 1] = '\n';
    }
    big[n] = '\0';
    fk_typical();
    write_file(ps_file, big, n, 819);
    ps_exit = 0;
    free(big);
    run0();
    CHECK_EQ_INT(res.status, 1);
    CHECK_HAS(res.err, "whoson: cannot read ps output: ");
}

static void ps_cannot_start(void) {
    fk_typical();
    ps_path = "/no/such/ps";
    run0();
    ps_path = "/bin/sh";
    CHECK_EQ_INT(res.status, 1);
    CHECK_HAS(res.err, "whoson: cannot run /bin/ps: ");
    CHECK_EQ_INT(res.outlen, 0);
}

static void ps_killed(void) {
    /* ps printing a whole table and then dying of a signal is a failure. */
    fk_typical();
    ps_tail = "kill -9 $$";
    run0();
    ps_tail = nullptr;
    CHECK_EQ_INT(res.status, 1);
    CHECK_STR(res.err, "whoson: ps failed\n");
}

static void sigchld_ignored(void) {
    struct sigaction ign;
    struct sigaction old;

    memset(&ign, 0, sizeof(ign));
    ign.sa_handler = SIG_IGN;
    sigaction(SIGCHLD, &ign, &old);
    fk_typical();
    run0();
    sigaction(SIGCHLD, &old, nullptr);
    /* main puts SIGCHLD back to the default, so ps is still collected. */
    CHECK_EQ_INT(res.status, 0);
    CHECK_HAS(res.out, "SKURTZ   TSO/E  0003");
}

/* ---------------------------------------------------------------------- */
/* Arguments and output.                                                  */

static void args_help_version(void) {
    char *help1[] = {(char *)"whoson", (char *)"--help", nullptr};
    char *help2[] = {(char *)"whoson", (char *)"-h", nullptr};
    char *ver1[] = {(char *)"whoson", (char *)"--version", nullptr};
    char *ver2[] = {(char *)"whoson", (char *)"-V", (char *)"junk", nullptr};

    fk_minimal();
    run_whoson(2, help1);
    CHECK_EQ_INT(res.status, 0);
    CHECK_STR(res.out, usage_text);
    CHECK_EQ_INT(res.errlen, 0);
    run_whoson(2, help2);
    CHECK_STR(res.out, usage_text);
    run_whoson(2, ver1);
    CHECK_EQ_INT(res.status, 0);
    CHECK_STR(res.out, "whoson " WHOSON_VERSION "\n");
    /* The first argument decides; nothing after it is read. */
    run_whoson(3, ver2);
    CHECK_EQ_INT(res.status, 0);
    CHECK_STR(res.out, "whoson " WHOSON_VERSION "\n");
}

static void args_rejected(void) {
    static char *const bad[] = {
        (char *)"-x",         (char *)"--",          (char *)"-",
        (char *)"",           (char *)"--helpx",     (char *)"-hV",
        (char *)"%n%s%x%p%n", (char *)"--version=1",
    };
    size_t i;

    fk_minimal();
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char *argv[] = {(char *)"whoson", bad[i], nullptr};
        char want[128];

        run_whoson(2, argv);
        snprintf(want, sizeof(want), "whoson: unknown argument: %s\n", bad[i]);
        if (res.status != 1)
            fail_at(__LINE__, "[%s]: status %d", bad[i], res.status);
        if (res.outlen != 0)
            fail_at(__LINE__, "[%s]: wrote to stdout", bad[i]);
        if (strncmp(res.err, want, strlen(want)) != 0)
            fail_at(__LINE__, "[%s]: stderr [%.80s]", bad[i], res.err);
        if (strstr(res.err, usage_text) == nullptr)
            fail_at(__LINE__, "[%s]: no usage text", bad[i]);
    }
}

static void args_huge(void) {
    size_t n = 1U << 20;
    char *arg = malloc(n + 1);
    char *argv[] = {(char *)"whoson", arg, nullptr};

    if (arg == nullptr) {
        fail_at(__LINE__, "out of memory");
        return;
    }
    memset(arg, 'A', n);
    arg[n] = '\0';
    fk_minimal();
    run_whoson(2, argv);
    free(arg);
    CHECK_EQ_INT(res.status, 1);
    /* The message is cut to msg_len - 1, then the usage text follows. */
    CHECK_EQ_INT(res.errlen, msg_len - 1 + 1 + strlen(usage_text));
}

static void output_tagged_ascii(void) {
    fk_minimal();
    run0();
    CHECK_EQ_INT(res.status, 0);
    CHECK_EQ_INT(res.out_ccsid, 819);
    CHECK(strncmp(res.out, "USER ", 5) == 0);
}

/** @brief Run main with stdout on fd, which the caller prepared. */
static int run_on(int fd) {
    char *argv[] = {(char *)"whoson", (char *)"--version", nullptr};
    int saved = redirect(STDOUT_FILENO, fd);
    int rc;

    if (saved < 0)
        return -1;
    output_failed = false;
    rc = whoson_main(2, argv);
    restore(STDOUT_FILENO, saved);
    return rc;
}

static void output_ebcdic_file(void) {
    char path[PATH_MAX + 32];
    char got[64];
    int fd;
    attrib_t a;

    snprintf(path, sizeof(path), "%s/unit.1047", tmpdir);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    memset(&a, 0, sizeof(a));
    a.att_filetagchg = 1;
    a.att_filetag.ft_ccsid = 1047;
    a.att_filetag.ft_txtflag = 1;
    CHECK_EQ_INT(__fchattr(fd, &a, sizeof(a)), 0);
    CHECK_EQ_INT(run_on(fd), 0);
    close(fd);
    /* A file tagged IBM-1047 keeps its tag and gets EBCDIC. */
    CHECK_EQ_INT(file_ccsid(path), 1047);
    read_raw(path, got, sizeof(got));
    __e2a_l(got, strlen(got));
    CHECK_STR(got, "whoson " WHOSON_VERSION "\n");
    unlink(path);
}

static void output_unlinked_file(void) {
    char path[PATH_MAX + 32];
    char got[64];
    struct stat st;
    int fd;

    /* What z/OS sh's $(whoson --version) hands the program: a regular file
     * with no name, which the shell reads back as EBCDIC. */
    snprintf(path, sizeof(path), "%s/unit.anon", tmpdir);
    fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    unlink(path);
    CHECK_EQ_INT(run_on(fd), 0);
    CHECK_EQ_INT(fstat(fd, &st), 0);
    CHECK_EQ_INT(st.st_tag.ft_ccsid, 0);
    lseek(fd, 0, SEEK_SET);
    (void)set_cvt(fd, SETCVTOFF, 0, 0);
    memset(got, 0, sizeof(got));
    CHECK(read(fd, got, sizeof(got) - 1) > 0);
    close(fd);
    __e2a_l(got, strlen(got));
    CHECK_STR(got, "whoson " WHOSON_VERSION "\n");
}

static void output_pipe(void) {
    int p[2];
    char got[64];
    ssize_t n;

    CHECK_EQ_INT(pipe(p), 0);
    CHECK_EQ_INT(run_on(p[1]), 0);
    close(p[1]);
    n = read(p[0], got, sizeof(got) - 1);
    close(p[0]);
    CHECK(n > 0);
    got[n > 0 ? n : 0] = '\0';
    /* An untagged pipe gets IBM-1047, the z/OS UNIX default for text. */
    __e2a_l(got, strlen(got));
    CHECK_STR(got, "whoson " WHOSON_VERSION "\n");
}

static void output_write_fails(void) {
    int p[2];
    struct sigaction ign;
    struct sigaction old;

    memset(&ign, 0, sizeof(ign));
    ign.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &ign, &old);
    CHECK_EQ_INT(pipe(p), 0);
    close(p[0]);
    /* Nobody reads: the write fails with EPIPE and main says so. */
    CHECK_EQ_INT(run_on(p[1]), 1);
    close(p[1]);
    sigaction(SIGPIPE, &old, nullptr);
    output_failed = false;
}

static void output_closed_stdout(void) {
    char *argv[] = {(char *)"whoson", (char *)"--version", nullptr};
    int saved;
    int rc;

    flush_stdout();
    saved = dup(STDOUT_FILENO);
    if (saved < 0) {
        fail_at(__LINE__, "dup: %s", strerror(errno));
        return;
    }
    close(STDOUT_FILENO);
    output_failed = false;
    rc = whoson_main(2, argv);
    restore(STDOUT_FILENO, saved);
    output_failed = false;
    CHECK_EQ_INT(rc, 1);
}

/** @brief A fault outside a guarded read ends the program at once, with
 * 128 + SIGSEGV, and never runs on with a stale value. */
static void unguarded_fault_exits(void) {
    pid_t pid;
    int status = 0;

    flush_stdout();
    pid = fork();
    if (pid == 0) {
        fk_reset(1);
        fk_hole(0x7000, 0x8000);
        guard();
        fault_armed = 0;
        (void)read_u32(0x7000);
        _exit(0);
    }
    CHECK(pid > 0);
    CHECK_EQ_INT(waitpid(pid, &status, 0), pid);
    CHECK(WIFEXITED(status));
    CHECK_EQ_INT(WEXITSTATUS(status), 128 + SIGSEGV);
}

static void guard_is_removed(void) {
    struct sigaction sa;

    fk_minimal();
    run0();
    CHECK_EQ_INT(res.status, 0);
    /* main leaves SIGSEGV and SIGBUS as it found them: the default. */
    sigaction(SIGSEGV, nullptr, &sa);
    CHECK(sa.sa_handler == SIG_DFL);
#ifdef SIGBUS
    sigaction(SIGBUS, nullptr, &sa);
    CHECK(sa.sa_handler == SIG_DFL);
#endif
    CHECK_EQ_INT(fault_armed, 0);
}

/* ---------------------------------------------------------------------- */

static void find_ghost(void) {
    uid_t u;

    /* uid_t is a signed int on z/OS. */
    for (u = (uid_t)2000000000; u > (uid_t)1999990000; u--) {
        if (getpwuid(u) == nullptr) {
            ghost_uid = u;
            break;
        }
    }
    snprintf(ghost_name, sizeof(ghost_name), "%u", (unsigned)ghost_uid);
}

int main(void) {
    const char *t = getenv("TMPDIR");

    snprintf(tmpdir, sizeof(tmpdir), "%s",
             t != nullptr && t[0] != '\0' ? t : "/tmp");
    snprintf(ps_file, sizeof(ps_file), "%s/unit.ps.%ld", tmpdir,
             (long)getpid());
    unsetenv("WHOSON_DEBUG");
    unsetenv("WHOSON_ZOSMF_PROCS");
    find_ghost();

    TEST(fmt_cpu_boundaries);
    TEST(fmt_cpu_extremes);
    TEST(zosmf_procs);
    TEST(zosmf_procs_huge);
    TEST(sshd_names);
    TEST(ps_header);
    TEST(ps_line_valid);
    TEST(ps_line_hostile);
    TEST(ps_parse_tables);
    TEST(ps_parse_embedded_nul);
    TEST(ps_parse_many);
    TEST(ebcdic_ps_text);
    TEST(names_from_storage);
    TEST(misaligned_reads);
    TEST(row_order);
    TEST(user_cache);
    TEST(outbuf_flushes);
    TEST(table_typical);
    TEST(table_custom_zosmf);
    TEST(table_debug);
    TEST(stale_blocks_skipped);
    TEST(stale_cscb_ignored);
    TEST(bad_assb_ignored);
    TEST(faults_skip_one_row);
    TEST(wild_pointers);
    TEST(asvt_entries_unreadable);
    TEST(no_asvt);
    TEST(no_spaces);
    TEST(many_spaces);
    TEST(many_processes);
    TEST(stale_path_not_sshd);
    TEST(process_table_errors);
    TEST(ps_errors);
    TEST(ps_ebcdic_output);
    TEST(ps_hostile_line);
    TEST(ps_output_too_large);
    TEST(ps_cannot_start);
    TEST(ps_killed);
    TEST(sigchld_ignored);
    TEST(args_help_version);
    TEST(args_rejected);
    TEST(args_huge);
    TEST(output_tagged_ascii);
    TEST(output_ebcdic_file);
    TEST(output_unlinked_file);
    TEST(output_pipe);
    TEST(output_write_fails);
    TEST(output_closed_stdout);
    TEST(unguarded_fault_exits);
    TEST(guard_is_removed);

    unlink(ps_file);
    printf("unit: %d passed, %d failed\n", n_pass, n_fail);
    return n_fail == 0 ? 0 : 1;
}
