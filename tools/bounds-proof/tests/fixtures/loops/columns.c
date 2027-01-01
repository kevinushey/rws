/* A short last block and four columns at a time, as in add_columns(). */
RWS_TAKES(x, (k - 1) * stride + n)
RWS_REQUIRES(k >= 1 && k <= 256 && n <= stride)
double blocks(const double* x, size_t stride, size_t n, size_t k)
{
  double result = 0;
  for (size_t first = 0; first < n; first += 1024) {
    size_t rows = n - first < 1024 ? n - first : 1024;
    size_t j = 0;
    for (; j + 4 <= k; j += 4) {
      const double* col = x + j * stride + first;
      const double* b = col + stride;
      const double* c = b + stride;
      const double* d = c + stride;
      for (size_t i = 0; i < rows; i++)
        result += col[i] + b[i] + c[i] + d[i];
    }
    for (; j < k; j++) {
      for (size_t i = 0; i < rows; i++)
        result += x[j * stride + first + i];
    }
  }
  return result;
}

RWS_TAKES(x, (k - 1) * stride + n)
RWS_REQUIRES(k >= 1 && k <= 256 && n <= stride)
double past_column(const double* x, size_t stride, size_t n, size_t k)
{
  return x[(k - 1) * stride + n]; //!
}
