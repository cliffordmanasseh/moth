#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "tests/asm/asm_runner.h"
#include "tests/asm/perf_cases.h"
#include "tests/asm/fx_cases.h"

static void emit_host(const char *name, const float *buf_a, const float *buf_b,
                      uint32_t count, uint32_t cyc)
{
    (void)cyc;
    printf("CASE %s CYC 0\n", name);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t bits_a = 0;
        memcpy(&bits_a, &buf_a[i], sizeof(bits_a));
        printf("L %u %08x", i, bits_a);
        if (buf_b) {
            uint32_t bits_b = 0;
            memcpy(&bits_b, &buf_b[i], sizeof(bits_b));
            printf(" R %08x", bits_b);
        }
        printf("\n");
    }
}

static void emit_perf_host(const char *name, uint64_t value,
                          uint32_t samples, const char *unit)
{
    printf("PERF %s %s %llu %u\n", name, unit,
           (unsigned long long)value, samples);
}

int main(void)
{
    printf("ASM_TEST_START\n");
    asm_run_sample_cases(emit_host);
    asm_run_drums2_cases(emit_host);
    asm_run_delay_cases(emit_host);
    asm_run_perf_cases(emit_perf_host);
    printf("ASM_TEST_DONE\n");
    return 0;
}
