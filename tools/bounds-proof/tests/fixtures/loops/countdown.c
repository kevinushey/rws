/* Read the last row backwards, starting in any column. The final
   decrement wraps only on the path out of the loop. */
RWS_TAKES(matrix, rows * columns)
RWS_REQUIRES(rows > 0 && k < columns)
double backwards_row(const double* matrix, size_t rows, size_t columns, size_t k)
{
  double value = 0;
  for (size_t j = k + 1; j-- > 0;)
    value += matrix[j * rows + (rows - 1)];
  return value;
}

RWS_TAKES(matrix, rows * columns)
RWS_REQUIRES(rows > 0 && k < columns)
double past_last_row(const double* matrix, size_t rows, size_t columns, size_t k)
{
  double value = 0;
  for (size_t j = k + 1; j-- > 0;)
    value += matrix[j * rows + rows]; //!
  return value;
}
