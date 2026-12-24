/*
 * Checks that the fused steps of a replayed QR matrix are correctly
 * rounded wherever the library takes them to be: computed by the
 * processor's instructions, and by soft_fma() as on a processor without
 * them. They must not be the C library's fma(), which can get these
 * wrong. UCRT's does without the instructions, which _set_FMA3_enable(0)
 * makes it do on any processor.
 */

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rws-internal.h"

#define SKIPPED 77

static int failures;

static uint64_t state = 0x9e3779b97f4a7c15u;

/* xorshift64* */
static uint64_t next(void)
{
  state ^= state >> 12;
  state ^= state << 25;
  state ^= state >> 27;
  return state * 0x2545f4914f6cdd1du;
}

static double from_bits(uint64_t bits)
{
  double x;
  memcpy(&x, &bits, 8);
  return x;
}

/* A double of random sign and mantissa, times 2^e for e in [low, high]. */
static double scaled(int low, int high)
{
  double mantissa = from_bits(0x3ff0000000000000u | (next() >> 12));
  int e = low + (int) (next() % (uint64_t) (high - low + 1));
  return (next() & 1 ? -1 : 1) * ldexp(mantissa, e);
}

static bool same_bits(double x, double y)
{
  return memcmp(&x, &y, 8) == 0 || (isnan(x) && isnan(y));
}

static double fused(double x, double y, double z)
{
  double out;
  rws_qr_fma(&x, &y, &z, &out, 1);
  return out;
}

/* Whether the library takes the fused steps of 'machine' to be exact.
   They must be where 'required'. */
static bool exact(const char* machine, bool required)
{
  if (rws_qr_exact(true))
    return true;

  if (required) {
    printf("FAILED %s: fused steps are not exact, though those that round twice are\n", machine);
    failures++;
  } else {
    printf("skipped %s: fused steps, which are not exact\n", machine);
  }
  return false;
}

/* Each comes out otherwise with two roundings: a tie, one that cancels,
   one past the largest double, one below the least, and a product that
   rounds to -0. */
static void check_cases(const char* machine)
{
  static const struct {
    double x, y, z, expected;
  } cases[] = {
    { 1 + DBL_EPSILON, 1 + DBL_EPSILON, DBL_EPSILON / 2, 1 + 3 * DBL_EPSILON },
    { 1 + 0x1p-27, 1 - 0x1p-27, -1, -0x1p-54 },
    { DBL_MAX, 2, -DBL_MAX, DBL_MAX },
    { 0x1p-537, 3 * 0x1p-538, -0x1p-1074, 0 },
    { -0x1p-600, 0x1p-600, 0, -0.0 },
  };

  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    double got = fused(cases[i].x, cases[i].y, cases[i].z);
    if (same_bits(got, cases[i].expected))
      continue;

    printf(
      "FAILED %s: fma(%a, %a, %a) gave %a, not %a\n",
      machine,
      cases[i].x,
      cases[i].y,
      cases[i].z,
      got,
      cases[i].expected
    );
    failures++;
  }
}

/* Triples of random bits, of products that nearly cancel, and of products
   that round to zero, against zeros of either sign. */
enum { TRIPLES = 3 * 100000 };

static void make_triples(double* x, double* y, double* z)
{
  for (size_t i = 0; i < TRIPLES; i++) {
    switch (i % 3) {
    case 0:
      x[i] = from_bits(next());
      y[i] = from_bits(next());
      z[i] = from_bits(next());
      break;
    case 1:
      x[i] = scaled(-40, 40);
      y[i] = scaled(-40, 40);
      z[i] = -(x[i] * y[i]) * (1 + (double) ((int) (next() % 9) - 4) * DBL_EPSILON);
      break;
    default:
      x[i] = scaled(-600, -500);
      y[i] = scaled(-600, -500);
      z[i] = next() & 1 ? -0.0 : 0.0;
      break;
    }
  }
}

int main(void)
{
#if defined(_MSC_VER) && defined(_M_X64)
  _set_FMA3_enable(0);
#endif

  double* x = malloc(TRIPLES * sizeof(double));
  double* y = malloc(TRIPLES * sizeof(double));
  double* z = malloc(TRIPLES * sizeof(double));
  double* native = malloc(TRIPLES * sizeof(double));
  if (!x || !y || !z || !native) {
    printf("FAILED: out of memory\n");
    return 1;
  }
  make_triples(x, y, z);

  /* Where the steps that round twice are exact, the arithmetic is as IEEE
     754 says, and soft_fma() is exact with it. So are the fused steps of
     any build, which takes it where there is no other fma() that is. */
  bool ieee = rws_qr_exact(false);

  int checked = 0;
  bool this_machine = exact("on this machine", ieee);
  if (this_machine) {
    check_cases("on this machine");
    rws_qr_fma(x, y, z, native, TRIPLES);
    checked++;
  }

  rws_qr_test_machine(RWS_QR_WITHOUT_FMA);
  if (exact("without FMA instructions", ieee)) {
    check_cases("without FMA instructions");
    checked++;

    /* where this machine's own are exact, to compare with */
    if (this_machine) {
      int differ = 0;
      for (size_t i = 0; i < TRIPLES; i++)
        differ += !same_bits(fused(x[i], y[i], z[i]), native[i]);
      if (differ) {
        printf("FAILED: %d of %d triples differ without FMA instructions\n", differ, TRIPLES);
        failures++;
      }
    }
  }

  rws_qr_test_machine(RWS_QR_FMA_ROUNDS_TWICE);
  if (exact("where fma() rounds twice", ieee)) {
    check_cases("where fma() rounds twice");
    checked++;
  }

  rws_qr_test_machine(RWS_QR_NEVER_ROUNDS_ONCE);
  if (rws_qr_exact(true)) {
    printf("FAILED: steps that round twice pass for fused ones\n");
    failures++;
  }
  rws_qr_test_machine(RWS_QR_THIS_MACHINE);

  free(x);
  free(y);
  free(z);
  free(native);

  if (failures)
    return 1;
  return checked ? 0 : SKIPPED;
}
