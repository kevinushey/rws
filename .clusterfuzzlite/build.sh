#!/bin/bash -eu
#
# Builds the fuzzer for ClusterFuzzLite: see tests/fuzz/unserialize.c and
# "Fuzz the reader" in vignettes/development.Rmd.

R_PREFIX=/opt/R
R_HOME=$R_PREFIX/lib/R

# The bundled Zstandard is instrumented for the sanitizers but not for
# coverage: what is new to the fuzzer there is not new in rws.
echo "src:*/src/rws-zstd.c" > "$WORK/no-coverage.txt"
cflags="$CFLAGS -fsanitize-coverage-ignorelist=$WORK/no-coverage.txt"

# No CMAKE_BUILD_TYPE, so that the flags are only these.
cmake -S "$SRC/rws" -B "$WORK/rws" \
    -DCMAKE_C_COMPILER="$CC" \
    -DCMAKE_C_FLAGS="$cflags" \
    -DR_HOME="$R_HOME" \
    -DRWS_BUILD_TESTS=OFF
cmake --build "$WORK/rws" --target rws --parallel "$(nproc)"

# OSS-Fuzz's flags let a call to an undeclared function through, which
# R's headers make likely: they leave out what is not in R's API.
for source in unserialize mutator; do
    $CC $cflags -Werror=implicit-function-declaration -Werror=int-conversion \
        -c "$SRC/rws/tests/fuzz/$source.c" -o "$WORK/$source.o" \
        -I"$SRC/rws/inst/include" -I"$SRC/rws/src" -I"$R_HOME/include"
done

# The fuzzer finds R in $OUT, where it is copied below. DT_RPATH rather
# than DT_RUNPATH, so that it applies to what R links and loads as well.
$CXX $CXXFLAGS "$WORK/unserialize.o" "$WORK/mutator.o" "$WORK/rws/librws.a" \
    -o "$OUT/unserialize" \
    $LIB_FUZZING_ENGINE \
    -L"$R_HOME/lib" -lR -ldl -lm \
    -Wl,-rpath-link,"$R_HOME/lib" \
    -Wl,--disable-new-dtags \
    -Wl,-rpath,'$ORIGIN/R/lib/R/lib'

# The image the fuzzer runs in has glibc and little else.
rm -rf "$OUT/R"
cp -R "$R_PREFIX" "$OUT/R"
export LD_LIBRARY_PATH="$R_HOME/lib"
ldd "$R_HOME/lib/libR.so" "$R_HOME"/modules/*.so "$R_HOME"/library/*/libs/*.so |
    awk '$2 == "=>" && $3 ~ /^\// { print $3 }' |
    sort -u |
    while read -r library; do
        case "$(basename "$library")" in
        libc.so.* | libm.so.* | libdl.so.* | libpthread.so.* | librt.so.* | libresolv.so.* | ld-linux*)
            ;;
        *)
            if [ ! -e "$OUT/R/lib/R/lib/$(basename "$library")" ]; then
                cp -L "$library" "$OUT/R/lib/R/lib/"
            fi
            ;;
        esac
    done

# Nothing the reader does needs the network.
rm -f "$OUT/R/lib/R/modules/internet.so"

cp "$SRC/rws/tests/fuzz/unserialize.options" "$OUT/"
cp "$SRC/rws/tests/fuzz/unserialize.dict" "$OUT/"

# The format fixtures, the inputs of past findings, inputs that
# unserialize.c must not report, and the inputs of R's bugs that
# r-patches/ fixes (see vignettes/development.Rmd): the fuzzer runs every
# seed first, so a false finding among them fails the run at once.
rm -f "$OUT/unserialize_seed_corpus.zip"
zip -q -j "$OUT/unserialize_seed_corpus.zip" \
    "$SRC/rws/tests/fixtures/v1/"*.rws \
    "$SRC/rws/tests/fixtures/fuzz/"*.rws \
    "$SRC/rws/tests/fixtures/fuzz/accepted/"*.rws \
    "$SRC/rws/.clusterfuzzlite/r-patches/"*.rws
