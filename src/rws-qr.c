#include <float.h>
#include <math.h>
#include <stdlib.h>

#include "rws-internal.h"

/*
 * Every sum and product in this file is the one that is written. A
 * compiler that was told it may regroup them (-fassociative-math, which
 * needs -fno-signed-zeros and -fno-trapping-math to take effect) adds the
 * products of four steps to one another first, and divides by the
 * diagonal where a column's last step multiplies by its reciprocal.
 * rws-internal.h refuses such a build where a macro shows it, which GCC
 * defines and clang does not. clang takes the pragma from version 11,
 * and Apple's versions are numbered ahead of those.
 */
#if defined(__clang__) && __clang_major__ >= 13
# pragma clang fp reassociate(off)
#endif

/*
 * The QR matrix that lm() and glm() keep, replayed from the model matrix
 * it was computed from.
 *
 * LINPACK's dqrdc2 leaves a matrix of n rows and p columns whose column k,
 * below the first p rows, is
 *
 *   a = x[, k]
 *   for l in 0 .. k-1:  a = a + t[l, k] * qr[, l]
 *   qr[, k] = a * (1 / -qr[k, k])
 *
 * where x is the model matrix, with each row multiplied by the square root
 * of its weight in a weighted fit, and t[l, k] is one scalar per step.
 * Every line is one BLAS call that works on each row by itself, so a
 * reader that repeats them gets the same bits. A model matrix is mostly
 * indicators, whole numbers and decimals, which the block codecs pack far
 * below the 8 bytes that an element of the QR matrix takes.
 *
 * After RWS_QR_MARKER come
 *
 *   rows and columns, as varints
 *   a flags byte: RWS_QR_FUSED, RWS_QR_SCALED
 *   a byte per column: RWS_QR_RAW, RWS_QR_REPLAYED or RWS_QR_LOOKED_UP
 *   if any is RWS_QR_LOOKED_UP, the position of the model frame as a varint
 *     and, for each that is, two varints: which column of the frame it is
 *     looked up in, and how many different values that has
 *   the first p rows, as p * p doubles in column order
 *   the scalars of each replayed column k, k of them, as doubles
 *   for each column that is looked up, a double for each of those values
 *   with RWS_QR_SCALED, the scale of each row below the first p: n - p
 *     doubles after their count, or as a row dictionary of one column
 *     after RWS_MATRIX_MARKER, as a vector's are
 *   with RWS_QR_PRODUCT, a multiplier for each column, as doubles
 *   for each column in order,
 *     if it is raw, its n - p doubles below the first p rows;
 *     otherwise the n doubles of that column of the model matrix, unless
 *     it is looked up, a varint count of corrections and, for each, the
 *     varint distance in rows from the one before it (from row p for the
 *     first) and the 8 bytes of the element
 *   the XXH64 of the bytes of the whole matrix, with seed 0
 *
 * The doubles are payloads for the numeric block codecs, each starting a
 * block. A column of the model matrix has every row, though the first p
 * are not used, so that its blocks can be predicted from a vector of n
 * rows that the stream already holds, as the columns of a vector of that
 * length are: a model's predictors are often columns of a data frame
 * written before it. Only the whole matrix enters the prediction
 * histories. A dictionary of scales can take a shared dictionary slot.
 *
 * A column that is looked up is replayed like any other. The matrix is then
 * an element of a list, fit$qr, that is an element of another, the fit. The
 * position of the model frame is one in the fit, which a reader has the
 * frame of by then. A column of the model matrix that stands for a factor,
 * whatever its contrasts, has one value for each of the factor's levels, and
 * so has any other that is a function of a column of the frame. The column
 * that it is looked up in is a vector of n strings, integers or logicals.
 * Its different values are numbered in the order that it first has them.
 * Both need RWS_VERSION_QR_LOOKUPS.
 *
 * A reader multiplies the rows of a replayed column below the first p by
 * their scales, if there are any, runs the steps above against the columns
 * it has, and puts the corrections in before any later column is computed
 * from this one.
 *
 * The matrix can be that of a glm() fit, whose linear predictors are its
 * model matrix times its coefficients, and whose weights are the squares
 * of the scales. With RWS_QR_PRODUCT a reader adds each replayed column of
 * the model matrix, every row of it, times its multiplier to a vector of
 * zeros, in the order of the columns, rounding as a step does: that is
 * what the reference dgemv computes. A column that is not replayed has a
 * multiplier of zero. With RWS_QR_KEEPS_SCALES, which needs RWS_QR_SCALED,
 * it keeps the scales. A later vector of the stream takes each: see
 * rws-glm.c. Both flags need RWS_VERSION_GLM.
 *
 * How a step rounds is the writer's BLAS's business: R's reference BLAS
 * fuses the multiply and the add on arm64 and rounds each on x86-64. The
 * flag says which the writer found to fit, and every reader has both.
 * Corrections cover whatever else a BLAS computes differently.
 *
 * The digest that ends a stream says that a reader has the bytes that were
 * written, and not that its arithmetic gave the matrix that they stand for.
 * The hash of the matrix does: a reader whose loops passed exact_loops()
 * and still round otherwise somewhere refuses it.
 */

#define RWS_QR_RAW 0
#define RWS_QR_REPLAYED 1
#define RWS_QR_LOOKED_UP 2

#define RWS_QR_FUSED 0x01
#define RWS_QR_SCALED 0x02
#define RWS_QR_PRODUCT 0x04
#define RWS_QR_KEEPS_SCALES 0x08

/* The reader runs up to this many steps on every element. */
RWS_ENSURES_IF_TRUE(columns >= 1 && columns <= RWS_QR_MAX_COLUMNS && columns < rows)
static bool valid_shape(uint64_t rows, uint64_t columns)
{
  return columns >= 1 && columns <= RWS_QR_MAX_COLUMNS && rows > columns;
}

/* ---- columns of the model matrix that are looked up ---- */

size_t rws_code_vector(SEXP x, size_t n, uint8_t* codes)
{
  /* at most a quarter full */
  enum { BITS = 10, SLOTS = 1 << BITS };
  uint64_t keys[SLOTS] = { 0 };
  uint8_t numbers[SLOTS];
  size_t count = 0;

  /* R has one string of each spelling and encoding. No key is zero. */
  const SEXP* strings = TYPEOF(x) == STRSXP ? STRING_PTR_RO(x) : NULL;
  const int* integers = TYPEOF(x) == STRSXP ? NULL : DATAPTR_RO(x);
  for (size_t i = 0; i < n; i++) {
    RWS_GHOST(if (!strings) {)
      RWS_TRUSTED_BOUND(
        RWS_ROOM(integers) >= n * 4,
        "the logicals and integers that read_codes() and code_factor() take are both four bytes"
      );
    RWS_GHOST(})
    uint64_t key = strings != NULL ? (uint64_t) (uintptr_t) strings[i] :
                                     UINT64_C(1) << 32 | (uint32_t) integers[i];
    size_t slot = (size_t) (key * UINT64_C(0x9E3779B97F4A7C15) >> (64 - BITS));
    while (keys[slot] != key && keys[slot] != 0)
      slot = (slot + 1) & (SLOTS - 1);

    if (keys[slot] == 0) {
      if (count == RWS_QR_LEVELS)
        return 0;
      keys[slot] = key;
      numbers[slot] = (uint8_t) count++;
    }
    codes[i] = numbers[slot];
  }
  return count;
}

/* The column that has the value in 'table' of each element's code. */
RWS_TAKES(x, n) RWS_TAKES(codes, n) RWS_TAKES(table, levels)
static void look_up(
  double* restrict x,
  const uint8_t* restrict codes,
  size_t n,
  const double* restrict table
  RWS_GHOST(, size_t levels)
) {
  for (size_t i = 0; i < n; i++) {
    RWS_TRUSTED_BOUND(
      levels >= RWS_QR_LEVELS || codes[i] < levels,
      "a reader's codes are those that rws_code_vector() numbered from 0, and it compared their count with this"
    );
    x[i] = table[codes[i]];
  }
}

/* ---- the steps, as both sides run them ---- */

/* GCC at -O2 makes vector code of a loop only where it knows the count, so
   the loops over rows take this many at a time, and the rest one by one. */
#define LANES 4

typedef void (*axpy_fn)(double* restrict y, const double* restrict x, double t, size_t n);

/* Four steps in a row, on columns 'stride' doubles apart. A step works on
   each row by itself, so taking a row through all four before the next one
   gives the bits that one step at a time does, and reads and writes 'y'
   once and not four times. */
typedef void (*axpy4_fn)(double* restrict y, const double* x, size_t stride, const double* t, size_t n);

/* 'four' is NULL where steps are only taken one at a time. */
typedef struct step_loops {
  axpy_fn one;
  axpy4_fn four;
} step_loops;

/* Rows that go through every step of a column before the next rows do, so
   that a column's steps read each earlier column from the cache once. */
#define STEP_ROWS 1024

/* Without fused instructions to compile to, fma() is a call for every
   element, into a C library that may compute it in software, and not
   correctly rounded. Compile the loop for them anyway and take it where
   the processor has them, and soft_fma() where it does not. GCC and clang,
   clang-cl too, compile a function for them by an attribute; MSVC compiles
   their intrinsic for any processor. */
#if (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__)) && \
    !defined(__FMA__)
# define RWS_QR_FMA_TARGET 1
# define FUSED_TARGET __attribute__((target("fma")))
# define FUSED_INSTRUCTION(x, y, z) __builtin_fma(x, y, z)
# define AVX_TARGET __attribute__((target("avx")))
# include <cpuid.h>
# include <immintrin.h>

/* ECX of CPUID leaf 1, or 0 where there is none */
static unsigned int cpu_features(void)
{
  unsigned int eax, ebx, ecx, edx;
  return __get_cpuid(1, &eax, &ebx, &ecx, &edx) ? ecx : 0;
}

static unsigned int saved_registers(void)
{
  unsigned int low, high;
  __asm__("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
  return low;
}
/* ARM64EC defines _M_X64 too. */
#elif (defined(_M_X64) || defined(_M_IX86)) && !defined(_M_ARM64EC) && defined(_MSC_VER) && \
    !defined(__clang__)
# define RWS_QR_FMA_TARGET 1
# define FUSED_TARGET
# define FUSED_INSTRUCTION(x, y, z) _mm_cvtsd_f64(_mm_fmadd_sd(_mm_set_sd(x), _mm_set_sd(y), _mm_set_sd(z)))
# define AVX_TARGET
# include <intrin.h>

static unsigned int cpu_features(void)
{
  int info[4];
  __cpuid(info, 0);
  if (info[0] < 1)
    return 0;

  __cpuid(info, 1);
  return (unsigned int) info[2];
}

static unsigned int saved_registers(void)
{
  return (unsigned int) _xgetbv(0);
}
#endif

#ifdef RWS_QR_FMA_TARGET
FUSED_TARGET
static void axpy_fused_target(double* restrict y, const double* restrict x, double t, size_t n)
{
  size_t i = 0;
  for (; i + LANES <= n; i += LANES) {
    for (size_t j = 0; j < LANES; j++)
      y[i + j] = FUSED_INSTRUCTION(t, x[i + j], y[i + j]);
  }
  for (; i < n; i++)
    y[i] = FUSED_INSTRUCTION(t, x[i], y[i]);
}

FUSED_TARGET
static void axpy4_fused_target(double* restrict y, const double* x, size_t stride, const double* t, size_t n)
{
  const double* x0 = x;
  const double* x1 = x0 + stride;
  const double* x2 = x1 + stride;
  const double* x3 = x2 + stride;
  double t0 = t[0], t1 = t[1], t2 = t[2], t3 = t[3];
  size_t i = 0;
  for (; i + LANES <= n; i += LANES) {
    for (size_t j = 0; j < LANES; j++) {
      double a = FUSED_INSTRUCTION(t0, x0[i + j], y[i + j]);
      a = FUSED_INSTRUCTION(t1, x1[i + j], a);
      a = FUSED_INSTRUCTION(t2, x2[i + j], a);
      y[i + j] = FUSED_INSTRUCTION(t3, x3[i + j], a);
    }
  }
  for (; i < n; i++) {
    double a = FUSED_INSTRUCTION(t0, x0[i], y[i]);
    a = FUSED_INSTRUCTION(t1, x1[i], a);
    a = FUSED_INSTRUCTION(t2, x2[i], a);
    y[i] = FUSED_INSTRUCTION(t3, x3[i], a);
  }
}

/* __builtin_cpu_supports() answers this from the compiler's runtime
   library, which a Rust program on macOS is linked without. Asked once, as
   CPUID can take a virtual machine longer than a product of a few rows. */
static bool has_avx(void)
{
  static int known = -1;
  if (known >= 0)
    return known;

  /* the instructions, and XGETBV to ask what the system saves */
  const unsigned int needed = (1u << 28) | (1u << 27);
  bool has = (cpu_features() & needed) == needed;

  /* the instructions fault unless the system saves the registers of both
     SSE and AVX */
  known = has && (saved_registers() & 0x6) == 0x6;
  return known;
}

static bool has_fma(void)
{
  return has_avx() && (cpu_features() & (1u << 12)) != 0;
}
#else
RWS_TAKES(y, n) RWS_TAKES(x, n)
static void axpy_fused(double* restrict y, const double* restrict x, double t, size_t n)
{
  size_t i = 0;
  for (; i + LANES <= n; i += LANES) {
    for (size_t j = 0; j < LANES; j++)
      y[i + j] = fma(t, x[i + j], y[i + j]);
  }
  for (; i < n; i++)
    y[i] = fma(t, x[i], y[i]);
}

RWS_TAKES(y, n) RWS_TAKES(x, 3 * stride + n) RWS_TAKES(t, 4)
static void axpy4_fused(double* restrict y, const double* x, size_t stride, const double* t, size_t n)
{
  const double* x0 = x;
  const double* x1 = x0 + stride;
  const double* x2 = x1 + stride;
  const double* x3 = x2 + stride;
  double t0 = t[0], t1 = t[1], t2 = t[2], t3 = t[3];
  size_t i = 0;
  for (; i + LANES <= n; i += LANES) {
    for (size_t j = 0; j < LANES; j++) {
      double a = fma(t0, x0[i + j], y[i + j]);
      a = fma(t1, x1[i + j], a);
      a = fma(t2, x2[i + j], a);
      y[i + j] = fma(t3, x3[i + j], a);
    }
  }
  for (; i < n; i++) {
    double a = fma(t0, x0[i], y[i]);
    a = fma(t1, x1[i], a);
    a = fma(t2, x2[i], a);
    y[i] = fma(t3, x3[i], a);
  }
}
#endif

/*
 * fma() for processors without the instructions. A C library computes it
 * in software there, and not always correctly rounded: mingw-w64's, which
 * Rtools links, rounds twice, and UCRT's gives +0 for a product that
 * rounds to -0 plus +0, which the check in exact_steps() cannot see. This
 * is musl's fma() and scalbn() (see inst/COPYRIGHTS), with names of our
 * own, its 64-bit count of leading zeros, and the parentheses and casts
 * that compilers warn without. Each operation in it rounds by itself, as in musl: a compiler that
 * fused x * y + z would be computing some results with the instruction.
 */
#if defined(__clang__)
# pragma clang fp contract(off)
#endif
#if defined(__GNUC__) && !defined(__clang__)
# define SOFT_APART __attribute__((optimize("fp-contract=off")))
#else
# define SOFT_APART
#endif

struct soft_num {
  uint64_t m;
  int e;
  int sign;
};

#define SOFT_ZEROINFNAN (0x7ff - 0x3ff - 52 - 1)

static uint64_t soft_bits(double x)
{
  uint64_t bits;
  memcpy(&bits, &x, 8);
  return bits;
}

static struct soft_num soft_normalize(double x)
{
  uint64_t ix = soft_bits(x);
  int e = ix >> 52;
  int sign = e & 0x800;
  e &= 0x7ff;
  if (!e) {
    ix = soft_bits(x * 0x1p63);
    e = ix >> 52 & 0x7ff;
    e = e ? e - 63 : 0x800;
  }
  ix &= (1ull << 52) - 1;
  ix |= 1ull << 52;
  ix <<= 1;
  e -= 0x3ff + 52 + 1;
  return (struct soft_num) { ix, e, sign };
}

static void soft_mul(uint64_t* hi, uint64_t* lo, uint64_t x, uint64_t y)
{
  uint64_t t1, t2, t3;
  uint64_t xlo = (uint32_t) x, xhi = x >> 32;
  uint64_t ylo = (uint32_t) y, yhi = y >> 32;

  t1 = xlo * ylo;
  t2 = xlo * yhi + xhi * ylo;
  t3 = xhi * yhi;
  *lo = t1 + (t2 << 32);
  *hi = t3 + (t2 >> 32) + (t1 > *lo);
}

/* 'x' is not zero. */
static int soft_clz(uint64_t x)
{
#if defined(__GNUC__)
  return __builtin_clzll(x);
#else
  int n = 0;
  for (; !(x >> 63); x <<= 1)
    n++;
  return n;
#endif
}

static double soft_scalbn(double x, int n)
{
  double y = x;
  if (n > 1023) {
    y *= 0x1p1023;
    n -= 1023;
    if (n > 1023) {
      y *= 0x1p1023;
      n -= 1023;
      if (n > 1023)
        n = 1023;
    }
  } else if (n < -1022) {
    /* make sure final n < -53 to avoid double
       rounding in the subnormal range */
    y *= 0x1p-1022 * 0x1p53;
    n += 1022 - 53;
    if (n < -1022) {
      y *= 0x1p-1022 * 0x1p53;
      n += 1022 - 53;
      if (n < -1022)
        n = -1022;
    }
  }
  uint64_t bits = (uint64_t) (0x3ff + n) << 52;
  double scale;
  memcpy(&scale, &bits, 8);
  return y * scale;
}

SOFT_APART
static double soft_fma(double x, double y, double z)
{
  /* normalize so top 10bits and last bit are 0 */
  struct soft_num nx, ny, nz;
  nx = soft_normalize(x);
  ny = soft_normalize(y);
  nz = soft_normalize(z);

  if (nx.e >= SOFT_ZEROINFNAN || ny.e >= SOFT_ZEROINFNAN)
    return x * y + z;
  if (nz.e >= SOFT_ZEROINFNAN) {
    if (nz.e > SOFT_ZEROINFNAN) /* z==0 */
      return x * y;
    return z;
  }

  /* mul: r = x*y */
  uint64_t rhi, rlo, zhi, zlo;
  soft_mul(&rhi, &rlo, nx.m, ny.m);
  /* either top 20 or 21 bits of rhi and last 2 bits of rlo are 0 */

  /* align exponents */
  int e = nx.e + ny.e;
  int d = nz.e - e;
  /* shift bits z<<=kz, r>>=kr, so kz+kr == d, set e = e+kr (== ez-kz) */
  if (d > 0) {
    if (d < 64) {
      zlo = nz.m << d;
      zhi = nz.m >> (64 - d);
    } else {
      zlo = 0;
      zhi = nz.m;
      e = nz.e - 64;
      d -= 64;
      if (d == 0) {
      } else if (d < 64) {
        rlo = rhi << (64 - d) | rlo >> d | !!(rlo << (64 - d));
        rhi = rhi >> d;
      } else {
        rlo = 1;
        rhi = 0;
      }
    }
  } else {
    zhi = 0;
    d = -d;
    if (d == 0) {
      zlo = nz.m;
    } else if (d < 64) {
      zlo = nz.m >> d | !!(nz.m << (64 - d));
    } else {
      zlo = 1;
    }
  }

  /* add */
  int sign = nx.sign ^ ny.sign;
  int samesign = !(sign ^ nz.sign);
  int nonzero = 1;
  if (samesign) {
    /* r += z */
    rlo += zlo;
    rhi += zhi + (rlo < zlo);
  } else {
    /* r -= z */
    uint64_t t = rlo;
    rlo -= zlo;
    rhi = rhi - zhi - (t < rlo);
    if (rhi >> 63) {
      rlo = 0 - rlo;
      rhi = 0 - rhi - !!rlo;
      sign = !sign;
    }
    nonzero = !!rhi;
  }

  /* set rhi to top 63bit of the result (last bit is sticky) */
  if (nonzero) {
    e += 64;
    d = soft_clz(rhi) - 1;
    /* note: d > 0 */
    rhi = rhi << d | rlo >> (64 - d) | !!(rlo << d);
  } else if (rlo) {
    d = soft_clz(rlo) - 1;
    if (d < 0)
      rhi = rlo >> 1 | (rlo & 1);
    else
      rhi = rlo << d;
  } else {
    /* exact +-0 */
    return x * y + z;
  }
  e -= d;

  /* convert to double */
  int64_t i = rhi; /* i is in [1<<62,(1<<63)-1] */
  if (sign)
    i = -i;
  double r = (double) i; /* |r| is in [0x1p62,0x1p63] */

  if (e < -1022 - 62) {
    /* result is subnormal before rounding */
    if (e == -1022 - 63) {
      double c = 0x1p63;
      if (sign)
        c = -c;
      if (r == c) {
        /* min normal after rounding, underflow depends
           on arch behaviour which can be imitated by
           a double to float conversion */
        float fltmin = (float) (0x0.ffffff8p-63 * FLT_MIN * r);
        return DBL_MIN / FLT_MIN * fltmin;
      }
      /* one bit is lost when scaled, add another top bit to
         only round once at conversion if it is inexact */
      if (rhi << 53) {
        i = rhi >> 1 | (rhi & 1) | 1ull << 62;
        if (sign)
          i = -i;
        r = (double) i;
        r = 2 * r - c; /* remove top bit */

        /* raise underflow portably, such that it
           cannot be optimized away */
        {
          double tiny = DBL_MIN / FLT_MIN * r;
          r += (double) (tiny * tiny) * (r - r);
        }
      }
    } else {
      /* only round once when scaled */
      d = 10;
      i = (rhi >> d | !!(rhi << (64 - d))) << d;
      if (sign)
        i = -i;
      r = (double) i;
    }
  }
  return soft_scalbn(r, e);
}

SOFT_APART
RWS_TAKES(y, n) RWS_TAKES(x, n)
static void axpy_fused_soft(double* restrict y, const double* restrict x, double t, size_t n)
{
  for (size_t i = 0; i < n; i++)
    y[i] = soft_fma(t, x[i], y[i]);
}

SOFT_APART
RWS_TAKES(x, n) RWS_TAKES(y, n)
static double dot_fused_soft(const double* x, const double* y, size_t n, double sum)
{
  for (size_t i = 0; i < n; i++)
    sum = soft_fma(x[i], y[i], sum);
  return sum;
}
#if defined(__clang__)
# pragma clang fp contract(on)
#endif

/* The product is rounded before it is added. A compiler that fuses the two
   does so within an expression, which a product kept in memory between two
   loops is not; exact_steps() checks what this compiled to. */
#if defined(__clang__)
# pragma clang fp contract(off)
#elif defined(__GNUC__)
__attribute__((optimize("fp-contract=off")))
#endif
RWS_TAKES(y, n) RWS_TAKES(x, n)
static void axpy_separate(double* restrict y, const double* restrict x, double t, size_t n)
{
  double product[256];
  for (size_t start = 0; start < n; start += 256) {
    size_t count = n - start < 256 ? n - start : 256;
    const double* from = x + start;
    double* to = y + start;

    size_t i = 0;
    for (; i + LANES <= count; i += LANES) {
      for (size_t j = 0; j < LANES; j++)
        product[i + j] = t * from[i + j];
    }
    for (; i < count; i++)
      product[i] = t * from[i];

    i = 0;
    for (; i + LANES <= count; i += LANES) {
      for (size_t j = 0; j < LANES; j++)
        to[i + j] += product[i + j];
    }
    for (; i < count; i++)
      to[i] += product[i];
  }
}

/* As above, but with products that are not kept in memory, so a compiler
   that ignores what turns fusing off here can fuse them: exact_loops()
   does without this loop then. */
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("fp-contract=off")))
#endif
RWS_TAKES(y, n) RWS_TAKES(x, 3 * stride + n) RWS_TAKES(t, 4)
static void axpy4_separate(double* restrict y, const double* x, size_t stride, const double* t, size_t n)
{
  const double* x0 = x;
  const double* x1 = x0 + stride;
  const double* x2 = x1 + stride;
  const double* x3 = x2 + stride;
  double t0 = t[0], t1 = t[1], t2 = t[2], t3 = t[3];
  size_t i = 0;
  for (; i + LANES <= n; i += LANES) {
    for (size_t j = 0; j < LANES; j++) {
      double p0 = t0 * x0[i + j];
      double p1 = t1 * x1[i + j];
      double p2 = t2 * x2[i + j];
      double p3 = t3 * x3[i + j];
      double a = y[i + j] + p0;
      a = a + p1;
      a = a + p2;
      y[i + j] = a + p3;
    }
  }
  for (; i < n; i++) {
    double p0 = t0 * x0[i];
    double p1 = t1 * x1[i];
    double p2 = t2 * x2[i];
    double p3 = t3 * x3[i];
    double a = y[i] + p0;
    a = a + p1;
    a = a + p2;
    y[i] = a + p3;
  }
}

