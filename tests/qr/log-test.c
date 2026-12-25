/*
 * Checks that rws_logarithms() gives the same doubles from every compiler,
 * by one hash of what each function gives for two million arguments. A
 * reader predicts the columns of a file with them, so a build in which
 * they are others has to say so in rws_logarithms_exact().
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "rws-internal.h"
#include "rws-zstd.h"

#define SKIPPED 77

/* The arguments of logarithm_arguments() in tests/suite/test-logarithms.R,
   which says what they cover. */
enum { PIECES = 256, NEAR = 1 << 17, CENTS = 1 << 19, SMALLEST = -80 };
enum { ARGUMENTS = 2 * PIECES * 2046 + 2 * NEAR + 1 + CENTS + 2 * (2 * PIECES * -SMALLEST) };

static double mantissa(int i)
{
  double low = 1 + (i % PIECES) / 256.0;
  return i < PIECES ? low : low + (1 / 256.0 - 0x1p-52);
}

static size_t make_arguments(double* x)
{
  size_t n = 0;
  for (int e = -1022; e <= 1023; e++) {
    for (int i = 0; i < 2 * PIECES; i++)
      x[n++] = ldexp(mantissa(i), e);
  }
  for (int i = -NEAR; i <= NEAR; i++)
    x[n++] = 1 + i / 68719476736.0;
  for (int i = 1; i <= CENTS; i++)
    x[n++] = i / 100.0;
  for (int sign = 1; sign >= -1; sign -= 2) {
    for (int e = SMALLEST; e < 0; e++) {
      for (int i = 0; i < 2 * PIECES; i++)
        x[n++] = sign * ldexp(mantissa(i), e);
    }
  }
  return n;
}

int main(void)
{
  static const struct {
    const char* name;
    unsigned function;
    uint64_t hash;
  } functions[] = {
    { "log", RWS_LOG_NATURAL, 0x42045bace0ad5648u },
    { "log1p", RWS_LOG_1P, 0xd98121562a213ca8u },
    { "log2", RWS_LOG_2, 0x7dcf2e8b5112c59au },
    { "log10", RWS_LOG_10, 0x14e940ecbe93da34u }
  };

  if (!rws_logarithms_exact()) {
    printf("skipped: the logarithms are not exact\n");
    return SKIPPED;
  }

  double* x = malloc(ARGUMENTS * sizeof(double));
  double* y = malloc(ARGUMENTS * sizeof(double));
  if (!x || !y) {
    printf("FAILED: out of memory\n");
    return 1;
  }
  if (make_arguments(x) != ARGUMENTS) {
    printf("FAILED: the arguments are miscounted\n");
    return 1;
  }

  int failures = 0;
  for (size_t f = 0; f < sizeof(functions) / sizeof(functions[0]); f++) {
    rws_logarithms(functions[f].function, x, y, ARGUMENTS);
    for (size_t i = 0; i < ARGUMENTS; i++) {
      /* Which NaN says that there is none is not part of a file. That there
         is none is, so they count as a number that no logarithm is. */
      if (isnan(y[i]))
        y[i] = 1e6;
    }
    uint64_t hash = rws_hash_bytes(y, ARGUMENTS * sizeof(double));
    if (hash != functions[f].hash) {
      printf("FAILED: the %s() results hash to %016llx\n", functions[f].name, (unsigned long long) hash);
      failures++;
    }
  }

  free(x);
  free(y);
  return failures ? 1 : 0;
}
