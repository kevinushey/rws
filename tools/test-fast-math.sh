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

# Clang has no macro for these either, and no check at initialization
# covers what they do to the steps of a QR replay.
clang -fPIC -Iinst/include -O2 -fassociative-math -fno-signed-zeros -fno-trapping-math \
  -c src/rws-qr.c -o "$dir/regrouped.o"
# nor what they do to the vectors that are computed from a glm() fit
clang -fPIC -Iinst/include -O2 -fassociative-math -fno-signed-zeros -fno-trapping-math \
  -c src/rws-glm.c -o "$dir/regrouped-glm.o"
clang -fPIC -Iinst/include -O2 -fassociative-math -fno-signed-zeros -fno-trapping-math \
  -c src/rws-exp.c -o "$dir/regrouped-exp.o"
# nor what they do to the logarithms that columns are predicted with
clang -fPIC -Iinst/include -O2 -fassociative-math -fno-signed-zeros -fno-trapping-math \
  -c src/rws-log.c -o "$dir/regrouped-log.o"

# Nor for a quotient taken as a product with the reciprocal, which is not
# what sweep() took from a column before a matrix product.
clang -fPIC -Iinst/include -O2 -freciprocal-math -c src/rws-qr.c -o "$dir/quotients.o"
helper="$PWD/tests/suite/helper.R"
fixtures="$PWD/tests/fixtures/values.R"
exports="$PWD/tests/embed/check-exports.cmake"
cd "$dir"
R CMD SHLIB -o rws.so init.o librws.a

# What links the static library does not export the library's symbols.
cmake -DNM=nm -DLIBRARY=rws.so -DEXPECTED=R_init_rws -P "$exports"
Rscript --vanilla - "$helper" "$fixtures" <<'RS'
for (file in commandArgs(TRUE))
  source(file)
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

# Floats that a reader divides whole numbers by a power of ten for.
lattice <- fixture_float32_lattice()
saveRDS(lattice, "lattice.rds")
.Call(calls$r_rws_write, lattice, "lattice.rws", TRUE, TRUE)
bytes <- readBin("lattice.rws", "raw", file.size("lattice.rws"))
stopifnot(has_feature(bytes, "float32_lattice"))
stopifnot(identical(.Call(calls$r_rws_read, "lattice.rws", TRUE), lattice, num.eq = FALSE))

# A QR matrix that R's arithmetic computed, so that every BLAS gives the
# same one. Its last column takes four steps, which are the ones that go
# through one loop together.
fit <- fixture_qr()$weighted
saveRDS(fit, "qr.rds")
.Call(calls$r_rws_write, fit, "qr.rws", "compact", TRUE)
bytes <- readBin("qr.rws", "raw", file.size("qr.rws"))
stopifnot(ncol(fit) == 5, all_replayed(bytes, nrow(fit), ncol(fit)))
stopifnot(identical(.Call(calls$r_rws_read, "qr.rws", TRUE), fit, num.eq = FALSE))

# Fits whose vectors a reader computes: with the links that only divide,
# from R's arithmetic, and with those that take an exponential, as
# glm.fit() computed them here.
fits <- c(fixture_glm(), fixture_glm_native())
saveRDS(fits, "glm.rds")
.Call(calls$r_rws_write, fits, "glm.rws", "compact", TRUE)
bytes <- readBin("glm.rws", "raw", file.size("glm.rws"))
stopifnot(has_feature(bytes, "glm"), has_feature(bytes, "column_order"))
stopifnot(identical(.Call(calls$r_rws_read, "glm.rws", TRUE), fits, num.eq = FALSE))
records <- .Call(calls$r_rws_compact_trials, fits)[paste0("glm_", c("product", "weights", "fitted", "residuals", "corrections"))]
stopifnot(records[1:4] > 0)
saveRDS(records, "glm-records.rds")

# Matrix products that R's arithmetic computed, one of them of columns
# that were divided by a scale.
products <- fixture_products()
saveRDS(products, "products.rds")
.Call(calls$r_rws_write, products, "products.rws", "compact", TRUE)
bytes <- readBin("products.rws", "raw", file.size("products.rws"))
stopifnot(has_feature(bytes, "products"))
stopifnot(identical(.Call(calls$r_rws_read, "products.rws", TRUE), products, num.eq = FALSE))

# Logarithms, as this C library gives them.
logarithms <- c(fixture_logarithm_keys(), fixture_logarithms_native())
saveRDS(logarithms, "logarithms.rds")
arguments <- c(seq_len(1e5) / 100, 1 + (-5e4:5e4) / 2^36, 2^(-1022:1023))
saveRDS(lapply(1:4, function(i) .Call(calls$r_rws_logarithms, arguments, i)), "computed.rds")
.Call(calls$r_rws_write, logarithms, "logarithms.rws", "compact", TRUE)
bytes <- readBin("logarithms.rws", "raw", file.size("logarithms.rws"))
stopifnot(has_feature(bytes, "logarithms"))
stopifnot(identical(.Call(calls$r_rws_read, "logarithms.rws", TRUE), logarithms, num.eq = FALSE))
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
  x <- .Call(calls$r_rws_read, "lattice.rws", TRUE)
  stopifnot(identical(x, readRDS("lattice.rds"), num.eq = FALSE))
}
RS