/* As above, for processors with AVX, whose registers hold four doubles. A
   product and a sum of four round each as they would one. clang-cl before
   version 19 and GCC before 4.9 declare the intrinsics only in a build for
   AVX, and go without this loop. */
#if defined(RWS_QR_FMA_TARGET) && !(defined(_MSC_VER) && defined(__clang__) && __clang_major__ < 19) && \
    !(defined(__GNUC__) && !defined(__clang__) && __GNUC__ * 100 + __GNUC_MINOR__ < 409)
# define RWS_QR_AVX_TARGET 1
# if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("fp-contract=off")))
# endif
AVX_TARGET
static void axpy4_separate_avx(double* restrict y, const double* x, size_t stride, const double* t, size_t n)
{
  const double* x0 = x;
  const double* x1 = x0 + stride;
  const double* x2 = x1 + stride;
  const double* x3 = x2 + stride;
  __m256d t0 = _mm256_set1_pd(t[0]), t1 = _mm256_set1_pd(t[1]);
  __m256d t2 = _mm256_set1_pd(t[2]), t3 = _mm256_set1_pd(t[3]);
  size_t i = 0;
  for (; i + 4 <= n; i += 4) {
    __m256d a = _mm256_loadu_pd(y + i);
    a = _mm256_add_pd(a, _mm256_mul_pd(t0, _mm256_loadu_pd(x0 + i)));
    a = _mm256_add_pd(a, _mm256_mul_pd(t1, _mm256_loadu_pd(x1 + i)));
    a = _mm256_add_pd(a, _mm256_mul_pd(t2, _mm256_loadu_pd(x2 + i)));
    a = _mm256_add_pd(a, _mm256_mul_pd(t3, _mm256_loadu_pd(x3 + i)));
    _mm256_storeu_pd(y + i, a);
  }

  /* SSE code is slow on some processors until this, which GCC before
     version 14 leaves out ahead of a call within a file */
  _mm256_zeroupper();
  axpy4_separate(y + i, x + i, stride, t, n - i);
}
#endif

/* The dot products of dqrdc2, added to 'sum' in order as R's own BLAS sums
   them, here with each product rounded before it is added. */
typedef double (*dot_fn)(const double* x, const double* y, size_t n, double sum);

#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("fp-contract=off")))
#endif
RWS_TAKES(x, n) RWS_TAKES(y, n)
static double dot_separate(const double* x, const double* y, size_t n, double sum)
{
  double product[256];
  for (size_t start = 0; start < n; start += 256) {
    size_t count = n - start < 256 ? n - start : 256;
    for (size_t i = 0; i < count; i++)
      product[i] = x[start + i] * y[start + i];
    for (size_t i = 0; i < count; i++)
      sum += product[i];
  }
  return sum;
}

/* What dqrdc2 keeps of the diagonal element 'x' of a reflection: dscal
   multiplies it by the reciprocal of the column's length, and 1 is added
   in a statement of its own. */
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("fp-contract=off")))
#endif
static double kept_element(double x, double reciprocal)
{
  double scaled = x * reciprocal;
  return 1 + scaled;
}
#if defined(__clang__)
# pragma clang fp contract(on)
#endif

#ifdef RWS_QR_FMA_TARGET
FUSED_TARGET
static double dot_fused_target(const double* x, const double* y, size_t n, double sum)
{
  for (size_t i = 0; i < n; i++)
    sum = FUSED_INSTRUCTION(x[i], y[i], sum);
  return sum;
}
#else
RWS_TAKES(x, n) RWS_TAKES(y, n)
static double dot_fused(const double* x, const double* y, size_t n, double sum)
{
  for (size_t i = 0; i < n; i++)
    sum = fma(x[i], y[i], sum);
  return sum;
}
#endif

/*
 * Whether 'axpy' rounds a step as 'fused' says, here and now: a compiler
 * option can fuse the separate loop, and a C library can compute fma()
 * through a wider type and round twice, as mingw-w64's does. Other code
 * can have changed the rounding mode, which rws_exact_division() sees.
 * (1 + e) * (1 + e) + e / 2 for e = DBL_EPSILON is just over halfway
 * between 1 + 2e and 1 + 3e, which only an exact product can tell.
 * Enough elements for vector instructions and a scalar tail.
 *
 * Each loop is checked by itself, as a machine can have one and not the
 * other: a stream needs only the one its flag names.
 */
static bool exact_steps(axpy_fn axpy, bool fused)
{
  volatile double tiny = DBL_MIN;
  if (!rws_exact_division() || !(tiny * 0.5 > 0))
    return false;

  enum { count = 35 };
  double x[count], y[count];
  for (size_t i = 0; i < count; i++) {
    x[i] = 1 + DBL_EPSILON;
    y[i] = DBL_EPSILON / 2;
  }

  axpy_fn volatile steps = axpy;
  volatile double t = 1 + DBL_EPSILON;
  steps(y, x, t, count);
  double expected = fused ? 1 + 3 * DBL_EPSILON : 1 + 2 * DBL_EPSILON;
  for (size_t i = 0; i < count; i++) {
    if (y[i] != expected)
      return false;
  }
  return true;
}

/* Set by tests, to see on any machine what another one reads and writes. */
static rws_qr_machine test_machine = RWS_QR_THIS_MACHINE;

/* What native_fma() found, or -1. */
static int known_native_fma = -1;

rws_qr_machine rws_qr_test_machine(rws_qr_machine machine)
{
  rws_qr_machine before = test_machine;
  test_machine = machine;
  known_native_fma = -1;
  return before;
}

/* The loops whose steps are the processor's instruction, or the C
   library's fma(). */
static axpy_fn native_steps(void)
{
  if (test_machine == RWS_QR_FMA_ROUNDS_TWICE || test_machine == RWS_QR_NEVER_ROUNDS_ONCE)
    return axpy_separate;
#ifdef RWS_QR_FMA_TARGET
  return axpy_fused_target;
#else
  return axpy_fused;
#endif
}

static dot_fn native_dots(void)
{
#ifdef RWS_QR_FMA_TARGET
  return dot_fused_target;
#else
  return dot_fused;
#endif
}

/*
 * Whether fused steps are computed by the loops above, and not by
 * soft_fma(): where the processor has the instructions, or else where the
 * C library's fma() rounds once.
 *
 * Asked once, as rws_fma() comes here for each product. In a mode that
 * exact_steps() refuses, neither passes, which says nothing of what does
 * in another.
 */
static bool native_fma(void)
{
  if (known_native_fma >= 0)
    return known_native_fma;

  bool has = test_machine != RWS_QR_WITHOUT_FMA;
#ifdef RWS_QR_FMA_TARGET
  has = has && has_fma();
#endif

  bool native = has && exact_steps(native_steps(), true);
  if (native || exact_steps(axpy_fused_soft, true))
    known_native_fma = native;
  return native;
}

static axpy_fn fused_steps(void)
{
  if (native_fma())
    return native_steps();
  return test_machine == RWS_QR_NEVER_ROUNDS_ONCE ? axpy_separate : axpy_fused_soft;
}

static dot_fn fused_dots(void)
{
  if (native_fma())
    return native_dots();
  return test_machine == RWS_QR_NEVER_ROUNDS_ONCE ? dot_separate : dot_fused_soft;
}

/* For tests: fma() of each element, as the fused steps compute it. */
void rws_qr_fma(const double* x, const double* y, const double* z, double* out, size_t n)
{
  axpy_fn steps = fused_steps();
  for (size_t i = 0; i < n; i++) {
    out[i] = z[i];
    steps(&out[i], &y[i], x[i], 1);
  }
}

double rws_fma(double x, double y, double z)
{
  double out = z;
  fused_steps()(&out, &y, x, 1);
  return out;
}

/* Whether each of the four steps of 'axpy4' rounds as exact_steps() asks
   one to, while the other three add zero, and whether the four are taken
   one after the other. */
static bool exact_four_steps(axpy4_fn axpy4, bool fused)
{
  enum { count = 35 };
  double x[4 * count], y[count];
  for (size_t i = 0; i < 4 * count; i++)
    x[i] = 1 + DBL_EPSILON;

  axpy4_fn volatile steps = axpy4;
  double expected = fused ? 1 + 3 * DBL_EPSILON : 1 + 2 * DBL_EPSILON;
  for (size_t step = 0; step < 4; step++) {
    double t[4] = { 0 };
    t[step] = 1 + DBL_EPSILON;
    for (size_t i = 0; i < count; i++)
      y[i] = DBL_EPSILON / 2;

    steps(y, x, count, t, count);
    for (size_t i = 0; i < count; i++) {
      if (y[i] != expected)
        return false;
    }
  }

  /* A compiler that was told it may regroup sums can add the products to
     one another before it adds them to 'y', and clang defines no macro
     that says it was told so. These products are exact, fused or not, and
     added to 1 in this order they give 1 + 2e, 1 + 3e, 1 + 2e and 1 + e
     for e = DBL_EPSILON. No other order or grouping of the four additions
     ends on 1 + e. */
  const double in_order[4] = { 1.5, 0.75, -1.5, -1 };
  for (size_t i = 0; i < 4 * count; i++)
    x[i] = DBL_EPSILON;
  for (size_t i = 0; i < count; i++)
    y[i] = 1;

  steps(y, x, count, in_order, count);
  for (size_t i = 0; i < count; i++) {
    if (y[i] != 1 + DBL_EPSILON)
      return false;
  }
  return true;
}

/* The loop that takes four steps that round twice. Only this machine's is
   the one for AVX, so that tests reach the other on any processor. */
static axpy4_fn four_separate(void)
{
#ifdef RWS_QR_AVX_TARGET
  if (test_machine == RWS_QR_THIS_MACHINE && has_avx())
    return axpy4_separate_avx;
#endif
  return axpy4_separate;
}

/* The loop that takes four of the steps of 'one', or NULL. */
static axpy4_fn four_steps(axpy_fn one)
{
#ifdef RWS_QR_FMA_TARGET
  axpy_fn one_fused = axpy_fused_target;
  axpy4_fn four_fused = axpy4_fused_target;
#else
  axpy_fn one_fused = axpy_fused;
  axpy4_fn four_fused = axpy4_fused;
#endif

  if (test_machine == RWS_QR_FOUR_ROUND_OTHERWISE) {
    if (one == axpy_separate)
      return native_fma() ? four_fused : NULL;
    return axpy4_separate;
  }

  if (one == axpy_separate)
    return four_separate();
  return one == one_fused ? four_fused : NULL;
}

/* The loops whose steps round as 'fused' says, and whether they do here
   and now. A loop of four is given only if it was seen to in the same
   rounding mode as the loop of one: rounding down, a fused loop passes for
   a separate one. Without it, steps are taken one at a time. */
static bool exact_loops(bool fused, step_loops* loops)
{
  loops->one = fused ? fused_steps() : axpy_separate;
  loops->four = NULL;
  if (!exact_steps(loops->one, fused))
    return false;

  axpy4_fn four = four_steps(loops->one);
  if (four != NULL && exact_four_steps(four, fused))
    loops->four = four;
  return true;
}

bool rws_qr_exact(bool fused)
{
  step_loops loops;
  return exact_loops(fused, &loops);
}

bool rws_qr_takes_avx(void)
{
  step_loops loops;
  return exact_loops(false, &loops) && loops.four != NULL && loops.four != axpy4_separate;
}

/* ---- a matrix product in the reference BLAS's order (rws-product.c) ---- */

/* The steps of this many columns of the source go through each block of
   rows together, as the loops of four take them. */
#define PRODUCT_TERMS 4

/*
 * 'count' rows of a column of the source, as doubles, less the column's
 * center and over its scale where the product has them: what sweep()
 * leaves, with a rounding after each. Each case has a loop of its own,
 * since a division that changes nothing still takes its time.
 */
RWS_TAKES(to, count) RWS_REQUIRES(term < m->terms && first <= m->rows && count <= m->rows - first)
static void centred_column(const rws_product* m, size_t term, size_t first, size_t count, double* restrict to)
{
  size_t start = term * m->rows + first;
  if (m->width == 4) {
    const int32_t* from = (const int32_t*) m->source + start;
    for (size_t i = 0; i < count; i++)
      to[i] = (double) from[i];
  } else {
    memcpy(to, (const double*) m->source + start, count * sizeof(double));
  }

  if (m->center != NULL) {
    double less = m->center[term];
    for (size_t i = 0; i < count; i++)
      to[i] = to[i] - less;
  }

  if (m->scale != NULL) {
    double over = m->scale[term];
    for (size_t i = 0; i < count; i++)
      to[i] = to[i] / over;
  }
}

/* Whether a column is centred and scaled with a subtraction and a division
   of its own for each element: a compiler that was told it may multiply by
   a reciprocal gives another quotient for 3 over 10. */
static bool exact_centring(void)
{
  enum { count = 35 };
  double source[count], to[count];
  volatile double four = 4, one = 1, ten = 10;
  for (size_t i = 0; i < count; i++)
    source[i] = four;

  double center = one, scale = ten;
  rws_product m = { .width = 8, .rows = count, .terms = 1, .center = &center, .scale = &scale };
  m.source = source;
  centred_column(&m, 0, 0, count, to);
  for (size_t i = 0; i < count; i++) {
    if (to[i] != 0.3)
      return false;
  }
  return true;
}

bool rws_product_rows(const rws_product* m, size_t first, size_t count, double* out, size_t stride, double* work)
{
  step_loops loops;
  if (count > RWS_PRODUCT_ROWS || !exact_loops(m->fused, &loops) || !exact_centring())
    return false;

  for (size_t j = 0; j < m->columns; j++)
    memset(out + j * stride, 0, count * sizeof(double));

  for (size_t term = 0; term < m->terms; term += PRODUCT_TERMS) {
    size_t taken = m->terms - term < PRODUCT_TERMS ? m->terms - term : PRODUCT_TERMS;
    for (size_t l = 0; l < taken; l++)
      centred_column(m, term + l, first, count, work + l * count);

    for (size_t j = 0; j < m->columns; j++) {
      const double* t = m->factor + j * m->terms + term;
      double* y = out + j * stride;
      if (taken == PRODUCT_TERMS && loops.four != NULL) {
        loops.four(y, work, count, t, count);
        continue;
      }
      for (size_t l = 0; l < taken; l++)
        loops.one(y, work + l * count, t[l], count);
    }
  }
  return true;
}

/*
 * Column k below the first p rows, from 'a', which holds those rows of the
 * model matrix: 'count' rows starting 'first' rows down. 'columns' is the
 * first such row of column 0, and each later column is 'stride' doubles on.
 */
RWS_TAKES(a, count) RWS_TAKES(t, k)
RWS_REQUIRES(from <= k && k <= RWS_QR_MAX_COLUMNS)
RWS_REQUIRES(first <= stride && count <= stride - first)
RWS_TAKES(columns, k * stride)
static void replay_steps(
  double* a,
  size_t first,
  size_t count,
  const double* columns,
  size_t stride,
  size_t from,
  size_t k,
  const double* t,
  step_loops loops
) {
  size_t l = from;
  if (loops.four != NULL) {
    for (; l + 4 <= k; l += 4)
      loops.four(a, columns + l * stride + first, stride, t + l, count);
  }
  for (; l < k; l++)
    loops.one(a, columns + l * stride + first, t[l], count);
}

/* Steps 'from' to k-1 on every row, a block of rows at a time. */
RWS_TAKES(a, count) RWS_TAKES(t, k) RWS_REQUIRES(k <= RWS_QR_MAX_COLUMNS && count <= stride)
RWS_TAKES(columns, k * stride)
static void replay_rows(
  double* a,
  size_t count,
  const double* columns,
  size_t stride,
  size_t from,
  size_t k,
  const double* t,
  step_loops loops
) {
  if (from >= k)
    return;

  for (size_t first = 0; first < count; first += STEP_ROWS) {
    size_t rows = count - first < STEP_ROWS ? count - first : STEP_ROWS;
    replay_steps(a + first, first, rows, columns, stride, from, k, t, loops);
  }
}

RWS_TAKES(a, count) RWS_TAKES(t, k) RWS_REQUIRES(k <= RWS_QR_MAX_COLUMNS && count <= stride)
RWS_TAKES(columns, k * stride)
static void replay_column(
  double* a,
  size_t count,
  const double* columns,
  size_t stride,
  size_t k,
  const double* t,
  double reciprocal,
  step_loops loops
) {
  for (size_t first = 0; first < count; first += STEP_ROWS) {
    size_t rows = count - first < STEP_ROWS ? count - first : STEP_ROWS;
    double* block = a + first;
    replay_steps(block, first, rows, columns, stride, 0, k, t, loops);
    for (size_t i = 0; i < rows; i++)
      block[i] *= reciprocal;
  }
}

/* A NaN that a replay gives has whatever sign and payload the processor
   makes, so it is never taken for the one that was stored. */
static inline bool same_double(double replayed, double stored)
{
  uint64_t a, b;
  memcpy(&a, &replayed, 8);
  memcpy(&b, &stored, 8);
  return a == b && replayed == replayed;
}

/* ---- reader ---- */

size_t rws_qr_shape(rws_reader* r, size_t* rows)
{
  uint64_t nr = rws_get_varint(r);
  uint64_t nc = rws_get_varint(r);
  if (!valid_shape(nr, nc) || nr > (uint64_t) R_XLEN_T_MAX / nc)
    rws_corrupt("invalid QR matrix dimensions");

  *rows = (size_t) nr;
  return (size_t) (nr * nc);
}

/* 'n' doubles written as a vector's are: after their count, or as a row
   dictionary of one column. */
RWS_TAKES(out, n) RWS_REQUIRES(n > 0)
static void read_doubles(rws_reader* r, double* out, size_t n)
{
  uint64_t length = rws_get_varint(r);
  if (length == RWS_MATRIX_MARKER) {
    size_t rows, distinct;
    if (!rws_has_feature(r->block_versions, RWS_VERSION_MATRIX_ROWS) ||
        rws_matrix_shape(r, &rows, &distinct, 8) != n || rows != n)
      rws_corrupt("invalid QR matrix scales");
    RWS_TRUSTED_BOUND(
      distinct <= rows && rows <= RWS_MATRIX_MAX_ROWS,
      "rws_matrix_shape() checked both row counts of the single column"
    );
    rws_read_matrix(r, (uint8_t*) out, n, 8, rows, distinct);
    return;
  }

  if (length != n)
    rws_corrupt("invalid QR matrix scales");
  rws_get_bytes(r, out, n * 8);
}

/* The element at 'at' of the list that holds the one being read. */
static SEXP enclosing_element(rws_reader* r, uint64_t at)
{
  const rws_filling* holder = r->filling != NULL ? r->filling->previous : NULL;
  if (holder == NULL || at >= (uint64_t) XLENGTH(holder->list))
    rws_corrupt("invalid QR matrix model frame");

  SEXP element = VECTOR_ELT(holder->list, (R_xlen_t) at);
  if (TYPEOF(element) != VECSXP)
    rws_corrupt("invalid QR matrix model frame");
  return element;
}

/* rws_code_vector() of a column of 'frame', which has to have 'n' elements. */
RWS_TAKES(codes, n)
static size_t read_codes(SEXP frame, uint64_t column, size_t n, uint8_t* codes)
{
  SEXP x = column < (uint64_t) XLENGTH(frame) ? VECTOR_ELT(frame, (R_xlen_t) column) : R_NilValue;
  bool usable = TYPEOF(x) == STRSXP || TYPEOF(x) == INTSXP || TYPEOF(x) == LGLSXP;
  if (!usable || ALTREP(x) || (size_t) XLENGTH(x) != n)
    rws_corrupt("invalid QR matrix lookup");
  return rws_code_vector(x, n, codes);
}

