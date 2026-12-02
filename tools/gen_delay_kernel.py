#!/usr/bin/env python3
"""Generate fx/fx_delay_arm.c: scheduled Cortex-M4F loop for the delay.

The C windowed loop (fx_delay.c) is the host reference and the fallback.  On
the board the per-sample loop runs as scheduled assembly: L and R are
independent, so their chains are interleaved; the filter, the branch-free
soft clip and the int16 pack are ordered so that no FP instruction uses the
result of the instruction right before it (board probes measured +1
cycle for that).  The loop is throughput-limited by its instruction count.

Bit-exact with the C loop: same operations in the same order per value;
`vcvtr` matches the C cast to int16, and the two ternary clamps in
dl_softclip2() are the same vcmp/it selects.

usage: tools/gen_delay_kernel.py > fx/fx_delay_arm.c
"""
import struct

FLAGS = "fpscr"
APSR = "apsr"

# Register map (see the generated header comment):
# core: r1 i, r2 win, r3 i0s, r4 fracs, r5 wout, r6 in_l, r7 in_r,
#       r8 out_l, r9 out_r, r10 frames, r11 kargs, r0/r12/lr temps
# fp:  s0 hp_a s1 lp_a s2 fb s3 sat s4 mix
#      s5 hpl s6 hpr s7 lpl s8 lpr
#      s9 al s10 ar s11 bl s12 br s13 frac s14 omf
#      s15 yl s16 yr s17 fb_l s18 fb_r
#      s19 s20 temps s21 in_l s22 in_r
#      s23 1/32768 s24 4/27 s25 1.5 s26 -1.5 s27 32767
#      s28 -1.0 s29 1.0 s30 s31 wl/wr poly


class Insn:
    def __init__(self, text, defs, uses, tag=""):
        self.text = text
        self.defs = set(defs)
        self.uses = set(uses)
        self.tag = tag

    def fp_defs(self):
        return {r for r in self.defs if r.startswith("s") or r == FLAGS}

    def __repr__(self):
        return self.text


def I(text, defs, uses, tag=""):
    return Insn(text, defs, uses, tag)


def clip(x, p, one):
    """C dl_softclip2 value: poly = x - (4/27)x^3; then the <=-1.5 and
    >=1.5 selects.  The poly is in p, the result is copied back to x."""
    return [
        I("vmul.f32 %s, s24, %s" % (p, x), [p], ["s24", x]),
        I("vmul.f32 %s, %s, %s" % (p, p, x), [p], [p, x]),
        I("vmul.f32 %s, %s, %s" % (p, p, x), [p], [p, x]),
        I("vsub.f32 %s, %s, %s" % (p, x, p), [p], [x, p]),
        I("vcmp.f32 %s, s26" % x, [FLAGS], [x, "s26"]),
        I("vmrs  APSR_nzcv, fpscr\n    it    le\n    vmovle.f32 %s, s28" % p,
          [p, APSR], [FLAGS]),
        I("vcmp.f32 %s, s25" % x, [FLAGS], [x, "s25"]),
        I("vmrs  APSR_nzcv, fpscr\n    it    ge\n    vmovge.f32 %s, s29" % p,
          [p, APSR], [FLAGS]),
        I("vmov.f32 %s, %s" % (x, p), [x], [p]),
    ]


