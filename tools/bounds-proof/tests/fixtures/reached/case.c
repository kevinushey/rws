#include <stddef.h>

static int table[4];

static int inside(size_t i)
{
  return table[i];
}

static int handed(size_t i)
{
  return table[i + 1];
}

static int apart(size_t i)
{
  return table[i + 2];
}

static int call(int (*read)(size_t), size_t i)
{
  return read(i);
}

int start(size_t i)
{
  return inside(i) + call(handed, i);
}

int other(size_t i)
{
  return apart(i);
}