void rws_read_qr(rws_reader* r, double* data, size_t n, size_t rows)
{
  size_t p = n / rows;
  size_t below = rows - p;
  uint8_t flags = rws_get_u8(r);
  uint8_t known = RWS_QR_FUSED | RWS_QR_SCALED;
  if (rws_has_feature(r->block_versions, RWS_VERSION_GLM))
    known |= RWS_QR_PRODUCT | RWS_QR_KEEPS_SCALES;
  if ((flags & ~known) || ((flags & RWS_QR_KEEPS_SCALES) && !(flags & RWS_QR_SCALED)))
    rws_corrupt("invalid QR matrix flags");

  uint8_t kinds[RWS_QR_MAX_COLUMNS];
  rws_get_bytes(r, kinds, p);
  size_t n_scalars = 0, n_lookups = 0, n_values = 0;
  uint8_t last_kind = rws_has_feature(r->block_versions, RWS_VERSION_QR_LOOKUPS) ? RWS_QR_LOOKED_UP : RWS_QR_REPLAYED;
  for (size_t k = 0; k < p; k++) {
    if (kinds[k] > last_kind)
      rws_corrupt("invalid QR matrix column");
    if (kinds[k] != RWS_QR_RAW)
      n_scalars += k;
    n_lookups += kinds[k] == RWS_QR_LOOKED_UP;
  }

  /* what is looked up in the model frame: which of its columns, and the
     number of different values */
  SEXP frame = R_NilValue;
  uint64_t sources[RWS_QR_MAX_COLUMNS];
  uint16_t levels[RWS_QR_MAX_COLUMNS];
  if (n_lookups > 0)
    frame = enclosing_element(r, rws_get_varint(r));
  for (size_t k = 0; k < p; k++) {
    if (kinds[k] != RWS_QR_LOOKED_UP)
      continue;
    sources[k] = rws_get_varint(r);
    uint64_t count = rws_get_varint(r);
    if (count == 0 || count > RWS_QR_LEVELS)
      rws_corrupt("invalid QR matrix lookup");
    levels[k] = (uint16_t) count;
    n_values += (size_t) count;
  }

  bool fused = flags & RWS_QR_FUSED;

  SEXP top_ = PROTECT(Rf_allocVector(REALSXP, (R_xlen_t) (p * p)));
  SEXP scalars_ = PROTECT(Rf_allocVector(REALSXP, (R_xlen_t) n_scalars));
  SEXP scale_ = PROTECT(Rf_allocVector(REALSXP, flags & RWS_QR_SCALED ? (R_xlen_t) below : 0));
  SEXP values_ = PROTECT(Rf_allocVector(REALSXP, (R_xlen_t) n_values));
  SEXP codes_ = PROTECT(Rf_allocVector(RAWSXP, n_lookups > 0 ? (R_xlen_t) rows : 0));
  const double* top = REAL(top_);
  const double* scalars = REAL(scalars_);
  const double* scale = REAL(scale_);
  rws_get_bytes(r, REAL(top_), p * p * 8);
  rws_get_bytes(r, REAL(scalars_), n_scalars * 8);
  rws_get_bytes(r, REAL(values_), n_values * 8);
  if (flags & RWS_QR_SCALED)
    read_doubles(r, REAL(scale_), below);

  /* What a vector of a glm() fit takes later. An error leaves it for the
     reader to free. */
  double multipliers[RWS_QR_MAX_COLUMNS];
  double* product = NULL;
  if (flags & (RWS_QR_PRODUCT | RWS_QR_KEEPS_SCALES)) {
    rws_keep_qr(&r->kept_qr, rows, p, flags & RWS_QR_PRODUCT, flags & RWS_QR_KEEPS_SCALES);
    if (flags & RWS_QR_KEEPS_SCALES)
      memcpy(r->kept_qr.scales, scale, below * 8);
    if (flags & RWS_QR_PRODUCT) {
      rws_get_bytes(r, multipliers, p * 8);
      RWS_TRUSTED_BOUND(r->kept_qr.rows == rows, "rws_keep_qr() set the rows and rws_get_bytes() leaves them alone");
      product = r->kept_qr.product;
    }
  }

  const double* values = REAL(values_);
  uint64_t coded = UINT64_MAX; /* the column of the frame that 'codes_' is of */
  size_t distinct = 0;         /* and how many different values it has */
  for (size_t k = 0; k < p; k++) {
    double* column = data + k * rows;
    double* a = column + p;
    if (kinds[k] == RWS_QR_RAW) {
      if (product != NULL && multipliers[k] != 0)
        rws_corrupt("invalid QR matrix product");
      rws_get_bytes(r, a, below * 8);
      memcpy(column, top + k * p, p * 8);
      continue;
    }

    if (kinds[k] == RWS_QR_LOOKED_UP) {
      RWS_TRUSTED_BOUND(n_lookups > 0, "the loop over 'kinds' counted this column");
      if (coded != sources[k]) {
        distinct = read_codes(frame, sources[k], rows, RAW(codes_));
        coded = sources[k];
        r->unpolled += rows;
      }
      if (distinct != levels[k])
        rws_corrupt("invalid QR matrix lookup");
      RWS_TRUSTED_BOUND(
        RWS_ROOM(values) >= levels[k] * sizeof(double),
        "n_values is the sum of levels for the lookup columns and values passed only the earlier ones"
      );
      look_up(column, RAW(codes_), rows, values RWS_GHOST(, levels[k]));
      values += levels[k];
    } else {
      rws_get_bytes(r, column, rows * 8);
    }

    /* For each column, and not once: reading one can look for an
       interrupt, and the event handlers that run then can change the
       rounding mode. Nothing runs between here and the last step. */
    step_loops loops;
    RWS_NEED_EXACT(r, exact_loops(fused, &loops));

    /* every row of the model matrix, before the first p give way to
       those of the QR matrix */
    if (product != NULL)
      loops.one(product, column, multipliers[k], rows);
    memcpy(column, top + k * p, p * 8);

    if (flags & RWS_QR_SCALED) {
      for (size_t i = 0; i < below; i++)
        a[i] *= scale[i];
    }
    RWS_TRUSTED_BOUND(
      RWS_ROOM(scalars) >= k * sizeof(double),
      "n_scalars includes k for every non-raw column and scalars passed only the earlier ones"
    );
    replay_column(a, below, data + p, rows, k, scalars, 1.0 / -column[k], loops);
    scalars += k;

    uint64_t count = rws_get_varint(r);
    if (count > below)
      rws_corrupt("invalid QR matrix corrections");
    uint64_t row = 0;
    for (uint64_t j = 0; j < count; j++) {
      uint64_t gap = rws_get_varint(r);
      if (gap >= below - row || (j != 0 && gap == 0))
        rws_corrupt("invalid QR matrix correction");
      row += gap;
      rws_get_bytes(r, a + row, 8);
    }

    /* a step on an element takes about as long as a byte of a block */
    r->unpolled += k * below + (product != NULL ? rows : 0);
    rws_reader_poll(r);
  }
  UNPROTECT(5);

  uint64_t expected;
  rws_get_bytes(r, &expected, sizeof(expected));
  if (rws_hash_bytes(data, n * sizeof(double)) != expected)
    rws_not_restored(r, "a QR matrix");
}

/* ---- writer ---- */

/* What a column of the model matrix is taken to be: whole numbers at one
   of these powers of ten, each to within this much of one, and to within
   this share of the column's largest element. What Q R is off by is
   rounding, which is far less; without the share, small values that vary
   would all be near enough to zero. */
#define SNAP_DIGITS 6
#define SNAP_TOLERANCE 0.01
#define SNAP_RELATIVE 1e-6

/* The scalars of a column's steps are found on a sample of its rows: at
   most this many, and fewer where that many of every column would take
   more than SAMPLE_VALUES doubles. The heavy rows of mark_heavy_rows(),
   at most one for each column, come on top. */
#define SAMPLE_ROWS 30000
#define SAMPLE_VALUES ((size_t) 1 << 19)

/* The sample has the row where a column weighs most among those whose
   scales are certain, unless another weighs this many times as much: see
   mark_heavy_rows(). */
#define HEAVY_SHARE 4

/* Rounds of trying, for each step whose row above the diagonal leaves more
   than one scalar, up to PIN_TRIES others on either side of the one it
   has: see pinned_scalars(). */
#define PIN_ROUNDS 4
#define PIN_TRIES 8

/* Rounds of least squares on what the last round left, then rounds of
   moving one scalar at a time by up to SETTLE_ULPS either way, on up to
   SETTLE_ROWS rows that still differ and as many that may not. A column
   with too many rows wrong to be replayed gets up to SETTLE_GOES goes at
   that, each on the rows that the last one left: one on five times the
   rows takes more steps and saves no more. */
#define SOLVE_ROUNDS 12
#define SETTLE_ROUNDS 6
#define SETTLE_ULPS 6
#define SETTLE_ROWS 1000
#define SETTLE_GOES 3

/* And for each byte that moving scalars can save, as many steps as this.
   For a column, each time that its scalars are looked for, those are the
   corrections of the rows that are wrong or, where too many are for it to
   be replayed, what it takes as it is. For a matrix with a rival, they are
   what the least that a replay can take is under it. At half of this, 36
   fits to factors of 15 to 130 levels took 12% more on x86-64, one of them
   half as much again. Without it, most steps went to a few rows of columns
   that were replayed anyway. */
#define SETTLE_RATE 12000

/* What moving scalars may cost a matrix, in steps on an element for each
   element of it and each of its columns, which is what factoring it took.
   A column that no move helps costs its rows times the square of its
   steps, and the fits measured (tools/qr-replay.md) spend up to 24. */
#define SETTLE_WORK 64

/* What a column that is looked up takes besides its values: which column of
   the model frame that is in, and how many there are. */
#define LOOKUP_SIZE 3

/* A shorter matrix has too little below its first p rows to pay for them
   and for the scalars. */
#define MIN_ROWS 1024

/* A column whose replay gets more than one row in this many wrong is
   written as it is. */
#define CORRECTION_SHARE 8

/* The steps of a column fit one way of rounding and not the other if the
   other gets this many more of 'n' sampled rows wrong. A column of few
   distinct rows, as an indicator after an intercept is, fits both. */
static bool decisive(size_t fewer, size_t more, size_t n)
{
  return more > 2 * fewer + n / 64;
}

/* A matrix none of whose first columns can be replayed is given up: one
   that only looks like a QR matrix would otherwise cost as much to rule
   out, column by column, as it would to factor. */
#define LEADING_COLUMNS 4

/* What the plan keeps from the trial to the write: other trials run in
   between, in the writer's scratch space. */
typedef struct qr_plan {
  size_t rows RWS_AT_MOST(R_XLEN_T_MAX);
  size_t columns RWS_AT_MOST(RWS_QR_MAX_COLUMNS) RWS_AT_MOST(rows) RWS_WHERE(columns < rows);
  bool fused, scaled;
  uint8_t* kinds RWS_POINTS_INSIDE RWS_HAS(columns); /* per column */
  uint8_t* matched RWS_POINTS_INSIDE RWS_HAS(columns); /* per column: whether its replay got every row right */
  double* aux RWS_POINTS_INSIDE RWS_HAS(columns); /* per column: the leading element of its reflection */
  double* reciprocal RWS_POINTS_INSIDE RWS_HAS(columns); /* per column: what its last step multiplies by, or 0 */
  double* scalars RWS_POINTS_INSIDE RWS_HAS(columns * columns); /* column k's are the k from scalars + k * columns */
  double* product RWS_POINTS_INSIDE RWS_HAS(columns * columns); /* column k of Q R as multiples of the reflections: the k + 1
                         from product + k * columns, once the trial has wanted them */
  double* scale RWS_POINTS_INSIDE RWS_HAS(rows); /* if scaled, per row: about right for the first p, which only
                         model_column() divides by, and exact below them. While
                         the trial counts its votes, the least that gives each
                         row below: see row_scales(). */
  double* values RWS_POINTS_INSIDE RWS_HAS(columns * RWS_QR_LEVELS); /* what each code means in a lookup */
  uint8_t* source RWS_POINTS_INSIDE RWS_HAS(columns) RWS_ELEMENTS_BELOW(RWS_QR_FACTORS); /* per column: which of the factors of rws_model it is looked up in */
} qr_plan;

#define PLAN_DOUBLES(rows, columns) ((columns) * (2 + 2 * (columns) + RWS_QR_LEVELS) + (rows))

static size_t plan_size(size_t rows, size_t columns)
{
  return sizeof(qr_plan) + PLAN_DOUBLES(rows, columns) * sizeof(double) + 3 * columns;
}

RWS_GHOST(enum { QR_PLAN_BYTES = sizeof(qr_plan) };)
RWS_CONSTANT(QR_PLAN_BYTES)
RWS_TAKES(space, RWS_VALUE(QR_PLAN_BYTES) + PLAN_DOUBLES(rows, columns) * 8 + 3 * columns)
RWS_REQUIRES(columns <= RWS_QR_MAX_COLUMNS && columns < rows && rows <= R_XLEN_T_MAX)
RWS_ENSURES(result->rows == rows && result->columns == columns)
static qr_plan* plan_at(void* space, size_t rows, size_t columns)
{
  qr_plan* plan = space;
  plan->rows = rows;
  plan->columns = columns;
  double* numbers = (double*) (plan + 1);
  plan->aux = numbers;
  plan->reciprocal = numbers + columns;
  numbers += 2 * columns;
  plan->scalars = numbers;
  plan->product = numbers + columns * columns;
  numbers += 2 * columns * columns;
  plan->scale = numbers;
  plan->values = numbers + rows;
  uint8_t* types = (uint8_t*) (numbers + rows + columns * RWS_QR_LEVELS);
  plan->kinds = types;
  plan->matched = types + columns;
  plan->source = types + 2 * columns;
  return plan;
}

/*
 * A Householder step of dqrdc2 scales a column to length 1 from its
 * diagonal down and adds 1 to the diagonal element, which it keeps
 * elsewhere. So what a column has below its diagonal is at most 1 long,
 * and that length gives the element that was kept. Returns false for a
 * matrix that this rules out, most of them within a few rows.
 */
RWS_TAKES(qr, rows * columns) RWS_TAKES(aux, columns) RWS_REQUIRES(columns <= rows)
static bool reflections(const double* qr, size_t rows, size_t columns, double* aux)
{
  for (size_t k = 0; k < columns; k++) {
    const double* v = qr + k * rows;
    double sum = 0;
    for (size_t i = k + 1; i < rows;) {
      size_t end = rows - i < 256 ? rows : i + 256;
      for (; i < end; i++)
        sum += v[i] * v[i];
      if (!(sum <= 1 + 1e-9))
        return false;
    }
    aux[k] = 1 + sqrt(sum < 1 ? 1 - sum : 0);
  }
  return true;
}

/* The loops below only have to come near a column of Q R, or to a solution
   that is then checked, so they sum in lanes and in any order. */

/* sums[l] += the dot product of 'x' and column l, for each l < k. The
   columns start at 'columns' and are 'stride' doubles apart. */
static void add_dots(const double* x, const double* columns, size_t stride, size_t n, size_t k, double* sums)
{
  for (size_t first = 0; first < n; first += STEP_ROWS) {
    size_t rows = n - first < STEP_ROWS ? n - first : STEP_ROWS;
    const double* a = x + first;
    for (size_t l = 0; l < k; l++) {
      const double* v = columns + l * stride + first;
      double lanes[8] = { 0 };
      size_t i = 0;
      for (; i + 8 <= rows; i += 8) {
        for (size_t j = 0; j < 8; j++)
          lanes[j] += a[i + j] * v[i + j];
      }
      for (; i < rows; i++)
        lanes[0] += a[i] * v[i];
      sums[l] += ((lanes[0] + lanes[1]) + (lanes[2] + lanes[3])) + ((lanes[4] + lanes[5]) + (lanes[6] + lanes[7]));
    }
  }
}

/* out += times[l] * column l, for each l < k. */
RWS_TAKES(out, n) RWS_TAKES(times, k) RWS_TAKES(columns, (k - 1) * stride + n)
RWS_REQUIRES(k > 0 && k <= RWS_QR_MAX_COLUMNS && n <= stride)
static void add_columns(double* restrict out, const double* columns, size_t stride, size_t n, size_t k, const double* times)
{
  for (size_t first = 0; first < n; first += STEP_ROWS) {
    size_t rows = n - first < STEP_ROWS ? n - first : STEP_ROWS;
    double* restrict y = out + first;
    size_t l = 0;
    for (; l + 4 <= k; l += 4) {
      const double* a = columns + l * stride + first;
      const double* b = a + stride;
      const double* c = b + stride;
      const double* d = c + stride;
      double ta = times[l], tb = times[l + 1], tc = times[l + 2], td = times[l + 3];
      size_t i = 0;
      for (; i + LANES <= rows; i += LANES) {
        for (size_t j = 0; j < LANES; j++)
          y[i + j] += (ta * a[i + j] + tb * b[i + j]) + (tc * c[i + j] + td * d[i + j]);
      }
      for (; i < rows; i++)
        y[i] += (ta * a[i] + tb * b[i]) + (tc * c[i] + td * d[i]);
    }
    for (; l < k; l++) {
      const double* a = columns + l * stride + first;
      double ta = times[l];
      size_t i = 0;
      for (; i + LANES <= rows; i += LANES) {
        for (size_t j = 0; j < LANES; j++)
          y[i + j] += ta * a[i + j];
      }
      for (; i < rows; i++)
        y[i] += ta * a[i];
    }
  }
}

/*
 * Column k of Q R as multiples of the reflections, added to that column of
 * R. Applying reflection l, from the last to the first, adds the multiple
 *
 *   c[l] = -dot(v[l], R[, k] + sum of c[m] * v[m] over l < m <= k) / v[l][l]
 *
 * of it, which takes only the products of the reflections with each other.
 * Those are kept in 'cross', where v[l] . v[m] is at [m * columns + l] for
 * l < m, and has to hold the columns before k.
 */
RWS_TAKES(qr, rows * columns) RWS_TAKES(aux, columns) RWS_TAKES(cross, columns * columns) RWS_TAKES(c, columns)
RWS_REQUIRES(k < columns && columns <= RWS_QR_MAX_COLUMNS && columns < rows)
static void product_multiples(const double* qr, size_t rows, size_t columns, const double* aux, size_t k,
                              double* cross, double* c)
{
  const double* r = qr + k * rows;
  double* with = cross + k * columns;
  memset(with, 0, k * sizeof(double));
  add_dots(r + columns, qr + columns, rows, rows - columns, k, with);
  for (size_t l = 0; l < k; l++) {
    const double* v = qr + l * rows;
    double sum = v[k] * aux[k];
    for (size_t i = k + 1; i < columns; i++)
      sum += v[i] * r[i];
    with[l] += sum;
  }

  for (size_t l = k + 1; l-- > 0;) {
    const double* v = qr + l * rows;
    double sum = aux[l] * r[l];
    for (size_t i = l + 1; i <= k; i++)
      sum += v[i] * r[i];
    for (size_t m = l + 1; m <= k; m++)
      sum += cross[m * columns + l] * c[m];
    c[l] = -sum / aux[l];
  }
}

/* Column k of Q R, the matrix that was factored, to within rounding. */
RWS_TAKES(qr, plan->rows * plan->columns) RWS_TAKES(out, plan->rows)
RWS_REQUIRES(k < plan->columns && plan->columns <= RWS_QR_MAX_COLUMNS && plan->columns < plan->rows)
static void product_column(const double* qr, const qr_plan* plan, size_t k, double* out)
{
  size_t rows = plan->rows, columns = plan->columns;
  const double* c = plan->product + k * columns;
  memset(out, 0, rows * sizeof(double));
  memcpy(out, qr + k * rows, (k + 1) * sizeof(double));

  for (size_t l = 0; l <= k; l++) {
    const double* v = qr + l * rows;
    out[l] += c[l] * plan->aux[l];
    for (size_t i = l + 1; i < columns; i++)
      out[i] += c[l] * v[i];
  }
  add_columns(out + columns, qr + columns, rows, rows - columns, k + 1, c);
}

/* nearbyint() as R runs: to the nearest whole number, and to the even one
   of two as near. The C library of Rtools takes a call and 35 ns for it,
   twice a row, which was half of what the trial took on Windows. */
static inline double nearest_whole(double x)
{
#if defined(__aarch64__) || defined(__SSE4_1__)
  /* one instruction, which the sum below takes longer than */
  return nearbyint(x);
#else
  /* doubles of this size and more have no bits below one */
  const double whole = 0x1p52;
  double size = fabs(x);
  if (!(size < whole))
    return x;
  return copysign((size + whole) - whole, x);
#endif
}

/* Round each of the last 'n' elements to a whole number of the largest
   power of ten, down to 10^-SNAP_DIGITS, that all of them are near one of.
   The 'before' elements ahead of them are rounded to it too, near or not:
   no reader goes by them, Q R can be far off there, where a row of little
   weight leaves little to tell its reflection by, and whole numbers of
   the same power pack with the rest. */
RWS_TAKES(x, before + n)
static bool snap(double* x, size_t before, size_t n)
{
  double largest = 0;
  for (size_t i = before; i < before + n; i++) {
    if (fabs(x[i]) > largest)
      largest = fabs(x[i]);
  }

  double power = 1;
  for (int digits = 0; digits <= SNAP_DIGITS; digits++, power *= 10) {
    double tolerance = SNAP_RELATIVE * largest * power;
    if (!(tolerance < SNAP_TOLERANCE))
      tolerance = SNAP_TOLERANCE;

    size_t i = before;
    for (; i < before + n; i++) {
      double scaled = x[i] * power;
      if (!(fabs(scaled - nearest_whole(scaled)) <= tolerance))
        break;
    }
    if (i < before + n)
      continue;

    /* adding zero makes a negative zero positive */
    for (i = 0; i < before + n; i++)
      x[i] = nearest_whole(x[i] * power) / power + 0.0;
    return true;
  }
  return false;
}

static double step_ulps(double x, int steps)
{
  double towards = steps > 0 ? INFINITY : -INFINITY;
  for (int i = steps < 0 ? -steps : steps; i > 0; i--)
    x = nextafter(x, towards);
  return x;
}

/*
 * In a weighted fit with an intercept, the first column of the model matrix
 * is the scale of each row, and its last step multiplied that by the
 * reciprocal. Up to three doubles can give the stored element: 'low' and
 * 'high' get the least and the greatest. Returns false if some row has
 * none, or a scale of zero.
 */
RWS_TAKES(stored, n) RWS_TAKES(low, n) RWS_TAKES(high, n)
static bool row_scales(const double* stored, size_t n, double reciprocal, double* low, double* high)
{
  for (size_t i = 0; i < n; i++) {
    double center = stored[i] / reciprocal;
    if (!(center != 0) || !isfinite(center))
      return false;

    bool found = false;
    for (int step = -3; step <= 3; step++) {
      double candidate = step_ulps(center, step);
      if (!same_double(candidate * reciprocal, stored[i]))
        continue;
      if (!found)
        low[i] = candidate;
      high[i] = candidate;
      found = true;
    }
    if (!found)
      return false;
  }
  return true;
}

/*
 * Least squares for the scalars of a column, over sampled rows of the
 * columns before it. One Householder factorization of the sample serves
 * every column, as the factorization of its first k columns is that of
 * the whole up to there. A column that the ones before it already span
 * gets no reflection, and a scalar of zero.
 */
typedef struct least_squares {
  size_t rows, columns;
  double* f RWS_HAS(rows * columns);    /* rows by columns: R above each column's row, its reflection from there down */
  double* tau RWS_HAS(columns);  /* per column, or 0 for none */
  size_t* at RWS_HAS(columns);   /* per column: the row its reflection starts at */
} least_squares;

static void factor(least_squares* s)
{
  size_t rows = s->rows;
  size_t rank = 0;
  for (size_t j = 0; j < s->columns; j++) {
    double* v = s->f + j * rows;
    double all = 0, rest = 0;
    for (size_t i = 0; i < rows; i++) {
      all += v[i] * v[i];
      if (i >= rank)
        rest += v[i] * v[i];
    }

    s->tau[j] = 0;
    s->at[j] = rank;
    if (rank >= rows || !(rest > 1e-20 * all) || !isfinite(rest))
      continue;

    double norm = sqrt(rest);
    double alpha = v[rank];
    double beta = alpha >= 0 ? -norm : norm;
    double divisor = alpha - beta;
    for (size_t i = rank + 1; i < rows; i++)
      v[i] /= divisor;
    v[rank] = beta;
    s->tau[j] = (beta - alpha) / beta;

    for (size_t c = j + 1; c < s->columns; c++) {
      double* other = s->f + c * rows;
      double dot = other[rank];
      for (size_t i = rank + 1; i < rows; i++)
        dot += v[i] * other[i];
      dot *= s->tau[j];
      other[rank] -= dot;
      for (size_t i = rank + 1; i < rows; i++)
        other[i] -= dot * v[i];
    }
    rank++;
  }
}

/* The t that brings the first k columns nearest to b, which is used up. */
RWS_TAKES(b, s->rows) RWS_TAKES(t, k) RWS_REQUIRES(k <= s->columns)
static void solve(const least_squares* s, size_t k, double* b, double* t)
{
  size_t rows = s->rows;
  for (size_t j = 0; j < k; j++) {
    if (s->tau[j] == 0)
      continue;

    const double* v = s->f + j * rows;
    size_t at = s->at[j];
    RWS_TRUSTED_BOUND(at < rows, "factor() left the tau at 0 of a column that has no row to start at");
    double dot = b[at];
    for (size_t i = at + 1; i < rows; i++)
      dot += v[i] * b[i];
    dot *= s->tau[j];
    b[at] -= dot;
    for (size_t i = at + 1; i < rows; i++)
      b[i] -= dot * v[i];
  }

  for (size_t j = k; j-- > 0;) {
    t[j] = 0;
    if (s->tau[j] == 0)
      continue;

    size_t at = s->at[j];
    RWS_TRUSTED_BOUND(at < rows, "factor() left the tau at 0 of a column that has no row to start at");
    double value = b[at];
    for (size_t c = j + 1; c < k; c++)
      value -= s->f[c * rows + at] * t[c];
    t[j] = value / s->f[j * rows + at];
    if (!isfinite(t[j]))
      t[j] = 0;
  }
}

/* Polynomial contrasts for each factor of the model. */
typedef struct qr_contrasts {
  bool computed[RWS_QR_FACTORS];
  double* values[RWS_QR_FACTORS];
  double* fitting; /* see rws_polynomial_contrasts() */
} qr_contrasts;

