/*
 * Checks that rws_exp() gives the same doubles from every compiler and on
 * every processor, by one hash of what it gives for two million arguments.
 * A reader computes the vectors of a glm() fit with it, so a build in
 * which it gives others has to say so in rws_exp_exact().
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "rws-internal.h"
#include "rws-zstd.h"

#define SKIPPED 77

/* The arguments of exp_digest() in tests/suite/test-glm.R, which says what
   they cover. Each is exact, or one product. */
enum { EVEN = 1 << 20, MANTISSAS = 1024, LOW = -60, HIGH = 8, FLOOR_FROM = 45000, FLOOR_TO = 46100 };
enum { ARGUMENTS = 2 * EVEN + 2 * MANTISSAS * (HIGH - LOW + 1) + FLOOR_TO - FLOOR_FROM + 1 };

static const uint64_t expected = 0xcc1212dce8b86330u;

static void make_arguments(double* x)
{
  size_t n = 0;
  for (int i = 1; i <= EVEN; i++)
    x[n++] = (i - EVEN / 2) * (700.0 / (EVEN / 2));
  for (int i = 1; i <= EVEN; i++)
    x[n++] = (i - EVEN / 2) / 16384.0;
  for (int sign = 1; sign >= -1; sign -= 2) {
    for (int e = LOW; e <= HIGH; e++) {
      for (int i = 0; i < MANTISSAS; i++)
        x[n++] = sign * ldexp(1 + i / 1024.0, e);
    }
  }
  for (int i = FLOOR_FROM; i <= FLOOR_TO; i++)
    x[n++] = -36 - i / 1048576.0;
}

/* Whether rws_exp() says that it is exact on 'machine', having checked
   that it is. */
static bool check(const char* machine, const double* x, double* y, int* failures)
{
  if (!rws_exp_exact()) {
    printf("skipped %s: the exponential is not exact\n", machine);
    return false;
  }

  for (size_t i = 0; i < ARGUMENTS; i++)
    y[i] = rws_exp(x[i]);
  uint64_t hash = rws_hash_bytes(y, ARGUMENTS * sizeof(double));
  if (hash != expected) {
    printf("FAILED %s: the exponentials hash to %016llx\n", machine, (unsigned long long) hash);
    (*failures)++;
  }
  return true;
}

int main(void)
{
  double* x = malloc(ARGUMENTS * sizeof(double));
  double* y = malloc(ARGUMENTS * sizeof(double));
  if (!x || !y) {
    printf("FAILED: out of memory\n");
    return 1;
  }
  make_arguments(x);

  int failures = 0;
  bool checked = check("on this machine", x, y, &failures);
  rws_qr_test_machine(RWS_QR_WITHOUT_FMA);
  checked = check("without FMA instructions", x, y, &failures) || checked;
  rws_qr_test_machine(RWS_QR_THIS_MACHINE);

  free(x);
  free(y);
  if (failures)
    return 1;
  return checked ? 0 : SKIPPED;
}
