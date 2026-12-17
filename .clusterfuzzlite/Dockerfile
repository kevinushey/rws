# The image ClusterFuzzLite builds the fuzzer in: see build.sh.
#
# R is built here without sanitizers. rws is what is fuzzed, and R's
# stack check (R_CheckStack(), which rws relies on to stop deep input)
# measures the address of a local variable, which ASan's fake stack
# would move off the stack. It keeps frame pointers, by which ASan finds
# the stack of an allocation: without them, a leak that R allocated stops
# at R's allocator.
#
# The fuzzer runs in a different image, which has none of R's libraries:
# build.sh copies R and what it links into $OUT. Leaving out the optional
# libraries keeps that list short.
FROM gcr.io/oss-fuzz-base/base-builder:ubuntu-24-04

RUN apt-get update && apt-get install -y --no-install-recommends \
        gfortran \
        libbz2-dev \
        libcurl4-openssl-dev \
        liblzma-dev \
        libpcre2-dev \
        libtirpc-dev \
        zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*

# r-patches/ holds fixes that R has made since this version to code that
# rws reaches, as R's own serializer, which rws reads some objects with.
# Without them the fuzzer would report those bugs of R again.
ARG R_VERSION=4.6.2
COPY .clusterfuzzlite/r-patches /tmp/r-patches
RUN curl -fsSL --retry 5 "https://cloud.r-project.org/src/base/R-4/R-$R_VERSION.tar.gz" -o /tmp/R.tar.gz \
    && mkdir /tmp/R \
    && tar -xzf /tmp/R.tar.gz -C /tmp/R --strip-components=1 \
    && cd /tmp/R \
    && for patch in /tmp/r-patches/*.patch; do patch -p1 --forward --no-backup-if-mismatch < "$patch" || exit 1; done \
    && ./configure \
        CC=gcc CFLAGS="-g -O2 -fno-omit-frame-pointer" \
        CXX=g++ CXXFLAGS="-g -O2 -fno-omit-frame-pointer" \
        FC=gfortran FFLAGS="-g -O2" FCFLAGS="-g -O2" \
        CPPFLAGS= LDFLAGS= \
        --prefix=/opt/R \
        --enable-R-shlib \
        --disable-java \
        --with-ICU=no \
        --with-cairo=no \
        --with-jpeglib=no \
        --with-libpng=no \
        --with-libtiff=no \
        --with-readline=no \
        --with-recommended-packages=no \
        --with-tcltk=no \
        --with-x=no \
    && make -j"$(nproc)" \
    && make install \
    && cd / \
    && rm -rf /tmp/R /tmp/R.tar.gz /tmp/r-patches

COPY . $SRC/rws
COPY .clusterfuzzlite/build.sh $SRC/build.sh
WORKDIR $SRC/rws