/* The diagonal elements that pinned_scalars() keeps from column to
   column, separately for each rounding of the steps. */
typedef struct qr_diagonals {
  double* kept[2];
  size_t count[2]; /* how many leading columns have their element */
} qr_diagonals;

/* The working space of a trial or a write: in the writer's scratch space,
   so not held across another trial. */
typedef struct qr_work {
  size_t rows RWS_AT_MOST(R_XLEN_T_MAX);
  size_t columns RWS_AT_MOST(RWS_QR_MAX_COLUMNS) RWS_AT_MOST(rows) RWS_WHERE(columns < rows);
  size_t below RWS_WHERE(below == rows - columns);
  const double* qr RWS_HAS(rows * columns);
  const double* lower RWS_HAS(rows * columns - columns);  /* the first row below the first p of column 0 */
  step_loops fused;
  step_loops separate;
  dot_fn fused_dot;

  rws_writer* w;
  rws_prediction matrix; /* what predicts the matrix as a vector */
  const rws_model* model; /* what its columns can be looked up in, or NULL */

  double* product RWS_HAS(rows);              /* a column of the model matrix */
  RWS_GHOST(size_t replay_room;)
  double* a RWS_HAS(replay_room);             /* replay below, or every row for pinned_scalars() in a trial */
  double* square RWS_HAS(columns * columns);  /* the first p rows, then the scalars */
  double* cross RWS_HAS(columns * columns);   /* in a trial: see product_multiples() */
  size_t n_products RWS_AT_MOST(columns); /* leading columns whose multiples the plan has */
  double* high RWS_HAS(below);         /* greatest scales; the plan holds the least until the votes are in */
  int16_t* votes RWS_HAS(below);       /* below: columns that the greatest suits better, less those the least does.
                           Until the trial counts them, the rows that take_sample() marks. */

  qr_contrasts contrasts;
  bool contrast;        /* whether the column at hand was taken for one */
  unsigned last_factor; /* see find_lookup() */
  qr_diagonals diagonal;

  /* what pinned_scalars() works with: per step of a column */
  double* top RWS_HAS(columns);          /* the first p rows of the column, as steps leave them */
  double* first RWS_HAS(columns);        /* the least scalar that leaves its row above the diagonal as stored */
  double* last RWS_HAS(columns);         /* the greatest */
  double* tried RWS_HAS(columns);        /* scalars */
  double* tried_first RWS_HAS(columns);  /* their runs */
  double* tried_last RWS_HAS(columns);

  /* sampled rows, whose scales are certain */
  size_t sample_room RWS_AT_MOST(SAMPLE_ROWS + RWS_QR_MAX_COLUMNS); /* rows to spread and room for one heavy row per column */
  size_t n_sample RWS_AT_MOST(sample_room);
  size_t* sample RWS_HAS(sample_room) RWS_ELEMENTS_BELOW(below);
  double* sampled RWS_HAS(sample_room * columns); /* n_sample by columns: the QR matrix at those rows */
  double* z RWS_HAS(sample_room);                 /* the column of the model matrix */
  double* b RWS_HAS(sample_room);
  double* trial RWS_HAS(sample_room);             /* a replayed column */
  double* best RWS_HAS(columns);                  /* scalars */
  double* delta RWS_HAS(columns);
  double* last_t RWS_HAS(columns);                /* the scalars of the round before */
  double* next_t RWS_HAS(columns);

  /* Space for the factorization of the sampled rows, shared by all columns. */
  double* f RWS_HAS(sample_room * columns);
  double* tau RWS_HAS(columns);
  size_t* at RWS_HAS(columns);
  bool factored;

  /* rows of the sample that scalars are settled on */
  size_t* settle RWS_HAS(2 * SETTLE_ROWS);       /* their places in the sample */
  double* settled RWS_HAS(2 * SETTLE_ROWS * columns);      /* 2 * SETTLE_ROWS by columns */
  double* state RWS_HAS(2 * SETTLE_ROWS);        /* 2 * SETTLE_ROWS: the column before a step */
  double* target RWS_HAS(2 * SETTLE_ROWS);       /* 2 * SETTLE_ROWS */
  double steps_left;    /* of SETTLE_WORK */
} qr_work;

/* No function that is given the working space changes its shape. */
#define KEEPS_SHAPE RWS_PRESERVES(work, rows) RWS_PRESERVES(work, columns) RWS_PRESERVES(work, below)

/* each column adds or takes at most one vote of a row */
typedef char votes_fit[RWS_QR_MAX_COLUMNS <= INT16_MAX ? 1 : -1];

RWS_RETURNS_AT_MOST(SAMPLE_ROWS)
static size_t sample_rows(size_t below, size_t columns)
{
  size_t limit = SAMPLE_VALUES / columns;
  if (limit > SAMPLE_ROWS)
    limit = SAMPLE_ROWS;
  return below < limit ? below : limit;
}

/* Measure with a NULL base, then lay out the same slices in that much
   scratch space. Neither pass may wrap the byte count. */
typedef struct qr_layout {
  size_t room;
  uint8_t* base RWS_HAS(room);
  size_t used;
} qr_layout;

RWS_RETURNS(bytes)
static void* scratch_slice(const qr_layout* layout, size_t used, size_t bytes)
{
  if (used > layout->room || bytes > layout->room - used)
    rws_error("rws: internal error: inconsistent QR workspace size");
  return layout->base + used;
}

RWS_RETURNS(count * size) RWS_RETURNS_NEW
static void* carve(qr_layout* layout, size_t count, size_t size)
{
  size_t used = layout->used;
  uint8_t* base = layout->base;
  if (count > (SIZE_MAX - used) / size)
    rws_error("rws: internal error: oversized QR workspace");
  size_t bytes = count * size;
  layout->used = used + bytes;
  return base == NULL ? NULL : scratch_slice(layout, used, bytes);
}

/* Lay the working space out at 'base' and return its size: doubles first,
   then what is narrower, so that each is aligned. A write needs only the
   first three; a trial searches as well. */
RWS_TAKES(base, room)
RWS_ENSURES(search == 0 || work->replay_room == work->rows)
RWS_PRESERVES(work, rows) RWS_PRESERVES(work, columns) RWS_PRESERVES(work, below)
static size_t work_layout(qr_work* work, uint8_t* base, size_t room, bool search)
{
  size_t columns = work->columns, below = work->below;
  size_t sample = work->sample_room;
  size_t settle = 2 * SETTLE_ROWS;
  qr_layout layout = { room, base, 0 };
  work->product = carve(&layout, work->rows, sizeof(double));
  size_t replay = search ? work->rows : below;
  RWS_GHOST(work->replay_room = replay;)
  work->a = carve(&layout, replay, sizeof(double));
  work->square = carve(&layout, columns * columns, sizeof(double));
  if (!search)
    return layout.used;

  work->cross = carve(&layout, columns * columns, sizeof(double));
  work->high = carve(&layout, below, sizeof(double));
  work->sampled = carve(&layout, sample * columns, sizeof(double));
  work->z = carve(&layout, sample, sizeof(double));
  work->b = carve(&layout, sample, sizeof(double));
  work->trial = carve(&layout, sample, sizeof(double));
  work->best = carve(&layout, columns, sizeof(double));
  work->delta = carve(&layout, columns, sizeof(double));
  work->last_t = carve(&layout, columns, sizeof(double));
  work->next_t = carve(&layout, columns, sizeof(double));
  work->diagonal.kept[0] = carve(&layout, columns, sizeof(double));
  work->diagonal.kept[1] = carve(&layout, columns, sizeof(double));
  work->top = carve(&layout, columns, sizeof(double));
  work->first = carve(&layout, columns, sizeof(double));
  work->last = carve(&layout, columns, sizeof(double));
  work->tried = carve(&layout, columns, sizeof(double));
  work->tried_first = carve(&layout, columns, sizeof(double));
  work->tried_last = carve(&layout, columns, sizeof(double));
  work->f = carve(&layout, sample * columns, sizeof(double));
  work->tau = carve(&layout, columns, sizeof(double));
  work->settled = carve(&layout, settle * columns, sizeof(double));
  work->state = carve(&layout, settle, sizeof(double));
  work->target = carve(&layout, settle, sizeof(double));
  size_t most = 0;
  for (unsigned j = 0; work->model != NULL && j < work->model->count; j++) {
    size_t levels = work->model->polynomial[j] ? work->model->levels[j] : 0;
    work->contrasts.values[j] = carve(&layout, levels * levels, sizeof(double));
    most = levels > most ? levels : most;
  }
  work->contrasts.fitting = carve(&layout, 2 * most * (most + 2), sizeof(double));
  work->sample = carve(&layout, work->sample_room, sizeof(size_t));
  work->at = carve(&layout, columns, sizeof(size_t));
  work->settle = carve(&layout, settle, sizeof(size_t));
  work->votes = carve(&layout, below, sizeof(int16_t));
  return layout.used;
}

/* The factors that a reader has when it reads the matrix that is being
   written, if they have as many rows and it is where that reader takes it
   to be from them: see enclosing_element(). It has none while the frame is
   still going out, as in one of its attributes. A matrix that is looked up
   can take the same few bytes however long it is. */
static const rws_model* model_factors(const rws_writer* w, size_t rows, size_t columns)
{
  const rws_model* model = w->model;
  const rws_filling* holder = w->filling;
  if (model == NULL || model->count == 0 || model->sending || w->handed_over || model->rows != rows)
    return NULL;
  if (!rws_can_expand(w, (uint64_t) rows * columns * sizeof(double)))
    return NULL;
  if (holder == NULL || holder->list != model->qr || holder->previous != model->filling)
    return NULL;
  return model;
}

RWS_TAKES(qr, rows * columns) RWS_REQUIRES(columns >= 1 && columns <= RWS_QR_MAX_COLUMNS && columns < rows)
RWS_REQUIRES(rows <= R_XLEN_T_MAX)
RWS_ENSURES(work->columns == columns && work->rows == rows && work->below == rows - columns)
RWS_ENSURES(search == 0 || work->replay_room == rows)
static void work_at(
  qr_work* work,
  rws_writer* w,
  const rws_prediction* matrix,
  const double* qr,
  size_t rows,
  size_t columns,
  bool search
) {
  size_t below = rows - columns;
  size_t sample = 0;
  if (search) {
    /* With few weights the sample can miss the rows that tell two
       scalars apart. The first column below the first p rows gives
       the scales of an intercept, up to a multiplier. Where it has
       many values, halve the budget for least squares. At 256 columns
       this still leaves the four rows per column take_sample() needs. */
    sample = sample_rows(below, columns);
    size_t half = SAMPLE_VALUES / 2 / columns;
    size_t n = below < RWS_MATRIX_MAX_ROWS ? below : RWS_MATRIX_MAX_ROWS;
    if (sample > half && !rws_few_rows((const uint8_t*) (qr + columns), n, n, sizeof(double)))
      sample = half;
  }

  memset(work, 0, sizeof(*work));
  work->rows = rows;
  work->columns = columns;
  work->below = below;
  work->sample_room = sample + columns;
  work->n_sample = sample;
  work->w = w;
  work->matrix = *matrix;
  work->model = model_factors(w, rows, columns);
  work->qr = qr;
  work->lower = qr + columns;
  exact_loops(true, &work->fused);
  exact_loops(false, &work->separate);
  work->fused_dot = fused_dots();
  size_t room = work_layout(work, NULL, 0, search);
  work_layout(work, rws_writer_scratch(w, room), room, search);
}

/* How many of 'count' rows a replay of steps 'from' to k-1 on 'state'
   gets wrong, giving up once that is more than 'limit'. */
RWS_TAKES(state, count) RWS_TAKES(stored, count) RWS_TAKES(t, k)
static size_t differing(
  const double* state,
  const double* stored,
  size_t count,
  const double* columns,
  size_t stride,
  size_t from,
  size_t k,
  const double* t,
  double reciprocal,
  step_loops loops,
  size_t limit
) {
  double block[STEP_ROWS];
  size_t wrong = 0;
  for (size_t first = 0; first < count && wrong <= limit; first += STEP_ROWS) {
    size_t rows = count - first < STEP_ROWS ? count - first : STEP_ROWS;
    memcpy(block, state + first, rows * sizeof(double));
    replay_steps(block, first, rows, columns, stride, from, k, t, loops);
    for (size_t i = 0; i < rows; i++)
      wrong += !same_double(block[i] * reciprocal, stored[first + i]);
  }
  return wrong;
}

/*
 * Move one scalar at a time by a few ulps for as long as fewer rows differ:
 * the rows of the sample that still do, and as many spread over the rest,
 * which keep a move from fixing some rows at the cost of others.
 */
RWS_TAKES(t, k) RWS_REQUIRES(k < work->columns)
KEEPS_SHAPE
static void settle(qr_work* work, size_t k, double reciprocal, step_loops loops, double* t)
{
  size_t n = work->n_sample;
  const double* stored = work->sampled + k * n;
  memcpy(work->trial, work->z, n * sizeof(double));
  replay_column(work->trial, n, work->sampled, n, k, t, reciprocal, loops);

  size_t wrong = 0;
  for (size_t i = 0; i < n; i++)
    wrong += !same_double(work->trial[i], stored[i]);
  size_t step = wrong > SETTLE_ROWS ? wrong / SETTLE_ROWS + 1 : 1;
  size_t spread = n > SETTLE_ROWS ? n / SETTLE_ROWS + 1 : 1;
  size_t count = 0, seen = 0;
  for (size_t i = 0; i < n; i++) {
    bool differs = !same_double(work->trial[i], stored[i]);
    if (differs ? seen++ % step == 0 : i % spread == 0)
      work->settle[count++] = i;
  }

  for (size_t j = 0; j < count; j++) {
    size_t row = work->settle[j];
    for (size_t l = 0; l <= k; l++)
      work->settled[l * count + j] = work->sampled[l * n + row];
    work->target[j] = stored[row];
  }

  wrong = SIZE_MAX;
  for (int round = 0; round < SETTLE_ROUNDS && wrong > 0; round++) {
    /* a round of which only a part can be paid for seldom mends a row */
    if ((double) SETTLE_ULPS * (double) count * (double) k * (double) (k + 1) > work->steps_left)
      return;

    size_t before = wrong;
    for (size_t j = 0; j < count; j++)
      work->state[j] = work->z[work->settle[j]];
    if (round == 0)
      wrong = before = differing(work->state, work->target, count, work->settled, count, 0, k, t,
                                 reciprocal, loops, SIZE_MAX);

    for (size_t l = 0; l < k && wrong > 0; l++) {
      double steps = 2.0 * SETTLE_ULPS * (double) count * (double) (k - l);
      rws_writer_poll(work->w);
      work->steps_left -= steps;
      if (work->w->stats != NULL)
        work->w->stats->values[RWS_STAT_qr_steps] += steps;

      double kept = t[l];
      double best = kept;
      for (int ulps = -SETTLE_ULPS; ulps <= SETTLE_ULPS; ulps++) {
        if (ulps == 0)
          continue;

        t[l] = step_ulps(kept, ulps);
        size_t now = differing(work->state, work->target, count, work->settled, count, l, k, t,
                               reciprocal, loops, wrong - 1);
        if (now < wrong) {
          wrong = now;
          best = t[l];
        }
        if (wrong == 0)
          break;
      }
      t[l] = best;
      loops.one(work->state, work->settled + l * count, t[l], count);
    }
    if (wrong == before)
      break;
  }
}

/* Doubles in their order, as integers: both zeros are 0. */
static int64_t ordinal(double x)
{
  int64_t bits;
  memcpy(&bits, &x, 8);
  return bits < 0 ? INT64_MIN - bits : bits;
}

static double from_ordinal(int64_t key)
{
  int64_t bits = key < 0 ? INT64_MIN - key : key;
  double x;
  memcpy(&x, &bits, 8);
  return x;
}

/* What a step leaves on its own row: 'a' was there before it, and 'kept'
   is the element that its reflection keeps on its diagonal. */
static double row_step(double a, double kept, double t, step_loops loops)
{
  loops.one(&a, &kept, t, 1);
  return a;
}

/* How far a run of scalars is followed from where it was found. */
#define RUN_REACH ((int64_t) 1 << 40)

/* The ordinal of the last scalar from 'good', whose step leaves 'stored',
   towards 'bad', whose step does not. */
static int64_t run_edge(int64_t good, int64_t bad, double a, double kept, double stored, step_loops loops)
{
  for (;;) {
    uint64_t apart = good < bad ? (uint64_t) bad - (uint64_t) good : (uint64_t) good - (uint64_t) bad;
    if (apart <= 1)
      return good;

    int64_t half = (int64_t) (apart / 2);
    int64_t middle = good < bad ? good + half : good - half;
    if (same_double(row_step(a, kept, from_ordinal(middle), loops), stored))
      good = middle;
    else
      bad = middle;
  }
}

/* The ordinal of the last scalar on from the one at 'key', in direction
   'dir', whose step leaves 'stored' as that one's does, up to RUN_REACH
   places on. */
static int64_t run_end(int64_t key, int dir, double a, double kept, double stored, step_loops loops)
{
  int64_t good = key;
  for (int64_t gap = 1; gap <= RUN_REACH; gap *= 2) {
    int64_t next = key + dir * gap;
    if (!same_double(row_step(a, kept, from_ordinal(next), loops), stored))
      return run_edge(good, next, a, kept, stored, loops);
    good = next;
  }
  return good;
}

/*
 * The scalar of a step, by what the step left on its own row: from 'a',
 * with 'kept', it left 'stored'. A greater scalar leaves no less, since
 * 'kept' is at least 1, so those that leave 'stored' are a run of doubles
 * about (stored - a) / kept. A step that adds little to its row leaves a
 * long run, which can reach across zero. Sets *t to the one nearest
 * 'want', and *first and *last to the run: up to RUN_REACH places either
 * side of 'want' if it is one, and if not, up to the end nearest it and
 * RUN_REACH places the other way. Returns false if there are none.
 */
static bool pin_scalar(
  double a,
  double kept,
  double stored,
  step_loops loops,
  double want,
  double* t,
  double* first,
  double* last
) {
  if (!isfinite(stored))
    return false;

  /* 'want' itself where it is one, the sign of a zero included */
  if (same_double(row_step(a, kept, want, loops), stored)) {
    int64_t key = ordinal(want);
    *first = from_ordinal(run_end(key, -1, a, kept, stored, loops));
    *last = from_ordinal(run_end(key, 1, a, kept, stored, loops));
    *t = want;
    return true;
  }

  double center = (stored - a) / kept;
  if (!isfinite(center))
    return false;

  int64_t key = ordinal(center);
  double left = row_step(a, kept, center, loops);
  int dir = 0;
  for (int moves = 0; moves < 64 && left == left && !same_double(left, stored); moves++) {
    int next = left < stored ? 1 : -1;
    /* two neighbours leave 'stored' between them */
    if (next == -dir)
      return false;
    dir = next;
    key += dir;
    left = row_step(a, kept, from_ordinal(key), loops);
  }
  if (!same_double(left, stored))
    return false;

  if (want != want) {
    *first = from_ordinal(run_end(key, -1, a, kept, stored, loops));
    *last = from_ordinal(run_end(key, 1, a, kept, stored, loops));
    *t = *first;
    return true;
  }

  int64_t wanted = ordinal(want);
  int64_t near = run_edge(key, wanted, a, kept, stored, loops);
  int64_t far = run_end(key, wanted > key ? -1 : 1, a, kept, stored, loops);
  *t = from_ordinal(near);
  *first = from_ordinal(near < far ? near : far);
  *last = from_ordinal(near < far ? far : near);
  return true;
}

/*
 * Pin the scalars of column k's steps on its first p rows, from the model
 * matrix in 'product': each takes the double nearest to what 't' has
 * among those its row above the diagonal allows, which are set in 'first'
 * and 'last', and step 'moved' takes the one nearest to 'value'. Leaves
 * the rows in 'top'. Returns false if a step leaves nothing that is
 * stored.
 */
RWS_TAKES(t, k) RWS_TAKES(first, k) RWS_TAKES(last, k)
RWS_REQUIRES(k < work->columns)
KEEPS_SHAPE
static bool pin_steps(qr_work* work, size_t k, bool fused, double* t, double* first, double* last,
                      size_t moved, double value)
{
  size_t rows = work->rows, p = work->columns;
  const double* kept = work->diagonal.kept[fused];
  step_loops loops = fused ? work->fused : work->separate;
  double* top = work->top;
  memcpy(top, work->product, p * sizeof(double));

  for (size_t l = 0; l < k; l++) {
    double want = l == moved ? value : t[l];
    if (!pin_scalar(top[l], kept[l], work->qr[k * rows + l], loops, want, &t[l], &first[l], &last[l]))
      return false;
    loops.one(top + l, &kept[l], t[l], 1);
    loops.one(top + l + 1, work->qr + l * rows + l + 1, t[l], p - l - 1);
  }
  return true;
}

/* How many rows below the first p the scalars 't' of column k get wrong,
   of every one, from the column of the model matrix in 'product'. */
RWS_TAKES(t, k) RWS_REQUIRES(k < work->columns && k < plan->columns)
static size_t replay_misses(const qr_work* work, const qr_plan* plan, size_t k, step_loops loops, const double* t)
{
  RWS_BOUND(RWS_ROOM(work->qr + k * work->rows) >= work->rows * 8);
  return differing(work->product + work->columns, work->lower + k * work->rows, work->below, work->lower,
                   work->rows, 0, k, t, plan->reciprocal[k], loops, SIZE_MAX);
}

/*
 * Try, for each step whose run has more than one scalar, the PIN_TRIES
 * doubles nearest on either side of the one that it has, with the steps
 * after it pinned again, and keep whatever gets fewer sampled rows wrong
 * than 'wrong' does. Returns how many the scalars that are kept get wrong.
 */
RWS_TAKES(t, k) RWS_REQUIRES(k < work->columns)
KEEPS_SHAPE
static size_t try_pins(qr_work* work, size_t k, bool fused, double reciprocal, double* t, size_t wrong)
{
  size_t n = work->n_sample;
  const double* stored = work->sampled + k * n;
  step_loops loops = fused ? work->fused : work->separate;
  double steps = (double) k * (double) n;

  for (int round = 0; round < PIN_ROUNDS && wrong > 0; round++) {
    size_t before = wrong;
    for (size_t m = 0; m < k && wrong > 0; m++) {
      double from = t[m];
      for (int distance = 1; distance <= PIN_TRIES && wrong > 0; distance++) {
        for (int side = -1; side <= 1 && wrong > 0; side += 2) {
          double value = from_ordinal(ordinal(from) + side * distance);
          if (value < work->first[m] || value > work->last[m])
            continue;
          if (steps > work->steps_left)
            return wrong;

          rws_writer_poll(work->w);
          work->steps_left -= steps;
          if (work->w->stats != NULL)
            work->w->stats->values[RWS_STAT_qr_steps] += steps;

          memcpy(work->tried, t, k * sizeof(double));
          if (!pin_steps(work, k, fused, work->tried, work->tried_first, work->tried_last, m, value))
            continue;
          size_t now = differing(work->z, stored, n, work->sampled, n, 0, k, work->tried, reciprocal, loops,
                                 wrong - 1);
          if (now < wrong) {
            wrong = now;
            memcpy(t, work->tried, k * sizeof(double));
            memcpy(work->first, work->tried_first, k * sizeof(double));
            memcpy(work->last, work->tried_last, k * sizeof(double));
          }
        }
      }
    }
    if (wrong == before)
      break;
  }
  return wrong;
}

