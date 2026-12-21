#include "rws-internal.h"

/*
 * Fixed-width ASCII wall-clock times. Use the Unix epoch as an arithmetic
 * origin only. Between the limits of a signed 32-bit second count, every
 * fourth year is a leap year, including 2000. Start a cycle on 1901-01-01
 * so that the extra day always falls in its last year.
 */
#define EPOCH_DAYS (69 * 365 + 17)

static const int months[2][13] = {
  { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365 },
  { 0, 31, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335, 366 }
};

/* An invalid pair must be outside the range of every field. */
static int pair(const char* p)
{
  unsigned a = p[0] - '0', b = p[1] - '0';
  return a <= 9 && b <= 9 ? (int) (a * 10 + b) : 10000;
}

bool rws_timestamp(SEXP string, int* seconds)
{
  if (string == NA_STRING) {
    *seconds = NA_INTEGER;
    return true;
  }
  if (LENGTH(string) != 19 || Rf_getCharCE(string) != CE_NATIVE)
    return false;
  const char* s = CHAR(string);
  if (s[4] != '-' || s[7] != '-' || s[10] != ' ' || s[13] != ':' || s[16] != ':')
    return false;

  int year = pair(s) * 100 + pair(s + 2);
  int month = pair(s + 5), day = pair(s + 8);
  int hour = pair(s + 11), minute = pair(s + 14), second = pair(s + 17);
  if (year < 1901 || year > 2038 || month < 1 || month > 12 || hour > 23 || minute > 59 || second > 59)
    return false;
  const int* starts = months[year % 4 == 0];
  if (day < 1 || day > starts[month] - starts[month - 1])
    return false;

  int y = year - 1901;
  int days = y * 365 + y / 4 + starts[month - 1] + day - 1;
  int64_t value = (days - EPOCH_DAYS) * INT64_C(86400) + hour * 3600 + minute * 60 + second;
  if (value <= INT32_MIN || value > INT32_MAX)
    return false;
  *seconds = (int) value;
  return true;
}

static void digits(char* p, int value)
{
  p[0] = '0' + value / 10;
  p[1] = '0' + value % 10;
}

SEXP rws_timestamp_string(int seconds)
{
  if (seconds == NA_INTEGER)
    return NA_STRING;
  int64_t total = EPOCH_DAYS * INT64_C(86400) + seconds;
  int days = (int) (total / 86400);
  int time = (int) (total % 86400);
  int within = days % 1461;
  int y = within == 1460 ? 3 : within / 365;
  int year = 1901 + (days / 1461) * 4 + y;
  int day = within - y * 365;
  const int* starts = months[y == 3];
  int month = 1;
  while (day >= starts[month])
    month++;

  char s[] = "0000-00-00 00:00:00";
  digits(s, year / 100);
  digits(s + 2, year % 100);
  digits(s + 5, month);
  digits(s + 8, day - starts[month - 1] + 1);
  digits(s + 11, time / 3600);
  digits(s + 14, time / 60 % 60);
  digits(s + 17, time % 60);
  return Rf_mkCharLenCE(s, 19, CE_NATIVE);
}
