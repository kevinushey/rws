
RWS_TAKES(p, rows*columns) double m(const double* p, size_t rows, size_t columns) { double t = 0;
  for (size_t j = 0; j < columns; j++) for (size_t i = 0; i < rows; i++) t += p[j * rows + i]; return t; }
RWS_TAKES(p, n) double u(const double* p, size_t n) { size_t i = 0; double t = 0;
  for (; i + 4 <= n; i += 4) t += p[i] + p[i + 3]; return t; }
RWS_TAKES(p, n*width) void w(uint8_t* p, size_t n, unsigned width) { for (size_t i = 0; i < n; i++) memset(p + i * width, 0, width); }
RWS_TAKES(p, n) double e(const double* p, size_t n) { const double* end = p + n; double t = 0; for (; p != end; p++) t += *p; return t; }
