/*
 * jb_lavapipe_cpu: a module LD_PRELOADed into a test on lavapipe (x86-64
 * Linux) so that lavapipe's LLVM makes its code for another x86 CPU than
 * the one it runs on: the CPU named by JB_LAVAPIPE_CPU, as LLVM names it
 * (sapphirerapids, say), in place of what llvm::sys::getHostCPUName()
 * would find. Mesa's gallivm (src/gallium/auxiliary/gallivm/
 * lp_bld_misc.cpp) gives LLVM that name as its CPU, and with it the
 * scheduling model and the instructions the CPU implies; the vector
 * features it sets itself from the CPU it runs on (util_cpu_caps). So the
 * tests below run the code a lavapipe on that CPU would, on this one,
 * which must execute it: the module exits with status 77 (a CTest skip)
 * when /proc/cpuinfo lacks any of the features the code may use, as it
 * does on a CPU without AVX-512. Sapphire Rapids adds AMX, AVX512-FP16
 * (which gallivm turns off), AVX-VNNI and system instructions to what
 * these require, none of which LLVM makes for jitterbug's shaders: should
 * it ever, the test dies of SIGILL on a CPU without them, not silently.
 *
 * Why: on Sapphire Rapids and later Intel CPUs, Mesa 26.3's lavapipe (LLVM
 * 21) miscompiled draw.comp's 1x depth-export pipeline (src/vk/shaders/
 * draw.comp, DEPTH_SHARE), which hosted CI's runners met only now and
 * then. The tests set MESA_SHADER_CACHE_DISABLE: llvmpipe's disk cache is
 * keyed by util_cpu_caps, not by this name, so a cached shader made for
 * the real CPU would stand in for the one asked for.
 *
 * Should gallivm stop asking LLVM for the host CPU, the module would
 * never be called and the test would run the real CPU's code, passing
 * for nothing: so at exit it says when it was not, which the tests fail
 * on (tests/CMakeLists.txt, jb_vk_cpu_tests).
 */
#define _POSIX_C_SOURCE 200809L

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* llvm::StringRef, returned in two registers as this struct is */
typedef struct {
    const char *data;
    size_t size;
} jbi_string_ref;

static int asked;

/* The x86 features (/proc/cpuinfo's names) code for these CPUs may use. */
static const char *const needs[] = {
    "avx2", "fma", "f16c", "bmi1", "bmi2", "movbe", "popcnt", "abm",
    "avx512f", "avx512dq", "avx512cd", "avx512bw", "avx512vl", "avx512ifma",
    "avx512vbmi", "avx512_vbmi2", "avx512_vnni", "avx512_bitalg", "avx512_vpopcntdq",
    "avx512_bf16", "gfni", "vaes", "vpclmulqdq",
};

static const char *cpu_name(void)
{
    const char *c = getenv("JB_LAVAPIPE_CPU");

    return c != NULL && c[0] != '\0' ? c : NULL;
}

/* Whether the flags line (space-separated) has the flag f. */
static int has_flag(const char *line, const char *f)
{
    size_t n = strlen(f);

    for (const char *p = strstr(line, f); p != NULL; p = strstr(p + 1, f))
        if ((p == line || p[-1] == ' ' || p[-1] == '\t') &&
            (p[n] == ' ' || p[n] == '\n' || p[n] == '\0'))
            return 1;
    return 0;
}

__attribute__((constructor)) static void jbi_lavapipe_cpu_check(void)
{
    static char line[8192];
    const char *cpu = cpu_name();
    FILE *f;
    int found = 0;

    if (cpu == NULL)
        return;
    f = fopen("/proc/cpuinfo", "r");
    while (f != NULL && fgets(line, sizeof line, f) != NULL)
        if (strncmp(line, "flags", 5) == 0) {
            found = 1;
            break;
        }
    if (f != NULL)
        fclose(f);
    for (size_t i = 0; i < sizeof needs / sizeof needs[0]; ++i)
        if (!found || !has_flag(line, needs[i])) {
            fprintf(stderr,
                    "jb_lavapipe_cpu: skipped: this CPU lacks %s, which code for %s may use\n",
                    found ? needs[i] : "a flags line in /proc/cpuinfo", cpu);
            fflush(stderr);
            _exit(77);
        }
}

__attribute__((destructor)) static void jbi_lavapipe_cpu_done(void)
{
    if (cpu_name() != NULL && !asked)
        fprintf(stderr, "jb_lavapipe_cpu: LLVM never asked for the host CPU (%s unused)\n",
                cpu_name());
}

/* llvm::sys::getHostCPUName(), which libLLVM's callers reach through the
   dynamic linker, so this definition, loaded first, takes their calls. */
__attribute__((visibility("default"))) jbi_string_ref
jbi_lavapipe_host_cpu(void) __asm__("_ZN4llvm3sys14getHostCPUNameEv");

jbi_string_ref jbi_lavapipe_host_cpu(void)
{
    const char *cpu = cpu_name();
    jbi_string_ref r;

    asked = 1;
    r.data = cpu != NULL ? cpu : "generic";
    r.size = strlen(r.data);
    return r;
}