def body():
    b = [
        # loads: a = win[rel], b = win[rel+1], frac and the input pair
        I("ldr    r12, [r3, r1, lsl #2]", ["r12"], ["r3", "r1", "mem"]),
        I("add    r0, r2, r12, lsl #2", ["r0"], ["r2", "r12"]),
        I("ldr    r12, [r0]", ["r12"], ["r0", "mem"]),
        I("ldr    lr, [r0, #4]", ["lr"], ["r0", "mem"]),
        I("add    r0, r4, r1, lsl #2", ["r0"], ["r4", "r1"]),
        I("vldr   s13, [r0]", ["s13"], ["r0", "mem"]),
        I("sxth   r0, r12", ["r0"], ["r12"]),
        I("vmov   s9, r0", ["s9"], ["r0"]),
        I("vcvt.f32.s32 s9, s9", ["s9"], ["s9"]),
        I("asr    r0, r12, #16", ["r0"], ["r12"]),
        I("vmov   s10, r0", ["s10"], ["r0"]),
        I("vcvt.f32.s32 s10, s10", ["s10"], ["s10"]),
        I("sxth   r0, lr", ["r0"], ["lr"]),
        I("vmov   s11, r0", ["s11"], ["r0"]),
        I("vcvt.f32.s32 s11, s11", ["s11"], ["s11"]),
        I("asr    r0, lr, #16", ["r0"], ["lr"]),
        I("vmov   s12, r0", ["s12"], ["r0"]),
        I("vcvt.f32.s32 s12, s12", ["s12"], ["s12"]),
        I("add    r0, r6, r1, lsl #2", ["r0"], ["r6", "r1"]),
        I("vldr   s21, [r0]", ["s21"], ["r0", "mem"]),
        I("add    r0, r7, r1, lsl #2", ["r0"], ["r7", "r1"]),
        I("vldr   s22, [r0]", ["s22"], ["r0", "mem"]),
        # interpolate
        I("vsub.f32 s14, s29, s13", ["s14"], ["s29", "s13"]),
        I("vmul.f32 s19, s14, s9", ["s19"], ["s14", "s9"]),      # yl0
        I("vmul.f32 s20, s14, s10", ["s20"], ["s14", "s10"]),    # yr0
        I("vmul.f32 s15, s13, s11", ["s15"], ["s13", "s11"]),    # yl1
        I("vmul.f32 s16, s13, s12", ["s16"], ["s13", "s12"]),    # yr1
        I("vadd.f32 s15, s19, s15", ["s15"], ["s19", "s15"]),    # yl
        I("vadd.f32 s16, s20, s16", ["s16"], ["s20", "s16"]),    # yr
        I("vmul.f32 s15, s15, s23", ["s15"], ["s15", "s23"]),
        I("vmul.f32 s16, s16, s23", ["s16"], ["s16", "s23"]),
        # feedback cross
        I("vmul.f32 s17, s16, s2", ["s17"], ["s16", "s2"]),      # fb_l = yr*fb
        I("vmul.f32 s18, s15, s2", ["s18"], ["s15", "s2"]),      # fb_r = yl*fb
        # HP L
        I("vsub.f32 s19, s17, s5", ["s19"], ["s17", "s5"]),
        I("vmul.f32 s19, s19, s0", ["s19"], ["s19", "s0"]),
        I("vadd.f32 s5, s5, s19", ["s5"], ["s5", "s19"]),
        I("vsub.f32 s17, s17, s5", ["s17"], ["s17", "s5"]),
        # HP R
        I("vsub.f32 s20, s18, s6", ["s20"], ["s18", "s6"]),
        I("vmul.f32 s20, s20, s0", ["s20"], ["s20", "s0"]),
        I("vadd.f32 s6, s6, s20", ["s6"], ["s6", "s20"]),
        I("vsub.f32 s18, s18, s6", ["s18"], ["s18", "s6"]),
        # LP L
        I("vsub.f32 s19, s17, s7", ["s19"], ["s17", "s7"]),
        I("vmul.f32 s19, s19, s1", ["s19"], ["s19", "s1"]),
        I("vadd.f32 s7, s7, s19", ["s7"], ["s7", "s19"]),
        # LP R
        I("vsub.f32 s20, s18, s8", ["s20"], ["s18", "s8"]),
        I("vmul.f32 s20, s20, s1", ["s20"], ["s20", "s1"]),
        I("vadd.f32 s8, s8, s20", ["s8"], ["s8", "s20"]),
        # saturation
        I("vmul.f32 s17, s7, s3", ["s17"], ["s7", "s3"]),
        I("vmul.f32 s18, s8, s3", ["s18"], ["s8", "s3"]),
    ]
    b += clip("s17", "s19", "s28")
    b += clip("s18", "s20", "s28")
    b += [
        # add inputs
        I("vadd.f32 s30, s21, s17", ["s30"], ["s21", "s17"]),    # wl
        I("vadd.f32 s31, s22, s18", ["s31"], ["s22", "s18"]),    # wr
    ]
    b += clip("s30", "s19", "s28")
    b += clip("s31", "s20", "s28")
    b += [
        # pack and store
        I("vmul.f32 s30, s30, s27", ["s30"], ["s30", "s27"]),
        I("vcvt.s32.f32 s30, s30", ["s30"], ["s30"]),
        I("vmov   r12, s30", ["r12"], ["s30"]),
        I("vmul.f32 s31, s31, s27", ["s31"], ["s31", "s27"]),
        I("vcvt.s32.f32 s31, s31", ["s31"], ["s31"]),
        I("vmov   lr, s31", ["lr"], ["s31"]),
        I("uxth   r12, r12", ["r12"], ["r12"]),
        I("orr    r12, r12, lr, lsl #16", ["r12"], ["r12", "lr"]),
        I("str    r12, [r5, r1, lsl #2]", ["mem"], ["r5", "r1", "r12"]),
        # output
        I("vmul.f32 s15, s15, s4", ["s15"], ["s15", "s4"]),
        I("vmul.f32 s16, s16, s4", ["s16"], ["s16", "s4"]),
        I("add    r0, r8, r1, lsl #2", ["r0"], ["r8", "r1"]),
        I("vstr   s15, [r0]", ["mem"], ["r0", "s15"]),
        I("add    r0, r9, r1, lsl #2", ["r0"], ["r9", "r1"]),
        I("vstr   s16, [r0]", ["mem"], ["r0", "s16"]),
    ]
    return b


