#include "rws-internal.h"

/*
 * Strings that spell whole numbers of up to RWS_DIGITS_MAX digits, all with
 * the same ASCII text before and after them. A number has at least
 * 'width' digits, zeros in front of it making up for those it lacks, and
 * more only without a zero in front. That leaves one spelling per number.
 */

static bool is_digit(char c)
{
  return c >= '0' && c <= '9';
}

bool rws_digits_value(const rws_digits* shape, SEXP string, unsigned* length, uint64_t* value)
{
  int n = LENGTH(string) - (int) (shape->prefix + shape->suffix);
  if (n < 1 || n > RWS_DIGITS_MAX || Rf_getCharCE(string) != CE_NATIVE)
    return false;

  const char* s = CHAR(string);
  RWS_GHOST(unsigned whole = (unsigned) n + shape->prefix + shape->suffix;)
  RWS_BOUND(whole == (unsigned) LENGTH(string));
  RWS_BOUND(RWS_ROOM(s) > whole);
  if (memcmp(s, shape->affix, shape->prefix) != 0 ||
      memcmp(s + shape->prefix + n, shape->affix + shape->prefix, shape->suffix) != 0)
    return false;

  s += shape->prefix;
  uint64_t total = 0;
  for (int i = 0; i < n; i++) {
    if (!is_digit(s[i]))
      return false;
    total = total * 10 + (uint64_t) (s[i] - '0');
  }
  *length = (unsigned) n;
  *value = total;
  return true;
}

/* What 32 of the 'n' strings share, and whether the numbers between take
   more than an int. Digits next to the numbers belong to them: "1" starts
   both "17" and "102". Most columns of text are turned away here. */
bool rws_digits_shape(const SEXP* strings, R_xlen_t n, rws_digits* shape, bool* wide)
{
  const char* first = NULL;
  size_t size = 0, prefix = 0, suffix = 0;
  for (unsigned i = 0; i < 32; i++) {
    RWS_BOUND(i * n <= 31 * n);
    SEXP string = strings[i * n / 32];
    if (string == NA_STRING)
      continue;

    const char* s = CHAR(string);
    size_t length = (size_t) LENGTH(string);
    RWS_BOUND(RWS_ROOM(s) > length);
    if (length > 2 * RWS_DIGITS_AFFIX_MAX + RWS_DIGITS_MAX)
      return false;
    if (first == NULL) {
      first = s;
      size = prefix = suffix = length;
      continue;
    }

    size_t j = 0;
    while (j < prefix && j < length && s[j] == first[j])
      j++;
    prefix = j;
    for (j = 0; j < suffix && j < length && s[length - 1 - j] == first[size - 1 - j]; )
      j++;
    suffix = j;
  }

  /* 'prefix' is all of 'first' if every string is the same */
  if (first == NULL || prefix == size)
    return false;
  while (prefix > 0 && is_digit(first[prefix - 1]))
    prefix--;
  while (suffix > 0 && is_digit(first[size - suffix]))
    suffix--;
  if (prefix > RWS_DIGITS_AFFIX_MAX || suffix > RWS_DIGITS_AFFIX_MAX || prefix + suffix >= size)
    return false;

  shape->prefix = (unsigned) prefix;
  shape->suffix = (unsigned) suffix;
  memcpy(shape->affix, first, prefix);
  memcpy(shape->affix + prefix, first + size - suffix, suffix);
  for (size_t j = 0; j < prefix + suffix; j++) {
    if ((unsigned char) shape->affix[j] > 127)
      return false;
  }

  *wide = false;
  for (unsigned i = 0; i < 32; i++) {
    RWS_BOUND(i * n <= 31 * n);
    SEXP string = strings[i * n / 32];
    unsigned length;
    uint64_t value;
    if (string == NA_STRING)
      continue;
    if (!rws_digits_value(shape, string, &length, &value))
      return false;
    *wide |= value > INT32_MAX;
  }
  return true;
}

SEXP rws_digits_string(const rws_digits* shape, uint64_t value)
{
  char s[2 * RWS_DIGITS_AFFIX_MAX + RWS_DIGITS_MAX];
  char* end = s + RWS_DIGITS_AFFIX_MAX + RWS_DIGITS_MAX;
  char* start = end;
  RWS_GHOST(size_t used = 0;)
  do {
    RWS_BOUND(RWS_ROOM(start) == RWS_DIGITS_AFFIX_MAX + used);
    RWS_BOUND(used < RWS_DIGITS_MAX);
    *--start = (char) ('0' + value % 10);
    value /= 10;
    RWS_GHOST(used++;)
    RWS_BOUND(end - start == (ptrdiff_t) used);
    RWS_TRUSTED_BOUND(
      used < RWS_DIGITS_MAX || value == 0,
      "the value starts below 10^15 and each digit divides it by ten"
    );
  } while (value != 0 || end - start < (int) shape->width);

  start -= shape->prefix;
  memcpy(start, shape->affix, shape->prefix);
  memcpy(end, shape->affix + shape->prefix, shape->suffix);
  return Rf_mkCharLenCE(start, (int) (end - start) + (int) shape->suffix, CE_NATIVE);
}
