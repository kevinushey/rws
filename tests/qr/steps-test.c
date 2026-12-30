/*
 * Checks that the loop which takes four steps at a time with AVX, each
 * product rounded before it is added, gives the bits of the loop that every
 * processor has, and that it is taken where the processor has AVX. A
 * product of four terms goes through that loop once for each of its
 * columns.
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rws-internal.h"

#if defined(_WIN32)
# include <windows.h>
#endif

#define SKIPPED 77

enum { TERMS = 4, COLUMNS = 3, ROWS = RWS_PRODUCT_ROWS };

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

/* A double of any bits, a zero of either sign, or one of random sign and
   mantissa near 1, whose sums round, or near the least double. */
static double any_double(void)
{
  uint64_t mantissa = next() >> 12;
  uint64_t sign = next() & (uint64_t) 1 << 63;
  switch (next() % 16) {
  case 0:
    return from_bits(next());
  case 1:
    return from_bits(sign);
  case 2:
    return from_bits(sign | mantissa);
  default:
    return from_bits(sign | (1023 - 4 + next() % 8) << 52 | mantissa);
  }
}

/* Which NaN a sum of two gives is up to the compiler, and no replay that
   gives one is ever used. */
static bool same_bits(double x, double y)
{
  return memcmp(&x, &y, 8) == 0 || (isnan(x) && isnan(y));
}

/* Whether the library should take the loop for AVX: a build for processors
   that have FMA uses AVX in the other one. */
static bool expects_avx(void)
{
#if defined(__FMA__) || defined(_M_ARM64EC) || (defined(_MSC_VER) && defined(__clang__) && __clang_major__ < 19)
  return false;
#elif defined(_M_X64) || defined(_M_IX86) || (defined(_WIN32) && (defined(__x86_64__) || defined(__i386__)))
  return IsProcessorFeaturePresent(39 /* PF_AVX_INSTRUCTIONS_AVAILABLE */);
#elif defined(__x86_64__) || defined(__i386__)
  return __builtin_cpu_supports("avx");
#else
  return false;
#endif
}

static double source[TERMS * ROWS], factor[TERMS * COLUMNS];
static double work[RWS_PRODUCT_WORK], avx[COLUMNS * ROWS], baseline[COLUMNS * ROWS];

int main(void)
{
  if (!rws_qr_exact(false)) {
    printf("skipped: steps that round twice are not exact\n");
    return SKIPPED;
  }

  int failures = 0;
  if (rws_qr_takes_avx() != expects_avx()) {
    printf("FAILED: the loop for AVX is %s\n", expects_avx() ? "not taken" : "taken");
    failures++;
  }

  /* every remainder of a division by four, with and without whole fours */
  for (size_t rows = 1; rows <= ROWS; rows += rows < 40 || rows >= ROWS - 8 ? 1 : 8) {
    rws_product m = { .source = source, .width = 8, .rows = rows, .terms = TERMS, .columns = COLUMNS, .factor = factor };
    for (size_t i = 0; i < TERMS * rows; i++)
      source[i] = any_double();
    for (size_t i = 0; i < TERMS * COLUMNS; i++)
      factor[i] = any_double();

    rws_qr_test_machine(RWS_QR_THIS_MACHINE);
    bool computed = rws_product_rows(&m, 0, rows, avx, rows, work);

    rws_qr_test_machine(RWS_QR_WITHOUT_FMA);
    if (rws_qr_takes_avx()) {
      printf("FAILED: the loop for AVX is taken on a machine of the tests\n");
      return 1;
    }
    if (!rws_product_rows(&m, 0, rows, baseline, rows, work) || !computed) {
      printf("FAILED: %u rows were not computed\n", (unsigned) rows);
      return 1;
    }

    for (size_t i = 0; i < COLUMNS * rows; i++) {
      if (same_bits(avx[i], baseline[i]))
        continue;
      printf("FAILED: element %u of %u rows is %a, not %a\n", (unsigned) i, (unsigned) rows, avx[i], baseline[i]);
      failures++;
      break;
    }
  }
  return failures ? 1 : 0;
}