def deps(seq):
    pred = [set() for _ in seq]
    for j, b in enumerate(seq):
        for i in range(j):
            a = seq[i]
            if (a.defs & b.uses) or (a.uses & b.defs) or (a.defs & b.defs):
                pred[j].add(i)
    return pred


def stalls(prev, cur):
    return bool(prev is not None and (prev.fp_defs() & cur.uses))


def schedule(seq):
    pred = deps(seq)
    succ = [set() for _ in seq]
    for j, ps in enumerate(pred):
        for i in ps:
            succ[i].add(j)
    prio = [0] * len(seq)
    for i in reversed(range(len(seq))):
        best = 0
        for j in succ[i]:
            lat = 2 if (seq[i].fp_defs() & seq[j].uses) else 1
            best = max(best, prio[j] + lat)
        prio[i] = best
    done = set()
    order = []
    while len(done) < len(seq):
        ready = [k for k in range(len(seq)) if k not in done and pred[k] <= done]
        assert ready
        prev = seq[order[-1]] if order else None
        ok = [k for k in ready if not stalls(prev, seq[k])]
        pool = ok if ok else ready
        k = max(pool, key=lambda k: (prio[k], -k))
        order.append(k)
        done.add(k)
    return [seq[k] for k in order]


def count_stalls(lines):
    return sum(1 for a, b in zip(lines, lines[1:]) if stalls(a, b))