/*
 * The scalars of column k's steps, pinned by what each step left above the
 * diagonal, from the column of the model matrix in 'product', every row of
 * it. Step l of a column is
 *
 *   t[l] = -dot(v, a) / v[l]
 *   a = a + t[l] * v
 *
 * over rows l and on, where 'a' is the column as the steps before it left
 * it and 'v' is reflection l: column l of the QR matrix below its
 * diagonal, and on its diagonal the element that dqrdc2 kept elsewhere.
 * What the step leaves on row l is stored, and it allows the scalar a
 * double or a few, whatever order a BLAS summed the dot product in. That
 * needs the first p rows of the model matrix, which scales leave unknown,
 * and the element that each reflection before it keeps, which a column
 * gives once its own steps are pinned, whether it is replayed or not.
 *
 * Where a row allows more than one double, the dot product chooses. R's
 * own BLAS sums it in order and rounds it as it rounds a step, as this
 * does, which gives the scalars to the bit: least squares has the least to
 * go by in a fit that starts with the indicators of one factor, where the
 * rows below the first p of such a column fall into as few patterns as it
 * has scalars. A BLAS that sums in another order can have taken another of
 * the doubles, and try_pins() lets the sampled rows choose.
 *
 * Most rows allow only one, and a sum in order is the slowest part of a
 * step, so it waits for a row that needs it. Until then the steps are run
 * on the first p rows alone, which is all that pinning reads, and the rows
 * below them catch up a block at a time.
 *
 * Returns how many sampled rows the scalars get wrong, or SIZE_MAX if
 * they cannot be pinned, and sets 'misses' to how many of every row below
 * the first p they do. Those rows can be wrong where a BLAS rounds some
 * rows in neither way, or where a first row of the model matrix is a
 * decimal of more places than snap() found below them. The sample can then
 * miss them all. With 'misses' NULL, accept only an exact replay on the
 * first try, leaving the search and the kept elements alone on failure.
 */
RWS_TAKES(t, k) RWS_REQUIRES(k < work->columns && k < plan->columns)
RWS_REQUIRES(work->replay_room == work->rows)
KEEPS_SHAPE
static size_t pinned_scalars(
  qr_work* work,
  const qr_plan* plan,
  size_t k,
  bool fused,
  double* t,
  size_t* misses
) {
  if (work->diagonal.count[fused] < k)
    return SIZE_MAX;

  size_t rows = work->rows, p = work->columns;
  double* a = work->a;
  const double* kept = work->diagonal.kept[fused];
  step_loops loops = fused ? work->fused : work->separate;
  dot_fn dot = fused ? work->fused_dot : dot_separate;
  memcpy(a, work->product, rows * sizeof(double));

  bool chosen = true;
  size_t caught_up = 0; /* steps that the rows below the first p have had */
  for (size_t l = 0; l < k; l++) {
    const double* v = work->qr + l * rows;
    double left = work->qr[k * rows + l];
    bool one = pin_scalar(a[l], kept[l], left, loops, NAN, &t[l], &work->first[l], &work->last[l]) &&
      work->first[l] == work->last[l];

    /* the sum also says which zero a scalar of zero is */
    if (!one || t[l] == 0) {
      replay_rows(a + p, work->below, work->lower, rows, caught_up, l, t, loops);
      caught_up = l;
      double sum = dot(&kept[l], a + l, 1, 0);
      sum = dot(v + l + 1, a + l + 1, rows - l - 1, sum);
      if (!pin_scalar(a[l], kept[l], left, loops, -sum / kept[l], &t[l], &work->first[l], &work->last[l]))
        return SIZE_MAX;
      chosen &= work->first[l] == work->last[l];
    }

    /* daxpy returns at once for a scalar of zero and a replay does not, so
       a zero whose sign the two leave apart fails the checks */
    loops.one(a + l, &kept[l], t[l], 1);
    loops.one(a + l + 1, v + l + 1, t[l], p - l - 1);
  }
  replay_rows(a + p, work->below, work->lower, rows, caught_up, k, t, loops);

  double reciprocal = plan->reciprocal[k];
  double diagonal = a[k];
  RWS_BOUND(RWS_ROOM(work->qr + k * rows) >= rows * 8);
  const double* stored = work->lower + k * rows;
  size_t missed = 0;
  for (size_t i = 0; i < work->below; i++)
    missed += !same_double(a[work->columns + i] * reciprocal, stored[i]);

  size_t n = work->n_sample;
  size_t wrong = 0;
  if (missed > 0) {
    if (misses == NULL)
      return SIZE_MAX;
    wrong = differing(work->z, work->sampled + k * n, n, work->sampled, n, 0, k, t, reciprocal, loops,
                      SIZE_MAX);
    if (!chosen && wrong > 0) {
      wrong = try_pins(work, k, fused, reciprocal, t, wrong);
      /* what the scalars that were kept leave on row k */
      if (!pin_steps(work, k, fused, t, work->first, work->last, SIZE_MAX, 0))
        return SIZE_MAX;
      diagonal = work->top[k];
      missed = replay_misses(work, plan, k, loops, t);
    }
  }

  if (misses != NULL)
    *misses = missed;
  double element = kept_element(diagonal, reciprocal);
  if (work->diagonal.count[fused] == k) {
    work->diagonal.kept[fused][k] = element;
    work->diagonal.count[fused] = k + 1;
  }
  /* column 0 has no steps to round either way */
  if (k == 0 && work->diagonal.count[!fused] == 0) {
    work->diagonal.kept[!fused][0] = element;
    work->diagonal.count[!fused] = 1;
  }
  return wrong;
}

/* What a column takes written as it is, if that is less than 'replayed'. */
static size_t least_column(rws_writer* w, const double* column, size_t below, size_t replayed)
{
  size_t raw = rws_payload_cost(w, (const uint8_t*) column, below * 8, 8, replayed);
  return raw < replayed ? raw : replayed;
}

/*
 * The scalars of column k's steps, from 'z', the column of the model
 * matrix at the sampled rows: least squares over those rows, again on what
 * each round leaves, and then single ulps. Returns how many sampled rows
 * the scalars get wrong.
 */
RWS_TAKES(t, k) RWS_REQUIRES(k < work->columns)
KEEPS_SHAPE
static size_t find_scalars(qr_work* work, size_t k, double reciprocal, step_loops loops, double* t)
{
  size_t n = work->n_sample;
  const double* stored = work->sampled + k * n;

  /* The factorization is the costly part of a trial, and one serves every
     column, so it waits for the first column with steps to find: a
     matrix that only looks like a QR matrix has none. */
  least_squares squares = { n, work->columns - 1, work->f, work->tau, work->at };
  if (!work->factored && k > 0) {
    memcpy(squares.f, work->sampled, n * squares.columns * sizeof(double));
    factor(&squares);
    work->factored = true;
  }

  for (size_t i = 0; i < n; i++)
    work->b[i] = stored[i] / reciprocal - work->z[i];
  solve(&squares, k, work->b, t);

  size_t fewest = SIZE_MAX;
  for (int round = 0; round < SOLVE_ROUNDS; round++) {
    memcpy(work->trial, work->z, n * sizeof(double));
    replay_column(work->trial, n, work->sampled, n, k, t, reciprocal, loops);
    size_t wrong = 0;
    for (size_t i = 0; i < n; i++) {
      double left = (work->trial[i] - stored[i]) / reciprocal;
      wrong += !same_double(work->trial[i], stored[i]);
      work->b[i] = isfinite(left) ? left : 0;
    }
    if (wrong < fewest) {
      fewest = wrong;
      memcpy(work->best, t, k * sizeof(double));
    }
    if (wrong == 0 || k == 0)
      break;

    solve(&squares, k, work->b, work->delta);
    for (size_t l = 0; l < k; l++)
      work->next_t[l] = t[l] - work->delta[l];

    /* A round depends on nothing but its scalars, so once they are those
       of this round or the one before, every later round repeats one that
       has been counted. */
    size_t size = k * sizeof(double);
    if (memcmp(work->next_t, t, size) == 0 || (round > 0 && memcmp(work->next_t, work->last_t, size) == 0))
      break;
    memcpy(work->last_t, t, size);
    memcpy(t, work->next_t, size);
  }
  memcpy(t, work->best, k * sizeof(double));
  if (fewest == 0 || k == 0)
    return fewest;

  /* Most of the rows are wrong for a contrast that was computed elsewhere,
     whose last bits are others. No scalars make up for that, and looking
     for them takes longer than all of the above. */
  if (work->contrast && fewest > n / 2)
    return fewest;

  double saved = (double) (2 + sizeof(double)) * (double) fewest * (double) work->below / (double) n;
  if (fewest > n / CORRECTION_SHARE) {
    /* measured no further than there are steps to take for it */
    double goes = 2.0 * SETTLE_GOES * SETTLE_ROUNDS * SETTLE_ULPS * SETTLE_ROWS * (double) k * (double) (k + 1);
    size_t most = (size_t) (fmin(goes, work->steps_left) / SETTLE_RATE) + 1;
    saved = (double) least_column(work->w, work->lower + k * work->rows, work->below, most);
  }
  double before = work->steps_left;
  double given = fmin(before, SETTLE_RATE * saved);
  work->steps_left = given;

  /* Rows that differ are more of a go's rows than of the sample, so a go
     can leave more of the sample wrong than it found and the next one
     still get there: more wrong is no reason to stop. A go that moved
     nothing is, as the next would have the same rows. */
  for (int go = 0; go < SETTLE_GOES; go++) {
    memcpy(work->last_t, t, k * sizeof(double));
    settle(work, k, reciprocal, loops, t);
    if (memcmp(t, work->last_t, k * sizeof(double)) == 0)
      break;

    size_t wrong = differing(work->z, stored, n, work->sampled, n, 0, k, t, reciprocal, loops, SIZE_MAX);
    if (wrong < fewest) {
      fewest = wrong;
      memcpy(work->best, t, k * sizeof(double));
    }
    if (wrong <= n / CORRECTION_SHARE || n <= SETTLE_ROWS)
      break;
  }
  memcpy(t, work->best, k * sizeof(double));
  work->steps_left = before - (given - work->steps_left);
  return fewest;
}

/*
 * The scalars of column k's steps for one way of rounding, and how many
 * sampled rows they get wrong: pinned where they replay every row, and
 * otherwise those of pinning and of the search that get fewer of every
 * row wrong. Sets 'misses' to how many rows below the first p they get
 * wrong, or to SIZE_MAX where only the sample was counted.
 */
RWS_TAKES(t, k) RWS_REQUIRES(k < work->columns && k < plan->columns)
RWS_REQUIRES(work->replay_room == work->rows)
KEEPS_SHAPE
static size_t column_scalars(qr_work* work, const qr_plan* plan, size_t k, bool fused, double* t, size_t* misses)
{
  size_t pinned = SIZE_MAX;
  *misses = SIZE_MAX;
  if (!plan->scaled)
    pinned = pinned_scalars(work, plan, k, fused, t, misses);
  if (*misses == 0)
    return pinned;

  step_loops loops = fused ? work->fused : work->separate;
  size_t pinned_misses = *misses;
  if (pinned != SIZE_MAX)
    memcpy(work->tried, t, k * sizeof(double));
  size_t found = find_scalars(work, k, plan->reciprocal[k], loops, t);
  if (pinned == SIZE_MAX)
    return found;

  /* the sample can miss what tells the two apart */
  *misses = replay_misses(work, plan, k, loops, t);
  if (pinned_misses <= *misses) {
    memcpy(t, work->tried, k * sizeof(double));
    *misses = pinned_misses;
    return pinned;
  }
  return found;
}

/* Column k of Q R in 'product'. A write has the multiples of each column it
   replays from the trial. */
RWS_REQUIRES(k < work->columns && work->columns == plan->columns && work->rows == plan->rows)
KEEPS_SHAPE
static void plan_product(qr_work* work, const qr_plan* plan, size_t k)
{
  if (work->cross != NULL) {
    if (work->w->stats != NULL)
      work->w->stats->values[RWS_STAT_qr_products]++;
    for (; work->n_products <= k; work->n_products++) {
      /* Catch up on any indicators that needed no product. */
      if (work->n_products < k)
        rws_writer_poll(work->w);
      product_multiples(work->qr, work->rows, work->columns, plan->aux, work->n_products, work->cross,
                        plan->product + work->n_products * work->columns);
    }
  }
  product_column(work->qr, plan, k, work->product);
}

/*
 * Column k of the model matrix in 'product', every row of it, from that
 * column of Q R: as it is, or with each row divided by its scale. Returns
 * whether it is known to the bit: where its rows below the first p are
 * near enough to decimals to be taken for them, or the whole is near
 * enough to a vector that the stream holds, which it is then taken to be.
 */
RWS_REQUIRES(k < work->columns && work->columns == plan->columns && work->rows == plan->rows)
RWS_TAKES(scale, work->below)
KEEPS_SHAPE
static bool model_column(qr_work* work, const qr_plan* plan, size_t k, const double* scale)
{
  size_t p = work->columns;
  double* x = work->product;
  plan_product(work, plan, k);
  if (scale != NULL) {
    for (size_t i = 0; i < p; i++)
      x[i] /= plan->scale[i];
    for (size_t i = 0; i < work->below; i++)
      x[p + i] /= scale[i];
  }
  return snap(x, p, work->below) || rws_derived_near(&work->w->histories, work->rows, p, x, x);
}

RWS_REQUIRES(j < RWS_QR_FACTORS) RWS_RETURNS(work->rows + RWS_POLY_LEVELS)
static const uint8_t* factor_codes(const qr_work* work, unsigned j)
{
  return work->w->model_codes + work->model->codes + j * rws_factor_size(work->rows);
}

/*
 * Guess an indicator without forming Q R. Step l leaves R[l,k] on row l,
 * where its reflection is near 1 in a tall matrix. Taking the row before
 * the step to be zero gives R[l,k] for the scalar. So below the first p
 * rows, minus the sum of the reflections times R[l,k], diagonal included,
 * often tells zeros from ones. Only an exact replay can confirm the guess.
 */
RWS_TAKES(t, k) RWS_REQUIRES(work->replay_room == work->rows)
RWS_REQUIRES(k < work->columns && work->columns == plan->columns && work->rows == plan->rows)
KEEPS_SHAPE
static bool try_indicator(qr_work* work, qr_plan* plan, size_t k, double* t)
{
  size_t n = work->n_sample;
  if (work->model == NULL || plan->scaled || work->diagonal.count[plan->fused] < k || work->below < 2 * n)
    return false;

  /* Leave a gap between zeros and ones. The signs here are reversed. */
  double* x = work->z;
  memset(x, 0, n * sizeof(double));
  add_columns(x, work->sampled, n, n, k + 1, work->qr + k * work->rows);
  size_t one = n, zeros = 0;
  for (size_t i = 0; i < n; i++) {
    if (fabs(x[i] + 1) < 0.25)
      one = i;
    else if (fabs(x[i]) < 0.25)
      zeros++;
    else
      return false;
  }
  if (one == n || !zeros)
    return false;

  /* One factor, one level for the ones, and no level left unseen. */
  unsigned count = work->model->count, found = count;
  for (unsigned j = 0; j < count; j++) {
    const uint8_t* codes = factor_codes(work, j) + work->columns;
    uint8_t level = codes[work->sample[one]];
    bool seen[RWS_QR_LEVELS] = { false };
    size_t left = work->model->levels[j], i = 0;
    for (; i < n; i++) {
      uint8_t code = codes[work->sample[i]];
      if ((code == level) != (x[i] < -0.5))
        break;
      left -= !seen[code];
      seen[code] = true;
    }
    if (i < n || left > 0)
      continue;
    if (found != count)
      return false;
    found = j;
  }
  if (found == count)
    return false;

  const uint8_t* codes = factor_codes(work, found);
  double* values = plan->values + k * RWS_QR_LEVELS;
  memset(values, 0, work->model->levels[found] * sizeof(double));
  values[codes[work->columns + work->sample[one]]] = 1;
  look_up(work->product, codes, work->rows, values RWS_GHOST(, RWS_QR_LEVELS));
  if (pinned_scalars(work, plan, k, plan->fused, t, NULL) != 0)
    return false;

  plan->source[k] = (uint8_t) found;
  work->last_factor = found;
  return true;
}

/* Whether each code of factor 'j' has one value in 'x', the first p rows
   aside, and those values. One that only the first p rows have takes the
   first of theirs. */
RWS_TAKES(x, work->rows) RWS_TAKES(values, RWS_QR_LEVELS) RWS_REQUIRES(j < RWS_QR_FACTORS)
static bool is_lookup(const qr_work* work, unsigned j, const double* x, double* values)
{
  const uint8_t* codes = factor_codes(work, j);
  size_t p = work->columns, rows = work->rows, left = work->model->levels[j];
  bool seen[RWS_QR_LEVELS] = { false };
  size_t i = p;
  for (; i < rows && left > 0; i++) {
    if (!seen[codes[i]]) {
      seen[codes[i]] = true;
      values[codes[i]] = x[i];
      left--;
    } else if (!same_double(values[codes[i]], x[i])) {
      return false;
    }
  }

  while (i < rows) {
    size_t end = rows - i < 256 ? rows : i + 256;
    bool differs = false;
    for (; i < end; i++)
      differs |= !same_double(values[codes[i]], x[i]);
    if (differs)
      return false;
  }

  for (i = 0; i < p && left > 0; i++) {
    if (!seen[codes[i]]) {
      seen[codes[i]] = true;
      values[codes[i]] = x[i];
      left--;
    }
  }
  return true;
}

/* Column k of the model matrix is in 'product': look for a factor that it
   is a function of, and return what that makes the column. The first p
   rows then take the values of the others, which is what they were: see
   snap(). The columns of a factor follow one another, so the last one that
   had a column is tried first. */
RWS_REQUIRES(k < work->columns && work->columns == plan->columns && work->rows == plan->rows)
KEEPS_SHAPE
static uint8_t find_lookup(qr_work* work, qr_plan* plan, size_t k)
{
  unsigned count = work->model == NULL ? 0 : work->model->count;
  double* values = plan->values + k * RWS_QR_LEVELS;
  for (unsigned i = 0; i < count; i++) {
    unsigned j = (work->last_factor + i) % count;
    if (!is_lookup(work, j, work->product, values))
      continue;

    look_up(work->product, factor_codes(work, j), work->columns, values RWS_GHOST(, RWS_QR_LEVELS));
    plan->source[k] = (uint8_t) j;
    work->last_factor = j;
    return RWS_QR_LOOKED_UP;
  }
  return RWS_QR_REPLAYED;
}

/* What R's sum() gives for the squares of 'n' doubles. It adds in a long
   double, which on x86-64 has 11 bits more than a double, unless a compiler
   makes them the same: twice the bits then stand in for them. */
RWS_TAKES(x, n)
static double sum_of_squares(const double* x, size_t n)
{
#if LDBL_MANT_DIG == DBL_MANT_DIG && defined(_M_X64)
  double sum = 0, lost = 0;
  for (size_t i = 0; i < n; i++) {
    double square = x[i] * x[i], next = sum + square, added = next - sum;
    lost += (sum - (next - added)) + (square - added);
    sum = next;
  }
  return sum + lost;
#else
  long double sum = 0;
  for (size_t i = 0; i < n; i++) {
    /* R squares first, and rounds that */
    volatile double square = x[i] * x[i];
    sum += square;
  }
  return (double) sum;
#endif
}

/*
 * The contrasts that R's contr.poly() gives a factor of 'n' levels, bit for
 * bit: element i + j * n of 'out' is that of level i + 1 and degree j. It
 * takes the powers of the centered scores, 1 to n, for the columns of a
 * matrix, and makes them orthogonal and of length 1 with qr() and qr.qy().
 * Those call the same two routines of R's, and those its BLAS, so the last
 * bits are the session's own. 'space' is 2 n (n + 2) doubles.
 */
void rws_polynomial_contrasts(size_t n, double* out, double* space)
{
  int size = (int) n, rank = 0, pivot[RWS_POLY_LEVELS];
  double tolerance = 1e-7;
  double* qr = space;
  double* diagonal = qr + n * n;
  double* aux = diagonal + n * n;
  double* unused = aux + n;

  double middle = (double) (n + 1) / 2;
  for (size_t j = 0; j < n; j++) {
    pivot[j] = (int) j + 1;
    for (size_t i = 0; i < n; i++) {
      double score = (double) (i + 1) - middle;
      qr[i + j * n] = j == 2 ? score * score : R_pow(score, (double) j);
    }
  }
  dqrdc2_(qr, &size, &size, &size, &tolerance, &rank, aux, pivot, unused);

  for (size_t j = 0; j < n; j++) {
    for (size_t i = 0; i < n; i++)
      diagonal[i + j * n] = i == j ? qr[i + j * n] : 0;
  }
  dqrqy_(qr, &size, &rank, aux, diagonal, &size, out);

  for (size_t j = 0; j < n; j++) {
    double length = sqrt(sum_of_squares(out + j * n, n));
    for (size_t i = 0; i < n; i++)
      out[i + j * n] /= length;
  }
}

/*
 * What Q R gives for column k of the model matrix is in 'product', and
 * model_column() does not know the column: look for a factor of which it is
 * near a polynomial contrast, as R has by default for ordered factors. The
 * column is then taken to be that contrast, and is looked up. One that was
 * computed elsewhere can differ in its last bits, which the replay shows.
 */
RWS_REQUIRES(k < work->columns && work->columns == plan->columns && work->rows == plan->rows)
KEEPS_SHAPE
static bool find_polynomial(qr_work* work, qr_plan* plan, size_t k)
{
  unsigned count = work->model == NULL ? 0 : work->model->count;
  double* values = plan->values + k * RWS_QR_LEVELS;
  for (unsigned i = 0; i < count; i++) {
    unsigned j = (work->last_factor + i) % count;
    if (!work->model->polynomial[j])
      continue;

    size_t levels = work->model->levels[j];
    if (!work->contrasts.computed[j]) {
      rws_polynomial_contrasts(levels, work->contrasts.values[j], work->contrasts.fitting);
      work->contrasts.computed[j] = true;
    }

    const uint8_t* codes = factor_codes(work, j);
    const uint8_t* integers = codes + work->rows;
    for (size_t degree = 1; degree < levels; degree++) {
      for (size_t code = 0; code < levels; code++)
        values[code] = work->contrasts.values[j][integers[code] - 1 + degree * levels];

      /* they are of length 1 */
      size_t row = work->columns;
      while (row < work->rows && fabs(work->product[row] - values[codes[row]]) <= SNAP_RELATIVE)
        row++;
      if (row < work->rows)
        continue;

      look_up(work->product, codes, work->rows, values RWS_GHOST(, RWS_QR_LEVELS));
      plan->source[k] = (uint8_t) j;
      work->last_factor = j;
      return true;
    }
  }
  return false;
}

/* Column k of the model matrix in 'product', as model_column() has it or
   find_polynomial(), and what that makes the column: RWS_QR_RAW if neither
   knows it. */
RWS_REQUIRES(k < work->columns && work->columns == plan->columns && work->rows == plan->rows)
RWS_TAKES(scale, work->below)
KEEPS_SHAPE
static uint8_t known_column(qr_work* work, qr_plan* plan, size_t k, const double* scale)
{
  work->contrast = false;
  if (model_column(work, plan, k, scale))
    return find_lookup(work, plan, k);

  work->contrast = find_polynomial(work, plan, k);
  return work->contrast ? RWS_QR_LOOKED_UP : RWS_QR_RAW;
}

/* model_column() of a column that the trial replayed, as it left it. */
RWS_REQUIRES(k < work->columns && work->columns == plan->columns && work->rows == plan->rows)
RWS_TAKES(scale, work->below) RWS_TAKES(values, RWS_QR_LEVELS)
KEEPS_SHAPE
static void planned_column(qr_work* work, const qr_plan* plan, size_t k, const double* scale, const double* values)
{
  if (plan->kinds[k] == RWS_QR_LOOKED_UP)
    look_up(work->product, factor_codes(work, plan->source[k]), work->rows, values RWS_GHOST(, RWS_QR_LEVELS));
  /* As the trial found it, from the same bytes and with the same
     arithmetic: no R code runs before the literal ends, which is the
     only thing that could change either. */
  else if (!model_column(work, plan, k, scale))
    rws_error("rws: internal error: a QR matrix changed while it was written");
}

