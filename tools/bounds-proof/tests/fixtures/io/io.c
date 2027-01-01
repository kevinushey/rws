#include <errno.h>
#include <stdio.h>
#include <unistd.h>

int error_number(void)
{
  errno = 0;
  return errno;
}

int past_error_number(void)
{
  return (&errno)[1]; //!
}

void elements(FILE* file)
{
  int data[4];
  size_t n = fread(data, sizeof(int), 4, file);
  if (n)
    data[n - 1] = 0;
  data[n] = 1; //!
}

void link_size(int fd)
{
  char path[16];
  ssize_t n = readlinkat(fd, "file", path, sizeof(path));
  if (n >= 0) {
    if ((size_t) n < sizeof(path))
      path[n] = 0;
    path[n] = 0; //!
  }
}

void link_error(int fd)
{
  char path[16];
  ssize_t n = readlinkat(fd, "file", path, sizeof(path) - 1);
  path[n] = 0; //!
}