def cbits(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def main():
    seq = schedule(body())
    st = count_stalls(seq)
    lines = []
    out = lines.append
    out("/* GENERATED by tools/gen_delay_kernel.py -- do not edit by hand.")
    out(" *")
    out(" * Scheduled Cortex-M4F delay loop: %d loop instructions, %d" % (len(seq), st))
    out(" * back-to-back FP dependencies.  Bit-exact with the C windowed loop")
    out(" * in fx_delay.c (host reference).")
    out(" */")
    out('#include "fx/fx_delay_kernel.h"')
    out("")
    out("#if defined(__arm__) && FX_DELAY_ASM")
    out("")
    out('__asm__(')
    out('"    .syntax unified\\n"')
    out('"    .thumb\\n"')
    out('"    .section .ramfunc_hi.fxdelay,\\"ax\\",%progbits\\n"')
    out('"    .global fx_delay_kernel_run\\n"')
    out('"    .type fx_delay_kernel_run, %function\\n"')
    out('"    .thumb_func\\n"')
    out('"    .p2align 2\\n"')
    out('"fx_delay_kernel_run:\\n"')
    out('"    push  {r4-r11, lr}\\n"')
    out('"    vpush {s16-s31}\\n"')
    out('"    mov   r11, r0\\n"')
    pro = [
        ("ldr   r2, [r0, #0]", "win"),
        ("ldr   r3, [r0, #4]", "i0s"),
        ("ldr   r4, [r0, #8]", "fracs"),
        ("ldr   r5, [r0, #12]", "wout"),
        ("ldr   r6, [r0, #16]", "in_l"),
        ("ldr   r7, [r0, #20]", "in_r"),
        ("ldr   r8, [r0, #24]", "out_l"),
        ("ldr   r9, [r0, #28]", "out_r"),
        ("ldr   r10, [r0, #32]", "frames"),
        ("vldr  s0, [r0, #36]", "hp_a"),
        ("vldr  s1, [r0, #40]", "lp_a"),
        ("vldr  s2, [r0, #44]", "fb"),
        ("vldr  s3, [r0, #48]", "sat"),
        ("vldr  s4, [r0, #52]", "mix"),
        ("vldr  s5, [r0, #56]", "hpl"),
        ("vldr  s6, [r0, #60]", "hpr"),
        ("vldr  s7, [r0, #64]", "lpl"),
        ("vldr  s8, [r0, #68]", "lpr"),
        ("vldr  s23, .Lc_inv32768", ""),
        ("vldr  s24, .Lc_4_27", ""),
        ("vldr  s25, .Lc_1_5", ""),
        ("vldr  s26, .Lc_neg1_5", ""),
        ("vldr  s27, .Lc_32767", ""),
        ("vldr  s28, .Lc_negone", ""),
        ("vldr  s29, .Lc_one", ""),
    ]
    for t, _ in pro:
        out('"    %s\\n"' % t)
    out('"    movs  r1, #0\\n"')
    out('"    cmp   r1, r10\\n"')
    out('"    beq   9f\\n"')
    out('"1:\\n"')
    for ins in seq:
        txt = ins.text.replace("\n", "\\n")
        out('"    %s\\n"' % txt)
    out('"    add   r1, r1, #1\\n"')
    out('"    cmp   r1, r10\\n"')
    out('"    bne   1b\\n"')
    out('"9:\\n"')
    out('"    vstr  s5, [r11, #56]\\n"')
    out('"    vstr  s6, [r11, #60]\\n"')
    out('"    vstr  s7, [r11, #64]\\n"')
    out('"    vstr  s8, [r11, #68]\\n"')
    out('"    vpop  {s16-s31}\\n"')
    out('"    pop   {r4-r11, pc}\\n"')
    out('"    .p2align 2\\n"')
    for label, val in (("inv32768", 1.0 / 32768.0), ("4_27", 4.0 / 27.0),
                       ("1_5", 1.5), ("neg1_5", -1.5), ("32767", 32767.0),
                       ("negone", -1.0), ("one", 1.0)):
        out('".Lc_%s:\\n"' % label)
        out('"    .word 0x%08x\\n"' % cbits(val))
    out('"    .size fx_delay_kernel_run, . - fx_delay_kernel_run\\n"')
    out(');')
    out("")
    out("#endif")
    open("fx/fx_delay_arm.c", "w").write("\n".join(lines) + "\n")
    print("fx_delay_arm.c: %d loop insns, %d stalls" % (len(seq), st))


if __name__ == "__main__":
    main()