mkdir regrouped
R CMD SHLIB -o regrouped/rws.so init.o regrouped.o regrouped-glm.o regrouped-exp.o regrouped-log.o librws.a
Rscript --vanilla - "$helper" "$fixtures" <<'RS'
# Clang may regroup the sums and products of rws-qr.c. The file turns that
# off for itself, so a replayed matrix comes back to the bit: the one that
# the build above wrote, and the one that this build writes, which is
# replayed as well.
source(commandArgs(TRUE)[1])
calls <- getDLLRegisteredRoutines(dyn.load("regrouped/rws.so"))$.Call
fit <- readRDS("qr.rds")
stopifnot(identical(.Call(calls$r_rws_read, "qr.rws", TRUE), fit, num.eq = FALSE))
.Call(calls$r_rws_write, fit, "regrouped.rws", "compact", TRUE)
bytes <- readBin("regrouped.rws", "raw", file.size("regrouped.rws"))
stopifnot(all_replayed(bytes, nrow(fit), ncol(fit)))
stopifnot(identical(.Call(calls$r_rws_read, "regrouped.rws", TRUE), fit, num.eq = FALSE))

# rws-glm.c and rws-exp.c turn the regrouping off as well: the vectors of
# the fits come back to the bit, and this build computes the same ones
# with as many corrections. The fits are made again, as a file of R's has
# a copy of a vector for each list that shared it.
source(commandArgs(TRUE)[2])
fits <- c(fixture_glm(), fixture_glm_native())
stopifnot(identical(fits, readRDS("glm.rds"), num.eq = FALSE))
records <- readRDS("glm-records.rds")
stopifnot(identical(.Call(calls$r_rws_read, "glm.rws", TRUE), fits, num.eq = FALSE))
stopifnot(identical(.Call(calls$r_rws_compact_trials, fits)[names(records)], records))
.Call(calls$r_rws_write, fits, "regrouped-glm.rws", "compact", TRUE)
stopifnot(identical(.Call(calls$r_rws_read, "regrouped-glm.rws", TRUE), fits, num.eq = FALSE))

# So does rws-log.c, which gives the same logarithms in both builds.
arguments <- c(seq_len(1e5) / 100, 1 + (-5e4:5e4) / 2^36, 2^(-1022:1023))
computed <- lapply(1:4, function(i) .Call(calls$r_rws_logarithms, arguments, i))
stopifnot(identical(computed, readRDS("computed.rds"), num.eq = FALSE))
logarithms <- readRDS("logarithms.rds")
stopifnot(identical(.Call(calls$r_rws_read, "logarithms.rws", TRUE), logarithms, num.eq = FALSE))
.Call(calls$r_rws_write, logarithms, "regrouped-logarithms.rws", "compact", TRUE)
bytes <- readBin("regrouped-logarithms.rws", "raw", file.size("regrouped-logarithms.rws"))
stopifnot(has_feature(bytes, "logarithms"))
stopifnot(identical(.Call(calls$r_rws_read, "regrouped-logarithms.rws", TRUE), logarithms, num.eq = FALSE))
RS

mkdir quotients
R CMD SHLIB -o quotients/rws.so init.o quotients.o librws.a
Rscript --vanilla - "$helper" <<'RS'
# Clang can divide the columns of a product by multiplying. If it does,
# the build refuses the products of the build above, and not because their
# hashes differ once they are computed; and it writes none of its own.
source(commandArgs(TRUE)[1])
calls <- getDLLRegisteredRoutines(dyn.load("quotients/rws.so"))$.Call
products <- readRDS("products.rds")
read <- tryCatch(.Call(calls$r_rws_read, "products.rws", TRUE), error = conditionMessage)
exact <- !is.character(read)
if (exact) {
  stopifnot(identical(read, products, num.eq = FALSE))
} else {
  stopifnot(grepl("numbers in a form that cannot be read exactly", read, fixed = TRUE))
}

.Call(calls$r_rws_write, products, "quotients.rws", "compact", TRUE)
bytes <- readBin("quotients.rws", "raw", file.size("quotients.rws"))
stopifnot(identical(has_feature(bytes, "products"), exact))
stopifnot(identical(.Call(calls$r_rws_read, "quotients.rws", TRUE), products, num.eq = FALSE))
cat("divided columns are", if (exact) "exact" else "refused", "\n")
RS