/* A column of the model matrix is written as a vector of its length is:
   whatever predicts the blocks of one predicts its blocks. */
static void predict_column(qr_work* work)
{
  rws_prediction* p = &work->w->prediction;
  memset(p, 0, sizeof(*p));
  p->key_rows = work->matrix.key_rows ? work->rows : 0;
  p->column_rows = work->matrix.column_rows ? work->rows : 0;
  p->derived_rows = work->matrix.derived_rows ? work->rows : 0;
}

/* What the column of the model matrix in 'product', which is column k,
   takes: its values, if it is looked up, or its blocks. */
static size_t column_cost(qr_work* work, const qr_plan* plan, size_t k, uint8_t kind)
{
  if (kind == RWS_QR_LOOKED_UP) {
    size_t size = work->model->levels[plan->source[k]] * sizeof(double);
    const double* values = plan->values + k * RWS_QR_LEVELS;
    size_t packed = rws_matrix_cost(work->w, (const uint8_t*) values, size, 8);
    return LOOKUP_SIZE + (packed < size ? packed : size);
  }

  predict_column(work);
  size_t size = rws_matrix_cost(work->w, (const uint8_t*) work->product, work->rows * 8, 8);
  memset(&work->w->prediction, 0, sizeof(work->w->prediction));
  return size;
}

/* Replay column k from the column of the model matrix in 'product', into
   'a', and return how many rows differ. */
RWS_REQUIRES(k < work->columns && work->columns == plan->columns && work->rows == plan->rows)
RWS_TAKES(a, work->below) RWS_TAKES(scale, work->below)
static size_t replay_plan(const qr_plan* plan, const qr_work* work, size_t k, const double* scale, double* a)
{
  size_t below = work->below;
  const double* x = work->product + work->columns;
  for (size_t i = 0; i < below; i++)
    a[i] = scale != NULL ? x[i] * scale[i] : x[i];
  replay_column(a, below, work->lower, work->rows, k, plan->scalars + k * plan->columns,
                plan->reciprocal[k], plan->fused ? work->fused : work->separate);

  RWS_BOUND(RWS_ROOM(work->qr + k * work->rows) >= work->rows * 8);
  const double* stored = work->lower + k * work->rows;
  size_t wrong = 0;
  for (size_t i = 0; i < below; i++)
    wrong += !same_double(a[i], stored[i]);
  return wrong;
}

/* The bytes that the corrections of a column take: 'a' is its replay. */
RWS_TAKES(a, below) RWS_TAKES(stored, below)
static size_t corrections_size(const double* a, const double* stored, size_t below)
{
  size_t size = RWS_VARINT_MAX;
  uint8_t bytes[RWS_VARINT_MAX];
  size_t row = 0;
  for (size_t i = 0; i < below; i++) {
    if (!same_double(a[i], stored[i])) {
      size += (size_t) (rws_encode_varint(bytes, i - row) - bytes) + 8;
      row = i;
    }
  }
  return size;
}

/* Whether only one scale gives row 'i', or the matrix has no scales. */
RWS_TAKES(low, work->below) RWS_REQUIRES(i < work->below)
static bool certain_row(const qr_work* work, const double* low, size_t i)
{
  return low == NULL || low[i] == work->high[i];
}

/*
 * Mark in 'votes' the rows that the sample is to have whatever else it
 * has, at most one for each column.
 *
 * Where few rows have a level of a factor, what tells the step of its
 * indicator is those rows alone. In a sample without them the columns
 * before it span the indicator, least squares has no scalar for the step,
 * and no column after it can be replayed. They are where the reflection of
 * the indicator weighs most. If the scales of all of them are uncertain,
 * one is taken with its least, as a scalar that is off by a rounding can
 * still be settled.
 */
RWS_TAKES(low, work->below)
static void mark_heavy_rows(qr_work* work, const double* low)
{
  size_t below = work->below;
  memset(work->votes, 0, below * sizeof(int16_t));
  for (size_t l = 0; l < work->columns; l++) {
    RWS_BOUND(RWS_ROOM(work->qr + l * work->rows) >= work->rows * 8);
    const double* v = work->lower + l * work->rows;
    double most = 0, most_certain = 0;
    size_t heaviest = below, row = below;
    rws_writer_poll(work->w);
    for (size_t i = 0; i < below; i++) {
      double weight = fabs(v[i]);
      if (!(weight > most_certain))
        continue;
      if (weight > most) {
        most = weight;
        heaviest = i;
      }
      if (certain_row(work, low, i)) {
        most_certain = weight;
        row = i;
      }
    }

    if (most_certain < most / HEAVY_SHARE)
      row = heaviest;
    if (row < below)
      work->votes[row] = 1;
  }
}

/* Take the sampled rows and a copy of the QR matrix at them: the heavy
   ones, and others spread evenly over the matrix. With scales, of which
   'low' has the least of each row, the others are rows that have one
   candidate. */
RWS_TAKES(low, work->below)
static bool take_sample(qr_work* work, const double* low)
{
  size_t below = work->below, columns = work->columns;
  size_t certain = 0;
  for (size_t i = 0; i < below; i++)
    certain += certain_row(work, low, i);

  size_t wanted = certain < work->n_sample ? certain : work->n_sample;
  if (wanted < 4 * columns)
    return false;

  mark_heavy_rows(work, low);
  size_t count = 0, seen = 0, spread = 0;
  for (size_t i = 0; i < below; i++) {
    /* the next of 'wanted' rows spread evenly over the certain ones */
    bool next = certain_row(work, low, i) && (uint64_t) seen++ * wanted / certain == spread;
    spread += next;
    if (next || work->votes[i] != 0)
      work->sample[count++] = i;
  }
  work->n_sample = count;
  work->factored = false;
  work->steps_left = SETTLE_WORK * (double) work->rows * (double) columns * (double) columns;

  for (size_t l = 0; l < columns; l++) {
    RWS_BOUND(RWS_ROOM(work->qr + l * work->rows) >= work->rows * 8);
    const double* column = work->lower + l * work->rows;
    double* out = work->sampled + l * count;
    for (size_t i = 0; i < count; i++)
      out[i] = column[work->sample[i]];
  }
  return true;
}

/*
 * Whether this is a weighted fit: the first column of its model matrix is
 * then no decimal, each row has a scale that gives it, and the columns
 * after it are known once each row is divided by its scale, and not as
 * they are. The first column that is one and not the other says which.
 */
RWS_REQUIRES(work->columns > 0 && work->columns == plan->columns && work->rows == plan->rows)
KEEPS_SHAPE
static bool scaled_fit(qr_work* work, qr_plan* plan)
{
  if (plan->reciprocal[0] == 0)
    return false;

  /* Decimals are not scales. An earlier vector may be: the square roots
     of the weights, which the columns after this one then tell from a
     predictor. */
  plan_product(work, plan, 0);
  if (snap(work->product, work->columns, work->below))
    return false;

  memcpy(plan->scale, work->product, work->columns * sizeof(double));
  double* low = plan->scale + work->columns;
  RWS_BOUND(RWS_ROOM(work->qr) >= work->rows * 8);
  if (!row_scales(work->lower, work->below, plan->reciprocal[0], low, work->high))
    return false;

  for (size_t k = 1; k < work->columns && k < LEADING_COLUMNS; k++) {
    bool plain = known_column(work, plan, k, NULL) != RWS_QR_RAW;
    bool scaled = known_column(work, plan, k, low) != RWS_QR_RAW;
    if (plain != scaled)
      return scaled;
  }
  return false;
}

/* What the last step of a column multiplies by, from the diagonal element
   of R, or 0 if the column cannot be replayed. */
static double last_multiplier(double diagonal)
{
  double reciprocal = 1.0 / -diagonal;
  return isfinite(reciprocal) ? reciprocal : 0;
}

/* What a replay takes besides its columns and its scales. The first p rows
   are taken not to pack, and neither are the scalars of a column. */
static size_t fixed_size(size_t columns)
{
  return 2 + 3 * RWS_VARINT_MAX + columns + sizeof(uint64_t) + columns * columns * sizeof(double);
}

/* Whether a column whose scalars get 'missed' of the sampled rows wrong is
   written as it is. Where every row was counted, 'misses' is how many are
   wrong, and the sample need not answer for them. */
static bool too_many(const qr_work* work, size_t missed, size_t misses)
{
  return misses == SIZE_MAX ? missed > work->n_sample / CORRECTION_SHARE : misses > work->below / CORRECTION_SHARE;
}

/* The trial of rws_plan_qr(), which clears the writer's prediction and
   puts it back. 'exact' says which ways of rounding a step this machine
   replays exactly: [0] twice, [1] once. */
RWS_TAKES(exact, 2) RWS_REQUIRES(plan->columns == work->columns && plan->rows == work->rows)
RWS_REQUIRES(work->columns > 0 && work->replay_room == work->rows)
static size_t plan_qr(qr_plan* plan, qr_work* work, const bool exact[2], size_t rival)
{
  size_t rows = work->rows, columns = work->columns, below = work->below;
  for (size_t k = 0; k < columns; k++)
    plan->reciprocal[k] = last_multiplier(work->qr[k * rows + k]);

  /* what R's own BLAS does, until a column says otherwise, if this
     machine replays it */
#if defined(__aarch64__)
  plan->fused = exact[1];
#else
  plan->fused = !exact[0];
#endif
  plan->scaled = scaled_fit(work, plan);
  double* scales = plan->scale + columns;
  if (!take_sample(work, plan->scaled ? scales : NULL))
    return SIZE_MAX;

  /* The first pass finds the scalars of each column that can be replayed.
     Without scales it is the only one. With them, it also counts for each
     row with two candidates which one suits more columns. It starts over
     once, if a column shows that the writer's BLAS rounds a step the other
     way: the columns before that one fit both, but not with one set of
     scalars. A way that this machine does not replay is never tried, as
     a reader would compute other bits from it than this writer's.

     With a rival, the trial ends once the least that the columns can take
     is too much. Neither starting over nor the second pass may bring a
     column under what is counted for it. So one that no way of rounding
     replays counts as it is, and any other for its replay with every row
     right, less the column of the model matrix if that has yet to be
     divided by the scales that the votes choose. Unless it is 'settled'
     that it is replayed, it can still be written as it is, seldom in
     less. That is measured only where it can keep the trial going, against
     the replay in 'replays', and has been for the columns before
     'measured'. The columns to come count for their scalars, in 'rest', or
     as they are if that is less, which has been measured from
     'unmeasured' on. */
  const double* scale = plan->scaled ? scales : NULL;
  bool chosen = !exact[!plan->fused], settled = false;
  size_t replayed = 0, size = 0, least = 0, measured = 0;
  size_t replays[RWS_QR_MAX_COLUMNS], rests[RWS_QR_MAX_COLUMNS];
  size_t unmeasured = columns;
  for (size_t k = 0; k < columns; k++)
    rests[k] = k * sizeof(double);

  for (bool again = true; again;) {
    again = false;
    replayed = measured = 0;
    size = least = fixed_size(columns);
    size_t rest = 0;
    for (size_t k = 0; k < columns; k++)
      rest += rests[k];
    memset(plan->kinds, RWS_QR_RAW, columns);
    if (plan->scaled)
      memset(work->votes, 0, below * sizeof(int16_t));
    work->diagonal.count[0] = work->diagonal.count[1] = 0;

    for (size_t k = 0; k < columns && !again; k++) {
      if (rival != SIZE_MAX && k > 0) {
        bool raw = replays[k - 1] == SIZE_MAX;
        least += raw ? least_column(work->w, work->lower + (k - 1) * rows, below, SIZE_MAX) : replays[k - 1];
        rest -= rests[k - 1];
        if (settled)
          replays[k - 1] = SIZE_MAX;
      }
      if (k >= LEADING_COLUMNS && replayed == 0)
        return SIZE_MAX;
      for (; least + rest > rival && measured < k; measured++) {
        if (replays[measured] != SIZE_MAX)
          least -= replays[measured] - least_column(work->w, work->lower + measured * rows, below, replays[measured]);
      }
      for (; least <= rival && least + rest > rival && unmeasured > k; unmeasured--) {
        size_t scalars = rests[unmeasured - 1];
        rests[unmeasured - 1] = least_column(work->w, work->lower + (unmeasured - 1) * rows, below, scalars);
        rest -= scalars - rests[unmeasured - 1];
      }
      if (least + rest > rival)
        return SIZE_MAX;
      if (rival != SIZE_MAX)
        work->steps_left = fmin(work->steps_left, SETTLE_RATE * (double) (rival - least - rest));

      rws_writer_poll(work->w);

      replays[k] = SIZE_MAX;
      if (plan->reciprocal[k] == 0)
        continue;

      double* t = plan->scalars + k * columns;
      size_t missed = 0, misses = 0;
      uint8_t kind = RWS_QR_LOOKED_UP;
      if (!chosen || !try_indicator(work, plan, k, t)) {
        kind = known_column(work, plan, k, scale);
        if (kind == RWS_QR_RAW)
          continue;

        const double* x = work->product + columns;
        for (size_t i = 0; i < work->n_sample; i++) {
          size_t row = work->sample[i];
          work->z[i] = scale != NULL ? x[row] * scale[row] : x[row];
        }
        missed = column_scalars(work, plan, k, plan->fused, t, &misses);
      }
      size_t other_misses = misses;
      bool fails = too_many(work, missed, misses), other_fails = fails;
      if (!chosen && k > 0) {
        size_t other = column_scalars(work, plan, k, !plan->fused, work->square, &other_misses);
        other_fails = too_many(work, other, other_misses);
        chosen = decisive(missed, other, work->n_sample);
        if (decisive(other, missed, work->n_sample)) {
          plan->fused = !plan->fused;
          chosen = again = true;
          continue;
        }
      }
      if (fails && other_fails)
        continue;

      settled = scale == NULL && !fails && !other_fails && misses != SIZE_MAX && other_misses != SIZE_MAX;
      replays[k] = k * sizeof(double) + (scale == NULL ? column_cost(work, plan, k, kind) : 0);
      if (fails)
        continue;

      if (scale != NULL) {
        plan->kinds[k] = kind;
        replayed++;
        /* one replay at a time, so that both take the same space */
        const double* stored = work->lower + k * rows;
        replay_plan(plan, work, k, work->high, work->a);
        for (size_t i = 0; i < below; i++)
          work->votes[i] = (int16_t) (work->votes[i] + same_double(work->a[i], stored[i]));
        replay_plan(plan, work, k, scale, work->a);
        for (size_t i = 0; i < below; i++)
          work->votes[i] = (int16_t) (work->votes[i] - same_double(work->a[i], stored[i]));
        continue;
      }

      size_t wrong = misses == 0 ? 0 : replay_plan(plan, work, k, NULL, work->a);
      if (wrong > below / CORRECTION_SHARE)
        continue;

      plan->kinds[k] = kind;
      plan->matched[k] = wrong == 0;
      replayed++;
      size += replays[k];
      size += misses == 0 ? corrections_size(NULL, NULL, 0)
                          : corrections_size(work->a, work->lower + k * rows, below);
    }
  }

  if (plan->scaled) {
    size = fixed_size(columns) + RWS_VARINT_MAX;

    /* A row keeps its least scale unless more columns are replayed with
       the greatest.

       The weights of a glm() fit are the squares of the scales, and the
       root of the square of a double is that double. Where the votes took
       another of the doubles that give the first column, the one whose
       square is the weight spares that weight a correction: see
       rws-glm.c. The columns below are replayed with it like any other. */
    const double* weights = rws_glm_weights(work->w, work->qr, rows, columns);
    for (size_t i = 0; i < below; i++) {
      double low = scales[i], high = work->high[i];
      if (work->votes[i] > 0)
        scales[i] = high;
      if (weights == NULL)
        continue;

      double root = sqrt(weights[columns + i]);
      if (root >= low && root <= high)
        scales[i] = root;
    }

    for (size_t k = 0; k < columns; k++) {
      if (plan->kinds[k] == RWS_QR_RAW)
        continue;

      rws_writer_poll(work->w);
      size_t wrong = SIZE_MAX;
      plan->kinds[k] = known_column(work, plan, k, scales);
      if (plan->kinds[k] != RWS_QR_RAW)
        wrong = replay_plan(plan, work, k, scales, work->a);
      if (wrong > below / CORRECTION_SHARE) {
        plan->kinds[k] = RWS_QR_RAW;
        replayed--;
        continue;
      }
      plan->matched[k] = wrong == 0;
      size += k * sizeof(double) + column_cost(work, plan, k, plan->kinds[k]) + corrections_size(work->a, work->lower + k * rows, below);
    }
  }
  return replayed > 0 && size <= rival ? size : SIZE_MAX;
}

/* The most that unreplayed_size() adds for a column, as far as is known:
   a guess that is too low costs time, and not the answer. */
static size_t most_unreplayed(size_t below)
{
  return below * 8 + below / 8 + 1024;
}

/*
 * 'size' and what a replay writes as it is: the columns it does not replay
 * and the scales, which are measured as blocks, as a dictionary of them
 * can only come under. Returns SIZE_MAX once that is 'limit' or more.
 */
static size_t unreplayed_size(rws_writer* w, const qr_plan* plan, const double* qr, size_t size, size_t limit)
{
  size_t rows = plan->rows, columns = plan->columns, below = rows - columns;
  rws_prediction matrix = w->prediction;
  memset(&w->prediction, 0, sizeof(w->prediction));

  for (size_t k = 0; k <= columns && size < limit; k++) {
    const double* data = plan->scale + columns;
    if (k < columns)
      data = qr + k * rows + columns;
    if (k < columns ? plan->kinds[k] != RWS_QR_RAW : !plan->scaled)
      continue;

    size_t left = limit == SIZE_MAX ? SIZE_MAX : limit - size - 1;
    size_t cost = rws_payload_cost(w, (const uint8_t*) data, below * 8, 8, left);
    if (cost > left)
      size = limit;
    else
      size += cost;
  }

  w->prediction = matrix;
  return size < limit ? size : SIZE_MAX;
}

bool rws_qr_fits(size_t rows, size_t columns)
{
  return valid_shape(rows, columns) && columns >= 2 && rows - columns >= MIN_ROWS;
}

bool rws_begin_qr(rws_writer* w, const double* qr, size_t n, size_t rows)
{
  size_t columns = n / rows;
  if (!rws_qr_fits(rows, columns))
    return false;

  /* The plan and the working space take under 64 bytes a row and 64 MiB
     more, which a size_t must hold. */
  if (rows > (SIZE_MAX >> 1) / 64)
    return false;

  /* plan_qr() gives up a matrix like this, one of zeros for example, but
     only once it has the working space for it. */
  bool usable = false;
  for (size_t k = 0; k < columns && k < LEADING_COLUMNS; k++)
    usable |= last_multiplier(qr[k * rows + k]) != 0;
  if (!usable)
    return false;

  /* Most matrices end here, before anything is allocated for them. */
  bool exact[2] = { rws_qr_exact(false), rws_qr_exact(true) };
  double aux[RWS_QR_MAX_COLUMNS];
  if (!(exact[0] || exact[1]) || !reflections(qr, rows, columns, aux))
    return false;

  qr_plan* plan = plan_at(rws_writer_plan(w, plan_size(rows, columns)), rows, columns);
  memcpy(plan->aux, aux, columns * sizeof(double));
  return true;
}

/* Every column takes at least its scalars or, written as it is, what its
   doubles take. Those are measured from the column of the most scalars
   down, and only while the 'left' scalars of the others can still change
   the answer. */
size_t rws_least_qr(rws_writer* w, const double* qr, size_t n, size_t rows, size_t rival)
{
  size_t columns = n / rows, below = rows - columns;
  size_t left = 0;
  for (size_t k = 0; k < columns; k++)
    left += k * sizeof(double) + RWS_VARINT_MAX;
  size_t size = fixed_size(columns) + left;

  rws_prediction matrix = w->prediction;
  memset(&w->prediction, 0, sizeof(w->prediction));
  for (size_t k = columns; k-- > 0 && size > rival && size - left <= rival;) {
    size_t scalars = k * sizeof(double) + RWS_VARINT_MAX;
    size -= scalars - least_column(w, qr + k * rows + columns, below, scalars);
    left -= scalars;
  }
  w->prediction = matrix;
  return size;
}

size_t rws_plan_qr(rws_writer* w, const double* qr, size_t n, size_t rows, size_t rival, size_t* cost)
{
  size_t columns = n / rows;
  bool exact[2] = { rws_qr_exact(false), rws_qr_exact(true) };
  qr_plan* plan = plan_at(rws_writer_plan(w, plan_size(rows, columns)), rows, columns);
  rws_prediction matrix = w->prediction;
  memset(&w->prediction, 0, sizeof(w->prediction));
  qr_work work;
  work_at(&work, w, &matrix, qr, rows, columns, true);
  size_t known = plan_qr(plan, &work, exact, rival);
  w->prediction = matrix;
  if (known == SIZE_MAX)
    return SIZE_MAX;

  /* The ordinary blocks are measured before the columns that the replay
     leaves as they are, so that measuring those stops once the replay has
     lost. In a fit with only its intercept replayed they were most of the
     trial, and came to four times the ordinary blocks. Those are measured
     as far as the most that the replay can come to, unless a dictionary
     that lost to them has their cost. */
  size_t unreplayed = plan->scaled;
  for (size_t k = 0; k < columns; k++)
    unreplayed += plan->kinds[k] == RWS_QR_RAW;
  size_t most = *cost > 0 ? SIZE_MAX : known + unreplayed * most_unreplayed(rows - columns);
  size_t literal = *cost > 0 ? *cost : rws_payload_cost(w, (const uint8_t*) qr, n * 8, 8, most);

  size_t size = unreplayed_size(w, plan, qr, known, literal <= most ? literal : SIZE_MAX);
  if (size == SIZE_MAX) {
    *cost = literal;
    return SIZE_MAX;
  }

  /* only if the replay came to more than the most it was taken to */
  if (literal > most && size > most)
    literal = rws_payload_cost(w, (const uint8_t*) qr, n * 8, 8, size);
  if (literal <= size) {
    *cost = literal;
    return SIZE_MAX;
  }
  return size;
}

RWS_TAKES(data, n)
static void put_doubles(rws_writer* w, const double* data, size_t n)
{
  if (n == 0)
    return;

  rws_writer_flush(w, 1);
  rws_matrix_blocks(w, (const uint8_t*) data, n * 8, 8);
}

/* Whether the matrix can keep the product for the linear predictors of the
   glm() fit being written, with the multiplier of each column: only if
   every column with one is replayed, as a reader has the model matrix of
   no other. */
RWS_TAKES(multipliers, columns) RWS_REQUIRES(columns == plan->columns)
static bool gives_product(
  rws_writer* w,
  const qr_plan* plan,
  const double* qr,
  size_t rows,
  size_t columns,
  double* multipliers
) {
  if (!rws_glm_multipliers(w, qr, rows, columns, multipliers))
    return false;

  for (size_t k = 0; k < columns; k++) {
    if (plan->kinds[k] == RWS_QR_RAW && multipliers[k] != 0)
      return false;
  }
  return true;
}

