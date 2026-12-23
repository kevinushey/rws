#!/usr/bin/env bash
# Run from the repository root with R, CMake, GCC and clang on PATH.
# On macOS, set GCC to a versioned executable such as gcc-16.
set -euo pipefail

dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

# GCC exposes individual macros for reciprocal math and signed zeros.
for flag in -ffast-math -ffinite-math-only -freciprocal-math -fno-signed-zeros; do
  if "${GCC:-gcc}" "$flag" -Iinst/include -fsyntax-only src/rws-api.c 2>"$dir/error"; then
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
helper="$PWD/tests/suite/helper.R"
exports="$PWD/tests/embed/check-exports.cmake"
cd "$dir"
R CMD SHLIB -o rws.so init.o librws.a

# What links the static library does not export the library's symbols.
cmake -DNM=nm -DLIBRARY=rws.so -DEXPECTED=R_init_rws -P "$exports"
Rscript --vanilla - "$helper" <<'RS'
source(commandArgs(TRUE)[1])
calls <- getDLLRegisteredRoutines(dyn.load("rws.so"))$.Call
set.seed(1)
x <- list(rep(0.3, 10000), c(0.3, sample.int(9L, 9999L, TRUE) / 10, 0.3))
saveRDS(x, "expected.rds")
.Call(calls$r_rws_write, x, "decimal.rws", TRUE, TRUE)
# The constant block decodes just one element. The second must exercise
# the vector loop and a scalar tail, with 3 / 10 in both.
blocks <- written_blocks(readBin("decimal.rws", "raw", file.size("decimal.rws")))
packed <- blocks[blocks$filter == "pack", ]
stopifnot(
  identical(packed$size, 8 * lengths(x)),
  all(packed$exponent == 1), all(packed$special == 0),
  packed$bits[1] == 0, packed$bits[2] > 0
)
stopifnot(identical(.Call(calls$r_rws_read, "decimal.rws", TRUE), x, num.eq = FALSE))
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
  x <- .Call(calls$r_rws_read, "decimal.rws", TRUE)
  stopifnot(identical(x, readRDS("expected.rds"), num.eq = FALSE))
}
RS
