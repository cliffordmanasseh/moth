#include <stdint.h>
#include <stddef.h>
#include "tests/asm/asm_runner.h"
#include "tests/asm/perf_cases.h"
#include "tests/asm/fx_cases.h"

#define USART1_SR  (*(volatile uint32_t *)0x40011000u)
#define USART1_DR  (*(volatile uint32_t *)0x40011004u)
#define USART1_CR1 (*(volatile uint32_t *)0x4001100Cu)

static void uart_init(void)
{
    USART1_CR1 = (1u << 13) | (1u << 3); /* UE | TE */
}

static void uart_putc(char c)
{
    while ((USART1_SR & 0x80u) == 0u) {}
    USART1_DR = (uint32_t)(uint8_t)c;
}

static void uart_puts(const char *s)
{
    while (*s) {
        if (*s == '\n') uart_putc('\r');
        uart_putc(*s++);
    }
}

static void uart_puthex32(uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 28; i >= 0; i -= 4) {
        uart_putc(hex[(v >> i) & 0xFu]);
    }
}

static void uart_putu32(uint32_t v)
{
    char buf[12];
    int n = 0;
    if (v == 0u) {
        uart_putc('0');
        return;
    }
    while (v > 0u) {
        buf[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0) {
        uart_putc(buf[--n]);
    }
}

static void emit_arm(const char *name, const float *buf_a, const float *buf_b,
                     uint32_t count, uint32_t cyc)
{
    uart_puts("CASE ");
    uart_puts(name);
    uart_puts(" CYC ");
    uart_putu32(cyc);
    uart_puts("\n");

    for (uint32_t i = 0; i < count; i++) {
        uint32_t bits_a = 0;
        memcpy(&bits_a, &buf_a[i], sizeof(bits_a));
        uart_puts("L ");
        uart_putu32(i);
        uart_puts(" ");
        uart_puthex32(bits_a);
        if (buf_b) {
            uint32_t bits_b = 0;
            memcpy(&bits_b, &buf_b[i], sizeof(bits_b));
            uart_puts(" R ");
            uart_puthex32(bits_b);
        }
        uart_puts("\n");
    }
}

static void emit_perf_arm(const char *name, uint64_t value,
                         uint32_t samples, const char *unit)
{
    uart_puts("PERF ");
    uart_puts(name);
    uart_puts(" ");
    uart_puts(unit);
    uart_puts(" ");
    uart_putu32((uint32_t)value);
    uart_puts(" ");
    uart_putu32(samples);
    uart_puts("\n");
}

int main(void)
{
    uart_init();
    uart_puts("ASM_TEST_START\n");
    asm_run_sample_cases(emit_arm);
    asm_run_drums2_cases(emit_arm);
    asm_run_delay_cases(emit_arm);
    asm_run_perf_cases(emit_perf_arm);
    uart_puts("ASM_TEST_DONE\n");
    return 0;
}