bool rws_keep_planned_qr(rws_writer* w, const double* qr, size_t n, size_t rows)
{
  size_t columns = n / rows;
  size_t below = rows - columns;
  const qr_plan* plan = plan_at(rws_writer_plan(w, plan_size(rows, columns)), rows, columns);
  double multipliers[RWS_QR_MAX_COLUMNS];
  bool product = gives_product(w, plan, qr, rows, columns, multipliers);
  bool scales = plan->scaled && rws_glm_weights(w, qr, rows, columns) != NULL;
  if (!product && !scales)
    return false;

  /* a later fit can have the matrix that these were kept from */
  w->kept_aside = w->kept_qr;
  memset(&w->kept_qr, 0, sizeof(w->kept_qr));
  rws_keep_qr(&w->kept_qr, rows, columns, product, scales);
  w->kept_qr.owner = qr;
  const double* scale = plan->scaled ? plan->scale + columns : NULL;
  if (scales)
    memcpy(w->kept_qr.scales, scale, below * sizeof(double));
  if (!product)
    return true;

  /* as rws_write_qr() makes it */
  qr_work work;
  work_at(&work, w, &w->prediction, qr, rows, columns, false);
  step_loops loops = plan->fused ? work.fused : work.separate;
  for (size_t k = 0; k < columns; k++) {
    rws_writer_poll(w);
    if (plan->kinds[k] == RWS_QR_RAW)
      continue;
    planned_column(&work, plan, k, scale, plan->values + k * RWS_QR_LEVELS);
    loops.one(w->kept_qr.product, work.product, multipliers[k], rows);
  }
  return true;
}

/* Where a reader looks up the columns that the plan has as such. */
static void put_lookups(rws_writer* w, const qr_plan* plan)
{
  bool any = false;
  for (size_t k = 0; k < plan->columns; k++) {
    if (plan->kinds[k] != RWS_QR_LOOKED_UP)
      continue;

    if (!any)
      rws_put_varint(w, w->model->at);
    any = true;
    unsigned j = plan->source[k];
    rws_put_varint(w, w->model->columns[j]);
    rws_put_varint(w, w->model->levels[j]);
    if (w->stats != NULL)
      w->stats->values[RWS_STAT_qr_lookups]++;
  }
  if (any)
    rws_add_feature(&w->versions, RWS_VERSION_QR_LOOKUPS);
}

/* Move the values of the columns that are looked up next to one another, and
   return how many there are. */
static size_t gather_values(qr_plan* plan, const rws_model* model)
{
  size_t count = 0;
  for (size_t k = 0; k < plan->columns; k++) {
    if (plan->kinds[k] != RWS_QR_LOOKED_UP)
      continue;

    size_t levels = model->levels[plan->source[k]];
    memmove(plan->values + count, plan->values + k * RWS_QR_LEVELS, levels * sizeof(double));
    count += levels;
  }
  return count;
}

void rws_write_qr(rws_writer* w, const double* qr, size_t n, size_t rows)
{
  size_t columns = n / rows;
  size_t below = rows - columns;
  qr_plan* plan = plan_at(rws_writer_plan(w, plan_size(rows, columns)), rows, columns);
  rws_prediction matrix = w->prediction;

  /* What the vectors of a glm() fit can take from this matrix, if it is
     that of one being written. */
  double multipliers[RWS_QR_MAX_COLUMNS];
  bool product = gives_product(w, plan, qr, rows, columns, multipliers);
  bool keeps_scales = plan->scaled && rws_glm_weights(w, qr, rows, columns) != NULL;
  uint8_t flags = (uint8_t) ((plan->fused ? RWS_QR_FUSED : 0) | (plan->scaled ? RWS_QR_SCALED : 0) |
                             (product ? RWS_QR_PRODUCT : 0) | (keeps_scales ? RWS_QR_KEEPS_SCALES : 0));

  rws_add_feature(&w->versions, RWS_VERSION_QR);
  rws_put_varint(w, RWS_QR_MARKER);
  rws_put_varint(w, rows);
  rws_put_varint(w, columns);
  rws_put_u8(w, flags);
  rws_put_bytes(w, plan->kinds, columns);
  put_lookups(w, plan);
  rws_category(w, RWS_STAT_numeric);

  /* Only the matrix enters the prediction histories. The scales use
     the same dictionary slots as vectors. Their trial takes the scratch
     space, so they go before the working space is laid out in it. */
  memset(&w->prediction, 0, sizeof(w->prediction));
  const double* scale = plan->scaled ? plan->scale + columns : NULL;
  qr_work work;
  work_at(&work, w, &matrix, qr, rows, columns, false);
  size_t n_scalars = 0;
  for (size_t k = 0; k < columns; k++)
    memcpy(work.square + k * columns, qr + k * rows, columns * sizeof(double));
  put_doubles(w, work.square, columns * columns);
  for (size_t k = 0; k < columns; k++) {
    if (plan->kinds[k] != RWS_QR_RAW) {
      memcpy(work.square + n_scalars, plan->scalars + k * columns, k * sizeof(double));
      n_scalars += k;
    }
  }
  put_doubles(w, work.square, n_scalars);
  put_doubles(w, plan->values, gather_values(plan, w->model));

  if (scale != NULL) {
    size_t unmeasured = 0;
    rws_matrix_plan dictionary;
    const uint8_t* values = (const uint8_t*) scale;
    if (w->policy.try_matrix_rows &&
        rws_plan_matrix(w, values, below, 8, below, &unmeasured, false, SIZE_MAX, &dictionary)) {
      rws_write_matrix(w, values, below, 8, &dictionary);
    } else {
      rws_put_varint(w, below);
      put_doubles(w, scale, below);
    }
    work_at(&work, w, &matrix, qr, rows, columns, false);
  }

  /* as a reader keeps them: see rws_read_qr() */
  if (product || keeps_scales) {
    rws_add_feature(&w->versions, RWS_VERSION_GLM);
    rws_keep_qr(&w->kept_qr, rows, columns, product, keeps_scales);
    w->kept_qr.owner = qr;
    if (keeps_scales)
      memcpy(w->kept_qr.scales, scale, below * sizeof(double));
    if (product)
      rws_put_bytes(w, multipliers, columns * sizeof(double));
  }
  step_loops loops = plan->fused ? work.fused : work.separate;

  const double* values = plan->values;
  for (size_t k = 0; k < columns; k++) {
    const double* stored = work.lower + k * rows;
    if (plan->kinds[k] == RWS_QR_RAW) {
      put_doubles(w, stored, below);
      continue;
    }

    planned_column(&work, plan, k, scale, values);
    if (plan->kinds[k] == RWS_QR_LOOKED_UP) {
      values += work.model->levels[plan->source[k]];
    } else {
      predict_column(&work);
      put_doubles(w, work.product, rows);
      memset(&w->prediction, 0, sizeof(w->prediction));
    }
    if (product)
      loops.one(w->kept_qr.product, work.product, multipliers[k], rows);

    if (plan->matched[k]) {
      rws_put_varint(w, 0);
      continue;
    }

    size_t wrong = replay_plan(plan, &work, k, scale, work.a);
    rws_put_varint(w, wrong);
    size_t row = 0;
    for (size_t i = 0; i < below; i++) {
      if (!same_double(work.a[i], stored[i])) {
        rws_put_varint(w, i - row);
        rws_put_bytes(w, stored + i, 8);
        row = i;
      }
    }
  }
  w->prediction = matrix;

  uint64_t hash = rws_hash_bytes(qr, n * sizeof(double));
  rws_put_bytes(w, &hash, sizeof(hash));
}

/* ---- the effects and the residuals of a fit ---- */

/*
 * lm.fit() and lm.wfit() keep two vectors with an element for each row,
 * which LINPACK's dqrsl computed from the response y and the QR matrix.
 * With k the rank of the fit,
 *
 *   x = y, less the offset, times the square root of each row's weight
 *   for j in 0 .. k-1:  t = -dot(v[j], x) / v[j][j];  x = x + t * v[j]
 *   effects = x
 *   x[0 .. k-1] = 0
 *   for j in k-1 .. 0:  t = -dot(v[j], x) / v[j][j];  x = x + t * v[j]
 *   residuals = x, over the square root of each row's weight
 *
 * over rows j and on, where v[j] is column j of the QR matrix from its
 * diagonal down, with qraux[j] on the diagonal. Each update is one daxpy,
 * which works on every row by itself, so a reader that has y, the matrix
 * and the scalars gets the same bits, for 8 bytes a step where the vector
 * takes 8 a row. dqrsl leaves out a step whose qraux[j] is zero, and daxpy
 * returns at once for a scalar of zero: either is a scalar of zero here,
 * and neither side takes the step of one.
 *
 * In the list that lm() returns, both vectors come before the matrix and
 * the response. The writer puts those first (see write_list()), and each
 * vector says where in the list they are: a reader has the elements of the
 * list it is reading, and needs no id for any of them.
 *
 * After RWS_FIT_MARKER come
 *
 *   the length of the vector, as a varint
 *   a flags byte: RWS_FIT_FUSED, RWS_FIT_RESIDUALS, RWS_FIT_WEIGHTED,
 *     RWS_FIT_OFFSET, RWS_FIT_CORRECTED
 *   k, as a varint
 *   the places of the QR matrix, of qraux, of the response and, with their
 *     flags, of the weights and of the offset: for each, a byte of how many
 *     positions and the positions as varints, the first in the list being
 *     read and each later one in the list that the one before led to
 *   the k scalars of the first loop, as doubles
 *   with RWS_FIT_RESIDUALS, the k scalars of the second, by column
 *   with RWS_FIT_CORRECTED, a varint count of corrections, one or more,
 *     and for each the varint distance in rows from the one before it
 *     (from row 0 for the first) and the 8 bytes of the element
 *   the XXH64 of the bytes of the vector, with seed 0
 *
 * The response is doubles or integers, and every other part is doubles.
 * As for a QR matrix, the flag says how the writer's BLAS rounded a step,
 * and the hash says that the reader's arithmetic gave the vector that was
 * saved. A BLAS can round some rows the other way: OpenBLAS fuses the
 * steps of most rows on x86-64, and rounds those of the last few of each
 * daxpy twice. Those rows are corrections. Neither vector is computed from
 * the corrections of the other: the residuals start from the effects as
 * the steps leave them.
 */

typedef struct fit_matrix {
  size_t rows;
  size_t steps RWS_AT_MOST(RWS_QR_MAX_COLUMNS) RWS_AT_MOST(rows);
  const double* qr RWS_HAS(rows * steps);
  const double* aux RWS_HAS(steps);
} fit_matrix;

/* The square root that IEEE 754 defines, which lm.wfit() scaled the rows
   by wherever R's sqrt() gives it. A C library's need not: the one that R
   for Windows is built with before R 4.6 is one off in the last place for
   an argument in some thousands (issue #627), and a compiler calls it
   where it does not use the instruction. A reader that took another root
   than the writer could not read the file. */
#if defined(__x86_64__) || defined(_M_X64)
# include <emmintrin.h>
static inline double fit_root(double x)
{
  return _mm_cvtsd_f64(_mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd(x)));
}
#else
static inline double fit_root(double x)
{
  return sqrt(x);
}
#endif

/* What the steps start from. Each operation is in a loop of its own, so
   that no compiler makes one of two. */
RWS_TAKES(x, n) RWS_TAKES(offset, n) RWS_TAKES(weights, n)
RWS_REQUIRES(n <= XLENGTH(response) && (TYPEOF(response) == INTSXP || TYPEOF(response) == REALSXP))
static void fit_start(double* x, size_t n, SEXP response, const double* offset, const double* weights)
{
  if (TYPEOF(response) == INTSXP) {
    const int* y = DATAPTR_RO(response);
    for (size_t i = 0; i < n; i++)
      x[i] = y[i];
  } else {
    memcpy(x, DATAPTR_RO(response), n * sizeof(double));
  }

  if (offset != NULL) {
    for (size_t i = 0; i < n; i++)
      x[i] -= offset[i];
  }
  if (weights != NULL) {
    for (size_t i = 0; i < n; i++)
      x[i] *= fit_root(weights[i]);
  }
}

RWS_TAKES(x, n) RWS_TAKES(weights, n)
static void fit_unweight(double* x, size_t n, const double* weights)
{
  for (size_t i = 0; i < n; i++)
    x[i] /= fit_root(weights[i]);
}

/* Step j on the rows from 'first' up to 'end', of those it works on. */
RWS_TAKES(x, end) RWS_REQUIRES(end <= m->rows && j < m->steps)
static void fit_step(double* x, const fit_matrix* m, size_t j, double t, size_t first, size_t end, step_loops loops)
{
  if (t == 0)
    return;

  if (first <= j) {
    if (j >= end)
      return;
    loops.one(x + j, &m->aux[j], t, 1);
    first = j + 1;
  }
  if (first < end)
    loops.one(x + first, m->qr + j * m->rows + first, t, end - first);
}

/* The steps of a loop on the rows from 'first' up to 'end': those of the
   first loop, or with 'back' of the second, which takes them in reverse. */
RWS_TAKES(x, end) RWS_TAKES(t, m->steps)
RWS_REQUIRES(first <= end && end <= m->rows)
static void fit_loop(double* x, const fit_matrix* m, const double* t, bool back, size_t first, size_t end,
                     step_loops loops)
{
  size_t k = m->steps;
  if (back) {
    for (size_t j = k; j-- > 0;)
      fit_step(x, m, j, t[j], first, end, loops);
    return;
  }

  bool every = first >= k;
  for (size_t j = 0; j < k && every; j++)
    every = t[j] != 0;
  if (every) {
    replay_steps(x + first, first, end - first, m->qr, m->rows, 0, k, t, loops);
    return;
  }
  for (size_t j = 0; j < k; j++)
    fit_step(x, m, j, t[j], first, end, loops);
}

/* The effects from what fit_start() left in 'x', or the residuals as
   dqrsl leaves them: a block of rows through every step before the next,
   as in replay_rows(). 't' has the scalars of the first loop and then
   those of the second. */
RWS_TAKES(x, n) RWS_TAKES(t, 2 * m->steps) RWS_REQUIRES(n <= m->rows)
static void fit_replay(double* x, size_t n, const fit_matrix* m, const double* t, bool residuals, step_loops loops)
{
  size_t k = m->steps;
  for (size_t first = 0; first < n; first += STEP_ROWS) {
    size_t end = n - first < STEP_ROWS ? n : first + STEP_ROWS;
    fit_loop(x, m, t, false, first, end, loops);
    if (!residuals)
      continue;

    for (size_t i = first; i < end && i < k; i++)
      x[i] = 0;
    fit_loop(x, m, t + k, true, first, end, loops);
  }
}

/* ---- reader ---- */

/* The element of the list being read that a place leads to. */
SEXP rws_fit_part(rws_reader* r)
{
  unsigned depth = rws_get_u8(r);
  if (depth == 0 || depth > RWS_FIT_DEPTH || r->filling == NULL)
    rws_corrupt("invalid fit element");

  SEXP x = r->filling->list;
  for (unsigned i = 0; i < depth; i++) {
    uint64_t at = rws_get_varint(r);
    if (TYPEOF(x) != VECSXP || at >= (uint64_t) XLENGTH(x))
      rws_corrupt("invalid fit element");
    x = VECTOR_ELT(x, (R_xlen_t) at);
  }
  return x;
}

/* A writer replays from vectors that are read as such, and asking another
   object for its data can run code. */
RWS_RETURNS(least)
static const double* fit_doubles(SEXP x, uint64_t least)
{
  if (TYPEOF(x) != REALSXP || ALTREP(x) || (uint64_t) XLENGTH(x) < least)
    rws_corrupt("invalid fit element");
  return DATAPTR_RO(x);
}

void rws_read_fit(rws_reader* r, double* data, size_t n)
{
  uint8_t flags = rws_get_u8(r);
  uint8_t known = RWS_FIT_FUSED | RWS_FIT_RESIDUALS | RWS_FIT_WEIGHTED | RWS_FIT_OFFSET;
  if (rws_has_feature(r->block_versions, RWS_VERSION_FIT_CORRECTIONS))
    known |= RWS_FIT_CORRECTED;
  if (flags & ~known)
    rws_corrupt("invalid fit flags");

  /* dqrsl takes no more steps than there are rows, less one */
  uint64_t steps = rws_get_varint(r);
  if (steps == 0 || steps > RWS_QR_MAX_COLUMNS || steps >= n)
    rws_corrupt("invalid fit steps");

  SEXP qr = rws_fit_part(r);
  SEXP aux = rws_fit_part(r);
  SEXP response = rws_fit_part(r);
  SEXP weights = flags & RWS_FIT_WEIGHTED ? rws_fit_part(r) : NULL;
  SEXP offset = flags & RWS_FIT_OFFSET ? rws_fit_part(r) : NULL;

  fit_matrix m = { n, (size_t) steps, fit_doubles(qr, steps * n), fit_doubles(aux, steps) };
  if ((uint64_t) XLENGTH(qr) % n != 0)
    rws_corrupt("invalid fit element");
  if ((TYPEOF(response) != REALSXP && TYPEOF(response) != INTSXP) || ALTREP(response) ||
      (uint64_t) XLENGTH(response) != n)
    rws_corrupt("invalid fit element");
  const double* weight = weights != NULL ? fit_doubles(weights, n) : NULL;
  const double* offsets = offset != NULL ? fit_doubles(offset, n) : NULL;
  if ((weights != NULL && (uint64_t) XLENGTH(weights) != n) || (offset != NULL && (uint64_t) XLENGTH(offset) != n))
    rws_corrupt("invalid fit element");

  bool residuals = flags & RWS_FIT_RESIDUALS;
  double scalars[2 * RWS_QR_MAX_COLUMNS];
  memset(scalars, 0, sizeof(scalars));
  rws_get_bytes(r, scalars, (residuals ? 2 : 1) * m.steps * sizeof(double));

  /* After what the steps need is read, as for a column of a QR matrix:
     nothing runs between here and the last step. */
  step_loops loops;
  RWS_NEED_EXACT(r, exact_loops(flags & RWS_FIT_FUSED, &loops));

  fit_start(data, n, response, offsets, weight);
  fit_replay(data, n, &m, scalars, residuals, loops);
  if (residuals && weight != NULL)
    fit_unweight(data, n, weight);

  if (flags & RWS_FIT_CORRECTED) {
    uint64_t count = rws_get_varint(r);
    if (count == 0 || count > n)
      rws_corrupt("invalid fit corrections");
    uint64_t row = 0;
    for (uint64_t j = 0; j < count; j++) {
      uint64_t gap = rws_get_varint(r);
      if (gap >= n - row || (j != 0 && gap == 0))
        rws_corrupt("invalid fit correction");
      row += gap;
      rws_get_bytes(r, data + row, 8);
    }
  }
  uint64_t expected;
  rws_get_bytes(r, &expected, sizeof(expected));

  r->unpolled += (residuals ? 2 : 1) * m.steps * n;
  rws_reader_poll(r);

  if (rws_hash_bytes(data, n * sizeof(double)) != expected)
    rws_not_restored(r, "a vector of a fit");
}

/* ---- writer ---- */

/* The scalar of step j as dqrsl computes it from 'x', with a dot product
   summed in order, as R's own BLAS sums one. */
RWS_TAKES(x, n) RWS_REQUIRES(j < m->steps && j < n && n <= m->rows)
static double fit_scalar(const double* x, const fit_matrix* m, size_t j, size_t n, dot_fn dot)
{
  double sum = dot(&m->aux[j], x + j, 1, 0);
  sum = dot(m->qr + j * m->rows + j + 1, x + j + 1, n - j - 1, sum);
  return -sum / m->aux[j];
}

typedef struct fit_trial {
  rws_writer* w;
  fit_matrix m;
  size_t n;
  SEXP response;
  const double* offset RWS_HAS(n);
  const double* weights RWS_HAS(n);
  const double* effects RWS_HAS(n);   /* as stored, or NULL */
  const double* residuals RWS_HAS(n);
  double* x RWS_HAS(n);               /* n: working space */

  /* What two sums of one dot product can be apart, in whatever order: n
     roundings of products that add up to no more than the length of the
     reflection, which is under 2, times that of 'x', which the steps keep.
     The scalar is the sum over an element that is 1 or more. */
  double tolerance;
} fit_trial;

RWS_TAKES(x, n) RWS_TAKES(stored, n)
static bool fit_same(const double* x, const double* stored, size_t n)
{
  size_t wrong = 0;
  for (size_t i = 0; i < n; i++)
    wrong += !same_double(x[i], stored[i]);
  return wrong == 0;
}

/*
 * Which of the stored vectors steps that round as 'fused' says replay, as
 * RWS_FIT_HAS_*, with their scalars in 't', where the BLAS that computed
 * them sums a dot product in order, as R's own does, and rounds it as it
 * rounds a step. The scalars are then these dot products to the bit.
 * Another BLAS has others, and fit_solve() looks for them from the ones
 * left here: 't' has a NaN for each step that the trial did not come to.
 *
 * A step of the first loop leaves its own row as the effects have it,
 * which allows its scalar a double or a few, as pin_scalar() has it for a
 * QR matrix, and the nearest of those to the dot product is taken. A
 * scalar that is further from the dot product than any sum of it could be
 * is of another vector than the one that these parts give, as the effects
 * of a glm() are. That ends the trial, with a NaN for that step too.
 */
static unsigned fit_try(const fit_trial* f, bool fused, double* t)
{
  for (size_t j = 0; j < 2 * f->m.steps; j++)
    t[j] = NAN;
  step_loops loops;
  if (!exact_loops(fused, &loops))
    return 0;

  const fit_matrix* m = &f->m;
  dot_fn dot = fused ? fused_dots() : dot_separate;
  size_t n = f->n, k = m->steps;
  double* x = f->x;
  fit_start(x, n, f->response, f->offset, f->weights);

  for (size_t j = 0; j < k; j++) {
    if (m->aux[j] == 0) {
      t[j] = 0;
      continue;
    }

    rws_writer_poll(f->w);
    double want = fit_scalar(x, m, j, n, dot);
    t[j] = want;
    /* a step that was not taken left its row as it was */
    if (f->effects != NULL && !(want == 0 && same_double(x[j], f->effects[j]))) {
      double first, last;
      bool pinned = pin_scalar(x[j], m->aux[j], f->effects[j], loops, want, &t[j], &first, &last);
      double left = pinned ? t[j] : (f->effects[j] - x[j]) / m->aux[j];
      if (!(fabs(left - want) <= f->tolerance))
        t[j] = NAN;
      if (!pinned || t[j] != t[j])
        return 0;
    }
    fit_step(x, m, j, t[j], j, n, loops);
  }

  unsigned found = 0;
  if (f->effects != NULL) {
    if (!fit_same(x, f->effects, n))
      return 0;
    found |= RWS_FIT_HAS_EFFECTS;
  }
  if (f->residuals == NULL)
    return found;

  double* back = t + k;
  memset(x, 0, k * sizeof(double));
  for (size_t j = k; j-- > 0;) {
    back[j] = 0;
    if (m->aux[j] == 0)
      continue;

    rws_writer_poll(f->w);
    back[j] = fit_scalar(x, m, j, n, dot);
    fit_step(x, m, j, back[j], j, n, loops);
  }
  if (f->weights != NULL)
    fit_unweight(x, n, f->weights);
  if (fit_same(x, f->residuals, n))
    found |= RWS_FIT_HAS_RESIDUALS;
  return found;
}

/*
 * The scalars of a fit whichever BLAS computed them.
 *
 * A dot product comes out as the order that a BLAS sums it in, which is
 * its own business, and nothing here asks for one. A step works on its own
 * row and the rows after it, so row i, of the first k, is left by steps 0
 * to i and no other. Once the scalars of the steps before i are known, what
 * is stored of row i says that of step i: a greater scalar leaves no less
 * there, so those that leave what is stored are a run of doubles, and most
 * often one or two. Taken from row 0 on, the first k rows give the scalars
 * of either loop, though the second takes its steps from the last to the
 * first: row i is then zero until step i.
 *
 * Where a row allows more than one double, the search starts from the one
 * nearest what fit_try() left, or from the middle of the run if that left
 * none, and the rows below the first k choose, by how far a replay is from
 * what is stored of them. One scalar at a time moves along its run, with
 * those after it pinned again, for as long as that brings a sample of the
 * rows nearer. The distance and not the count of rows that differ, since
 * every row can differ at first, and a row that differs by less is still a
 * sign of the right way.
 *
 * Where it starts matters for a fit that is all but exact. Its later
 * scalars are of what the steps before them rounded off, so one of those
 * that is a double away changes them altogether, and no move of one scalar
 * by itself then brings the rows nearer.
 */
