#!/usr/bin/env bash
# Run from the repository root with R, CMake and clang on PATH.
set -euo pipefail

dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

for flag in -ffast-math -ffinite-math-only; do
  if cc "$flag" -Iinst/include -fsyntax-only src/rws-api.c 2>"$dir/error"; then
    echo "rws compiled with $flag" >&2
    exit 1
  fi
  grep -F 'rws requires IEEE 754' "$dir/error"
done

# The CMake target must be usable even when its parent enables fast-math.
cmake -S . -B "$dir" -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS=-ffast-math -DRWS_BUILD_TESTS=OFF
cmake --build "$dir" --parallel 4

# Link the R interface twice. The second time, supply the filter object
# before the archive so only the decoder's compilation options change.
read -ra includes <<< "$(R CMD config --cppflags)"
clang -fPIC -Iinst/include "${includes[@]}" -c src/init.c -o "$dir/init.o"
clang -fPIC -Iinst/include -O2 -freciprocal-math -c src/rws-filter.c -o "$dir/reciprocal.o"
cd "$dir"
R CMD SHLIB -o rws.so init.o librws.a
Rscript --vanilla - <<'RS'
calls <- getDLLRegisteredRoutines(dyn.load("rws.so"))$.Call
x <- rep(0.3, 10000)
.Call(calls$r_rws_write, x, "decimal.rws", TRUE)
stopifnot(identical(.Call(calls$r_rws_read, "decimal.rws"), x, num.eq = FALSE))
RS

mkdir reciprocal
R CMD SHLIB -o reciprocal/rws.so init.o reciprocal.o librws.a
Rscript --vanilla - <<'RS'
# Clang can replace division with multiplication by the reciprocal.
# If it does, initialization must fail before a file can be read.
dll <- tryCatch(dyn.load("reciprocal/rws.so"), error = conditionMessage)
if (is.character(dll)) {
  stopifnot(grepl("decimal decoding is inexact", dll, fixed = TRUE))
} else {
  calls <- getDLLRegisteredRoutines(dll)$.Call
  x <- .Call(calls$r_rws_read, "decimal.rws")
  stopifnot(identical(x, rep(0.3, 10000), num.eq = FALSE))
}
RS
