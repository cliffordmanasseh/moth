/* Envelope curve acceptance tests: the shared evaluation the engine plays. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "env_curve.h"

static int failures;
static int checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        printf("FAIL: %s\n", what);
    }
}

static void near(float got, float want, const char *what)
{
    int ok = fabsf(got - want) <= 1.0e-4f;

    if (!ok)
        printf("  %.6f vs %.6f\n", (double)got, (double)want);
    check(ok, what);
}

/* 6.1 evaluation */
static void test_eval(void)
{
    static const float atk[5] = { 0.8409f, 0.7071f, 0.5f, 0.25f, 0.0625f };
    static const float snap[5] = { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f };
    int i;

    for (i = 0; i < 5; i++)
        near(env_seg_attack(0.5f, snap[i]), atk[i],
             "attack tau=0.5 snap sweep");
    near(env_seg_release(0.5f, 1.0f, 0.0f), 0.0625f, "release snappy");
    near(env_seg_release(0.5f, 1.0f, 0.5f), 0.5f, "release linear");
    near(env_seg_release(0.5f, 1.0f, 1.0f), 0.8409f, "release rounded");
    near(env_seg_decay(0.5f, 0.4f, 0.5f), 0.7f, "decay S=0.4 linear");
    /* the decay falls from the peak to S: the joints with the attack
     * and the plateau are continuous (it used to rise S -> 1) */
    near(env_seg_decay(0.0f, 0.4f, 0.5f), 1.0f, "decay starts at the peak");
    near(env_seg_decay(1.0f, 0.4f, 0.5f), 0.4f, "decay ends at S");
    near(env_seg_decay(0.0f, 0.25f, 0.0f), 1.0f,
         "snappy decay starts at the peak");
    near(env_seg_decay(0.0f, 0.25f, 1.0f), 1.0f,
         "rounded decay starts at the peak");
    {
        env_curve_t c;

        memset(&c, 0, sizeof c);
        c.t_pre = 0.05f; c.t_a = 0.4f; c.t_d = 0.6f; c.t_r = 0.3f;
        c.s = 0.7f; c.s_atk = 0.5f; c.s_rel = 0.5f;
        near(env_eval(&c, 0.45f, -1.0f, 0.0f), 1.0f,
             "env_eval: attack end == decay start (the peak)");
        near(env_eval(&c, 1.05f, -1.0f, 0.0f), 0.7f,
             "env_eval: decay end == plateau (S)");
    }
    near(env_stretch_k(0.0f), 0.25f, "stretch m=0");
    near(env_stretch_k(0.5f), 1.0f, "stretch m=0.5");
    near(env_stretch_k(1.0f), 4.0f, "stretch m=1");
    near(env_seg_release(0.0f, 0.6f, 0.3f), 0.6f,
         "release starts at the note-off level");
    /* convex/concave visible: the mid-point is far from the straight one */
    check(fabsf(env_seg_attack(0.5f, 0.0f) - 0.5f) >= 0.25f,
          "snappy attack mid-point >= 25% off the line");
    check(fabsf(env_seg_attack(0.5f, 1.0f) - 0.5f) >= 0.25f,
          "rounded attack mid-point >= 25% off the line");
}

/* 6.2 engine == overlay: the drawn polylines are the shared segment maths */
int main(void)
{
    test_eval();
    printf("env_curve: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