typedef struct fit_search {
  rws_writer* w;
  size_t n;         /* the first k rows, and then the sampled ones */
  size_t k RWS_AT_MOST(n) RWS_AT_MOST(RWS_QR_MAX_COLUMNS);
  const double* aux RWS_HAS(k);
  step_loops loops;
  bool back;        /* whether the loop is the second */
  double* columns RWS_HAS(n * k);  /* n by k: the matrix at those rows */
  size_t* rows RWS_HAS(n);     /* the row of the fit at each sample position */
  double* start RWS_HAS(n);    /* what the loop starts from */
  double* stored RWS_HAS(n);   /* what the fit keeps of what it leaves */
  double* roots RWS_HAS(n);    /* what that was divided by */
  double* unit RWS_HAS(n);     /* one over the size of the row */
  double* x RWS_HAS(n);        /* a replay */
  double* tried RWS_HAS(k);    /* k: scalars */
  double steps_left;
  bool divided;     /* whether 'roots' counts */
} fit_search;

/* What moving the scalars may take, in steps on an element for each row of
   the fit. The fits measured (tools/fit-replay.md) spend a few, and those
   of a hundred columns and more some thousands. What starts and ends the
   search of a loop is counted, and done whatever is left: a few replays of
   the sampled rows. */
#define FIT_SEARCH_WORK 8192

/* A row counts for this share of its size at most. Scalars that are near
   the right ones leave no row further off. One that the BLAS rounded the
   other way can be: where a fit is all but exact, its residuals are no more
   than what the steps rounded off, and that row is another number. */
#define FIT_FOREIGN 1e-8

/* Room for the corrections of a vector: see CORRECTION_SHARE. */
static size_t most_corrections(size_t n)
{
  return n / CORRECTION_SHARE;
}

/* Lays the working space out at 'base' and returns its size, as
   work_layout() does. */
RWS_TAKES(base, room) RWS_REQUIRES(k <= RWS_QR_MAX_COLUMNS && sampled <= SAMPLE_ROWS)
RWS_ENSURES(s->n == k + sampled && s->k == k)
static size_t fit_search_layout(fit_search* s, uint8_t* base, size_t room, size_t k, size_t sampled)
{
  qr_layout layout = { room, base, 0 };
  size_t rows = k + sampled;
  s->n = rows;
  s->k = k;
  s->aux = NULL;
  s->columns = carve(&layout, rows * k, sizeof(double));
  s->start = carve(&layout, rows, sizeof(double));
  s->stored = carve(&layout, rows, sizeof(double));
  s->roots = carve(&layout, rows, sizeof(double));
  s->unit = carve(&layout, rows, sizeof(double));
  s->x = carve(&layout, rows, sizeof(double));
  s->tried = carve(&layout, k, sizeof(double));
  s->rows = carve(&layout, rows, sizeof(size_t));
  return layout.used;
}

/* Takes the first k rows of the matrix, and 'sampled' more that are spread
   evenly over the rest. */
RWS_REQUIRES(s->n == s->k + sampled)
static void fit_sample(fit_search* s, const fit_trial* f, size_t sampled)
{
  size_t k = s->k, below = f->n - k;
  for (size_t i = 0; i < k; i++)
    s->rows[i] = i;
  for (size_t i = 0; i < sampled; i++)
    s->rows[k + i] = k + (size_t) ((uint64_t) i * below / sampled);

  for (size_t j = 0; j < k; j++) {
    for (size_t i = 0; i < s->n; i++)
      s->columns[j * s->n + i] = f->m.qr[j * f->n + s->rows[i]];
  }
  s->aux = f->m.aux;
}

/* Turns to the first loop, or with 'back' to the second, which starts from
   what fit_distance() last left of the first. */
static void fit_search_loop(fit_search* s, const fit_trial* f, bool back)
{
  const double* stored = back ? f->residuals : f->effects;
  s->back = back;
  s->divided = back && f->weights != NULL;
  for (size_t i = 0; i < s->n; i++) {
    size_t row = s->rows[i];
    s->start[i] = !back ? f->x[row] : i < s->k ? 0 : s->x[i];
    s->stored[i] = stored[row];
    s->roots[i] = s->divided ? fit_root(f->weights[row]) : 1;

    double before = fabs(s->start[i]), after = fabs(s->stored[i]) * s->roots[i];
    double size = before > after ? before : after;
    s->unit[i] = size > 0 ? s->roots[i] / size : 0;
  }
}

/* How far a replay with the scalars 't' is from the rows, each by its own
   size and by FIT_FOREIGN at most, or INFINITY once that is 'limit' or
   more. */
RWS_TAKES(t, s->k)
static double fit_distance(fit_search* s, const double* t, double limit)
{
  double distance = 0;
  size_t rows = s->n;
  fit_matrix m = { rows, s->k, s->columns, s->aux };
  for (size_t first = 0; first < rows; first += STEP_ROWS) {
    size_t end = rows - first < STEP_ROWS ? rows : first + STEP_ROWS;
    memcpy(s->x + first, s->start + first, (end - first) * sizeof(double));
    fit_loop(s->x, &m, t, s->back, first, end, s->loops);
    s->steps_left -= (double) (end - first) * (double) s->k;
    if (s->divided) {
      for (size_t i = first; i < end; i++)
        s->x[i] /= s->roots[i];
    }
    for (size_t i = first; i < end; i++) {
      double apart = fabs(s->x[i] - s->stored[i]) * s->unit[i];
      distance += apart < FIT_FOREIGN ? apart : FIT_FOREIGN;
    }
    if (!(distance < limit))
      return INFINITY;
  }
  return distance;
}

/* What the steps leave on row i, one of the first k, if the scalar of step
   i is 'own' and those of the steps before it are in 't'. */
RWS_TAKES(t, s->k) RWS_REQUIRES(i < s->k)
static double fit_left(const fit_search* s, const double* t, size_t i, double own)
{
  const double* v = s->columns + i;
  double x = s->start[i];
  if (s->back && own != 0)
    x = row_step(x, s->aux[i], own, s->loops);
  for (size_t l = 0; l < i; l++) {
    size_t j = s->back ? i - 1 - l : l;
    if (t[j] != 0)
      x = row_step(x, v[j * s->n], t[j], s->loops);
  }
  if (!s->back && own != 0)
    x = row_step(x, s->aux[i], own, s->loops);
  return s->divided ? x / s->roots[i] : x;
}

RWS_TAKES(t, s->k) RWS_REQUIRES(i < s->k)
static bool fit_reaches(const fit_search* s, const double* t, size_t i, int64_t key, bool past)
{
  double left = fit_left(s, t, i, from_ordinal(key));
  return past ? left > s->stored[i] : left >= s->stored[i];
}

/* The ordinal of the least scalar of step i that leaves its row at what is
   stored or more, or with 'past' at more, looked for up to RUN_REACH places
   or so from 'key'. */
RWS_TAKES(t, s->k) RWS_REQUIRES(i < s->k)
static int64_t fit_bound(const fit_search* s, const double* t, size_t i, int64_t key, bool past)
{
  int64_t under = key, over = key;
  if (fit_reaches(s, t, i, key, past)) {
    for (int64_t gap = 1;; gap *= 2) {
      under = over - gap;
      if (!fit_reaches(s, t, i, under, past))
        break;
      if (gap >= RUN_REACH)
        return under;
      over = under;
    }
  } else {
    for (int64_t gap = 1;; gap *= 2) {
      over = under + gap;
      if (fit_reaches(s, t, i, over, past))
        break;
      if (gap >= RUN_REACH)
        return over;
      under = over;
    }
  }

  while (over - under > 1) {
    int64_t middle = under + (over - under) / 2;
    if (fit_reaches(s, t, i, middle, past))
      over = middle;
    else
      under = middle;
  }
  return over;
}

/* The run of scalars of step i that leave its row as stored, as ordinals,
   or the two that it falls between where none does. False if the row says
   nothing. */
RWS_TAKES(t, s->k) RWS_REQUIRES(i < s->k)
static bool fit_run(const fit_search* s, const double* t, size_t i, int64_t* first, int64_t* last)
{
  double center = s->stored[i] * s->roots[i] - s->start[i];
  for (size_t j = 0; j < i; j++)
    center -= t[j] * s->columns[j * s->n + i];
  center /= s->aux[i];
  if (!isfinite(center))
    return false;

  int64_t least = fit_bound(s, t, i, ordinal(center), false);
  int64_t past = fit_bound(s, t, i, least, true);
  *first = least < past ? least : past - 1;
  *last = least < past ? past - 1 : least;
  return true;
}

/* Pins the scalars of the steps from 'from' on, each by its row. One that
   leaves its row as stored stays. Another gives way to the nearest that
   does, and a NaN to the middle of the run. */
RWS_TAKES(t, s->k)
static void fit_pin(const fit_search* s, double* t, size_t from)
{
  for (size_t i = from; i < s->k; i++) {
    bool known = t[i] == t[i];
    int64_t first, last;
    if (s->aux[i] == 0) {
      t[i] = 0;
    } else if (!known || !same_double(fit_left(s, t, i, t[i]), s->stored[i])) {
      if (!fit_run(s, t, i, &first, &last)) {
        t[i] = 0;
        continue;
      }
      int64_t key = known ? ordinal(t[i]) : first + (last - first) / 2;
      t[i] = from_ordinal(key < first ? first : key > last ? last : key);
    }
  }
}

/* The scalars that the first k rows give, from those in 't', and how far
   they are from the sampled ones, or INFINITY if those are of another
   vector: one with more rows of other numbers than are corrected. */
RWS_TAKES(t, s->k)
static double fit_pinned(fit_search* s, double* t)
{
  fit_pin(s, t, 0);
  return fit_distance(s, t, FIT_FOREIGN * (double) (s->n / CORRECTION_SHARE + 1));
}

/* Moves one scalar at a time along its run, by half of it at first and by
   less each time, for as long as that brings the sampled rows nearer than
   'distance'. Returns how far they are then. */
RWS_TAKES(t, s->k)
static double fit_settle(fit_search* s, double* t, double distance)
{
  size_t k = s->k;
  bool moved = true;
  while (moved && distance > 0) {
    moved = false;
    for (size_t j = 0; j < k && distance > 0; j++) {
      int64_t first, last;
      if (s->aux[j] == 0 || !fit_run(s, t, j, &first, &last))
        continue;

      int64_t gap = 1;
      while (gap <= (last - first) / 2)
        gap *= 2;
      for (; gap > 0 && distance > 0; gap /= 2) {
        for (int side = -1; side <= 1; side += 2) {
          int64_t key = ordinal(t[j]) + side * gap;
          if (key < first || key > last)
            continue;
          if (s->steps_left <= 0)
            return distance;

          rws_writer_poll(s->w);
          memcpy(s->tried, t, k * sizeof(double));
          s->tried[j] = from_ordinal(key);
          fit_pin(s, s->tried, j + 1);
          double now = fit_distance(s, s->tried, distance);
          if (now < distance) {
            distance = now;
            memcpy(t, s->tried, k * sizeof(double));
            moved = true;
          }
        }
      }
    }
  }
  return distance;
}

/* Turns the scalars of both loops in 't' into those that the sampled rows
   have, for steps that round as 'loops' do. Sets 'distance' to how far they
   are from the effects and from the residuals, or to INFINITY for a vector
   that they are not of. */
RWS_TAKES(t, 2 * s->k) RWS_TAKES(distance, 2)
static void fit_find(fit_search* s, const fit_trial* f, step_loops loops, double* t, double* distance)
{
  s->loops = loops;
  distance[0] = distance[1] = INFINITY;
  for (int back = 0; back <= (f->residuals != NULL); back++) {
    fit_search_loop(s, f, back);
    double pinned = fit_pinned(s, t);
    if (pinned == INFINITY)
      return;
    distance[back] = fit_settle(s, t, pinned);
    /* what the second loop starts from */
    if (!back)
      fit_distance(s, t, INFINITY);
    t += s->k;
  }
}

/* A loop on every row of 'x'. */
static void fit_every_row(double* x, const fit_trial* f, const double* t, bool back, step_loops loops)
{
  for (size_t first = 0; first < f->n; first += STEP_ROWS) {
    rws_writer_poll(f->w);
    fit_loop(x, &f->m, t, back, first, f->n - first < STEP_ROWS ? f->n : first + STEP_ROWS, loops);
  }
}

/* Notes in 'rows' which elements of 'x' are not what is stored, and returns
   how many, or SIZE_MAX if there are more than 'limit'. */
static size_t fit_wrong(const double* x, const double* stored, size_t n, size_t limit, double* rows)
{
  size_t wrong = 0;
  for (size_t i = 0; i < n; i++) {
    if (same_double(x[i], stored[i]))
      continue;
    if (wrong == limit)
      return SIZE_MAX;
    rows[wrong++] = (double) i;
  }
  return wrong;
}

/*
 * What fit_try() finds, for a BLAS that sums otherwise: see fit_search. The
 * scalars that it left for each way of rounding are in 'tried', and give way
 * to those that this finds. Sets 'fused' to the way that they are of, and
 * notes in 'rows' the elements that they get wrong, 'corrected' of the
 * effects and then of the residuals: rows that the BLAS rounded the other
 * way, or that no sampled row spoke for.
 *
 * The effects have to be there: without them nothing pins the scalars of
 * the first loop, which the residuals start from.
 */
static unsigned fit_solve(
  rws_writer* w,
  fit_trial* f,
  double (*tried)[2 * RWS_QR_MAX_COLUMNS],
  bool* fused,
  size_t* corrected,
  double* rows
) {
  /* a NaN for the first step of both ways: the effects are of another vector */
  if (f->effects == NULL || (tried[0][0] != tried[0][0] && tried[1][0] != tried[1][0]))
    return 0;

  size_t n = f->n, k = f->m.steps;
  if (n > SIZE_MAX / sizeof(double))
    rws_error("rws: internal error: oversized fit vector");
  size_t sampled = sample_rows(n - k, k);
  fit_search s;
  memset(&s, 0, sizeof(s));
  s.w = w;
  size_t vector = n * sizeof(double);
  size_t room = fit_search_layout(&s, NULL, 0, k, sampled);
  if (room > SIZE_MAX - vector)
    rws_error("rws: internal error: oversized fit workspace");
  uint8_t* space = rws_writer_scratch(w, vector + room);
  fit_search_layout(&s, space + vector, room, k, sampled);
  double* x = f->x = (double*) space;
  s.steps_left = FIT_SEARCH_WORK * (double) n;
  fit_sample(&s, f, sampled);
  fit_start(x, n, f->response, f->offset, f->weights);

  /* The way of rounding whose scalars, as the first k rows give them, come
     nearer to the effects goes first. The other one is left out if that
     gets a few rows wrong at most, and the other nearly all: in a fit to
     little more than a mean, the two can be hard to tell apart. */
  step_loops loops[2];
  double pinned[2] = { INFINITY, INFINITY };
  for (int way = 0; way < 2; way++) {
    if (!exact_loops(way, &loops[way]))
      continue;
    s.loops = loops[way];
    fit_search_loop(&s, f, false);
    pinned[way] = fit_pinned(&s, tried[way]);
  }
  int best = pinned[1] <= pinned[0], other = !best;
  if (pinned[best] == INFINITY)
    return 0;

  double distance[2][2];
  fit_find(&s, f, loops[best], tried[best], distance[best]);
  double ulps = DBL_EPSILON * (double) s.n;
  bool certain = (distance[best][0] == 0 && distance[best][1] == 0) ||
    (distance[best][0] < ulps / 64 && pinned[other] > ulps / 8);
  if (!certain && pinned[other] < INFINITY) {
    fit_find(&s, f, loops[other], tried[other], distance[other]);
    if (distance[other][0] < distance[best][0] ||
        (distance[other][0] == distance[best][0] && distance[other][1] < distance[best][1]))
      best = other;
  }

  unsigned found = 0;
  *fused = best;
  for (int back = 0; back < 2 && distance[best][back] < INFINITY; back++) {
    if (back)
      memset(x, 0, k * sizeof(double));
    fit_every_row(x, f, tried[best] + back * k, back, loops[best]);
    if (back && f->weights != NULL)
      fit_unweight(x, n, f->weights);
    size_t wrong = fit_wrong(x, back ? f->residuals : f->effects, n, most_corrections(n), rows);
    if (wrong == SIZE_MAX)
      break;
    corrected[back] = wrong;
    rows += wrong;
    found |= back ? RWS_FIT_HAS_RESIDUALS : RWS_FIT_HAS_EFFECTS;
  }
  return found;
}

static unsigned fit_count(unsigned found)
{
  return (found & RWS_FIT_HAS_EFFECTS ? 1u : 0u) + (found & RWS_FIT_HAS_RESIDUALS ? 1u : 0u);
}

size_t rws_fit_room(const rws_fit* fit)
{
  return 2 * (fit->steps + most_corrections(fit->rows));
}

size_t rws_fit_taken(const rws_fit* fit)
{
  return 2 * fit->steps + fit->corrected[0] + fit->corrected[1];
}

unsigned rws_plan_fit(rws_writer* w, rws_fit* fit, const double* effects, const double* residuals, double* scalars)
{
  size_t n = fit->rows, k = fit->steps;
  SEXP weights = fit->parts[RWS_FIT_WEIGHTS];
  SEXP offset = fit->parts[RWS_FIT_OFFSETS];
  fit_trial f = {
    w,
    { n, k, DATAPTR_RO(fit->parts[RWS_FIT_QR]), DATAPTR_RO(fit->parts[RWS_FIT_AUX]) },
    n,
    fit->parts[RWS_FIT_RESPONSE],
    offset != NULL ? DATAPTR_RO(offset) : NULL,
    weights != NULL ? DATAPTR_RO(weights) : NULL,
    effects,
    residuals,
    rws_writer_scratch(w, n * sizeof(double)),
    0
  };

  fit_start(f.x, n, f.response, f.offset, f.weights);
  double squares = 0;
  for (size_t i = 0; i < n; i++)
    squares += f.x[i] * f.x[i];
  f.tolerance = 16 * (double) n * DBL_EPSILON * sqrt(squares);

  /* The way of rounding whose dot product gives the first step the scalar
     that the effects have goes first: with R's own BLAS it is the one. */
  bool first = true;
  size_t j = 0;
  while (j < k && f.m.aux[j] == 0)
    j++;
  if (effects != NULL && j < k) {
    step_loops loops;
    if (exact_loops(true, &loops)) {
      double t = fit_scalar(f.x, &f.m, j, n, fused_dots());
      first = same_double(row_step(f.x[j], f.m.aux[j], t, loops), effects[j]);
    }
  }

  unsigned wanted = (effects != NULL ? RWS_FIT_HAS_EFFECTS : 0u) | (residuals != NULL ? RWS_FIT_HAS_RESIDUALS : 0u);
  unsigned best = 0;
  double tried[2][2 * RWS_QR_MAX_COLUMNS];
  for (int way = 0; way < 2 && best != wanted; way++) {
    bool fused = way == 0 ? first : !first;
    unsigned found = fit_try(&f, fused, tried[fused]);
    if (fit_count(found) <= fit_count(best))
      continue;

    best = found;
    fit->fused = fused;
    memcpy(scalars, tried[fused], 2 * k * sizeof(double));
  }

  if (best != wanted) {
    bool fused = false;
    size_t corrected[2] = { 0, 0 };
    unsigned found = fit_solve(w, &f, tried, &fused, corrected, scalars + 2 * k);
    if (fit_count(found) > fit_count(best)) {
      best = found;
      fit->fused = fused;
      memcpy(fit->corrected, corrected, sizeof(corrected));
      memcpy(scalars, tried[fused], 2 * k * sizeof(double));
    }
  }
  return best;
}

static size_t varint_size(uint64_t value)
{
  size_t size = 1;
  for (; value >= 0x80; value >>= 7)
    size++;
  return size;
}

static bool fit_has(const rws_fit* fit, int part)
{
  return fit->parts[part] != NULL;
}

/* The elements of a vector to correct, 'fit->corrected[residuals]' of them. */
static const double* fit_corrections(const rws_writer* w, const rws_fit* fit, bool residuals)
{
  return w->fit_scalars + fit->scalars + 2 * fit->steps + (residuals ? fit->corrected[0] : 0);
}

size_t rws_fit_size(const rws_writer* w, const rws_fit* fit, bool residuals)
{
  size_t size = RWS_VARINT_MAX + varint_size(fit->rows) + 1 + varint_size(fit->steps);
  for (int part = 0; part < RWS_FIT_PARTS; part++) {
    if (!fit_has(fit, part))
      continue;
    const rws_fit_place* place = &fit->places[part];
    size += 1;
    for (unsigned i = 0; i < place->depth; i++)
      size += varint_size(place->at[i]);
  }

  size_t count = fit->corrected[residuals];
  const double* rows = fit_corrections(w, fit, residuals);
  if (count > 0)
    size += varint_size(count);
  for (size_t i = 0; i < count; i++)
    size += varint_size((uint64_t) (rows[i] - (i > 0 ? rows[i - 1] : 0))) + sizeof(double);
  return size + (residuals ? 2 : 1) * fit->steps * sizeof(double) + sizeof(uint64_t);
}

void rws_put_fit_place(rws_writer* w, const rws_fit_place* place)
{
  rws_put_u8(w, place->depth);
  for (unsigned i = 0; i < place->depth; i++)
    rws_put_varint(w, place->at[i]);
}

void rws_write_fit(rws_writer* w, const rws_fit* fit, bool residuals, const double* data, size_t n)
{
  uint8_t flags = 0;
  if (fit->fused)
    flags |= RWS_FIT_FUSED;
  if (residuals)
    flags |= RWS_FIT_RESIDUALS;
  if (fit_has(fit, RWS_FIT_WEIGHTS))
    flags |= RWS_FIT_WEIGHTED;
  if (fit_has(fit, RWS_FIT_OFFSETS))
    flags |= RWS_FIT_OFFSET;
  size_t count = fit->corrected[residuals];
  if (count > 0)
    flags |= RWS_FIT_CORRECTED;

  if (w->stats != NULL) {
    w->stats->values[residuals ? RWS_STAT_fit_residuals : RWS_STAT_fit_effects]++;
    w->stats->values[RWS_STAT_fit_corrections] += (double) count;
  }

  rws_add_feature(&w->versions, RWS_VERSION_FIT);
  if (count > 0)
    rws_add_feature(&w->versions, RWS_VERSION_FIT_CORRECTIONS);
  rws_put_varint(w, RWS_FIT_MARKER);
  rws_put_varint(w, n);
  rws_put_u8(w, flags);
  rws_put_varint(w, fit->steps);
  for (int part = 0; part < RWS_FIT_PARTS; part++) {
    if (!fit_has(fit, part))
      continue;
    rws_put_fit_place(w, &fit->places[part]);
  }

  rws_category(w, RWS_STAT_numeric);
  const double* scalars = w->fit_scalars + fit->scalars;
  rws_put_bytes(w, scalars, (residuals ? 2 : 1) * fit->steps * sizeof(double));
  if (count > 0) {
    const double* rows = fit_corrections(w, fit, residuals);
    rws_put_varint(w, count);
    for (size_t i = 0; i < count; i++) {
      size_t row = (size_t) rows[i];
      rws_put_varint(w, row - (i > 0 ? (size_t) rows[i - 1] : 0));
      rws_put_bytes(w, data + row, sizeof(double));
    }
  }
  uint64_t hash = rws_hash_bytes(data, n * sizeof(double));
  rws_put_bytes(w, &hash, sizeof(hash));
}
