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
RWS_TAKES(p, 2)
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
  RWS_BOUND(RWS_ROOM(s) > (unsigned) LENGTH(string));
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

/* Unlike seconds, a year is not limited to where every fourth is a leap
   year. */
static const int* month_starts(int year)
{
  return months[year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)];
}

bool rws_date(SEXP string, rws_day* day)
{
  if (string == NA_STRING) {
    day->year = day->day = NA_INTEGER;
    return true;
  }
  if (LENGTH(string) == 0) {
    day->year = NA_INTEGER;
    day->day = 0;
    return true;
  }
  if (LENGTH(string) != 10 || Rf_getCharCE(string) != CE_NATIVE)
    return false;
  const char* s = CHAR(string);
  RWS_BOUND(RWS_ROOM(s) > (unsigned) LENGTH(string));
  if (s[4] != '-' || s[7] != '-')
    return false;

  int year = pair(s) * 100 + pair(s + 2);
  int month = pair(s + 5), date = pair(s + 8);
  if (year >= RWS_DATE_YEARS || month < 1 || month > 12)
    return false;
  const int* starts = month_starts(year);
  if (date < 1 || date > starts[month] - starts[month - 1])
    return false;
  day->year = year;
  day->day = starts[month - 1] + date - 1;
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
  RWS_BOUND(within == 1460 || day < 365);
  RWS_TRUSTED_BOUND(
    starts[12] == (y == 3 ? 366 : 365),
    "the month table ends with 365 or 366 days, the latter for the last year of the cycle"
  );
  RWS_BOUND(day < starts[12]);
  while (day >= starts[month]) {
    RWS_BOUND(starts[month] < starts[12]);
    RWS_TRUSTED_BOUND(month != 12 || starts[month] == starts[12], "the last entry of the month table has not changed");
    month++;
    RWS_BOUND(month <= 12);
  }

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

/* NULL if there is no such day. The year is one of RWS_DATE_YEARS. */
SEXP rws_date_string(rws_day day)
{
  const int* starts = month_starts(day.year);
  if (day.day < 0 || day.day >= starts[12])
    return NULL;
  int month = 1;
  while (day.day >= starts[month]) {
    RWS_BOUND(starts[month] < starts[12]);
    RWS_TRUSTED_BOUND(month != 12 || starts[month] == starts[12], "the last entry of the month table has not changed");
    month++;
    RWS_BOUND(month <= 12);
  }

  char s[] = "0000-00-00";
  digits(s, day.year / 100);
  digits(s + 2, day.year % 100);
  digits(s + 5, month);
  digits(s + 8, day.day - starts[month - 1] + 1);
  return Rf_mkCharLenCE(s, 10, CE_NATIVE);
}
