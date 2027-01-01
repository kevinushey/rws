test_that("objects round-trip when compressed", {
  expect_compressed_roundtrip(NULL)
  expect_compressed_roundtrip(c(TRUE, FALSE, NA))
  expect_compressed_roundtrip(c(1L, NA, -5L))
  expect_compressed_roundtrip(c(1.5, NA, NaN, Inf, -Inf, 0))
  expect_compressed_roundtrip(complex(real = 1:3, imaginary = c(NA, 0, -1)))
  expect_compressed_roundtrip(as.raw(0:255))
  expect_compressed_roundtrip(c("a", NA, "", "a"))
  expect_compressed_roundtrip(list(1, "a", NULL, list(TRUE, list())))
  expect_compressed_roundtrip(quote(f(x, y = 1)))
  expect_compressed_roundtrip(sourceless_fn())
  expect_compressed_roundtrip(mtcars)
  expect_compressed_roundtrip(iris)
  expect_compressed_roundtrip(1:10)
  expect_compressed_roundtrip(sum)
})

test_that("vectors of any length round-trip when compressed", {
  # around the size at which a payload gets blocks of its own, the size at
  # which each byte of a double gets a frame of its own, and around one
  # block and several
  sizes <- c(4096, 8192, 2^18, 3 * 2^18)

  for (size in sizes) {
    for (offset in c(-1, 0, 1, 7)) {
      n <- size / 8 + offset
      expect_compressed_roundtrip(seq_len(n) / 7)

      n <- size / 4 + offset
      expect_compressed_roundtrip(seq_len(n) %% 100L)
      expect_compressed_roundtrip(seq_len(n) %% 3L == 0L)

      n <- size / 16 + offset
      expect_compressed_roundtrip(complex(real = seq_len(n), imaginary = -seq_len(n) / 3))

      n <- size + offset
      expect_compressed_roundtrip(as.raw(seq_len(n) %% 251L))
    }
  }
})

test_that("bytes are shuffled the same however many elements there are, and wherever", {
  guard <- as.raw(0xa5)

  for (width in c(4L, 8L)) {
    # no elements, fewer than the sixteen that vector code takes at a
    # time, whole groups of sixteen, and groups with elements left over
    for (count in c(0:33, 47:49, 64L, 255:257)) {
      # an element is a column, and shuffling writes the rows out
      elements <- matrix(random_raw(count * width), nrow = width)
      plain <- as.vector(elements)
      shuffled <- as.vector(t(elements))

      # every alignment of what is read and of what is written, both the
      # same as each other and not
      for (source_offset in 0:15) {
        for (dest_offset in c(source_offset, 15L - source_offset)) {
          before <- rep(guard, dest_offset)
          after <- rep(guard, 16L)

          expect_identical(
            shuffle_bytes(plain, width, FALSE, source_offset, dest_offset),
            c(before, shuffled, after)
          )
          expect_identical(
            shuffle_bytes(shuffled, width, TRUE, source_offset, dest_offset),
            c(before, plain, after)
          )
        }
      }
    }
  }
})

test_that("shuffling, packing and unpacking refuse widths and offsets that reach past their bytes", {
  bytes <- random_raw(64L)

  for (unshuffle in c(FALSE, TRUE)) {
    for (width in c(0L, 1L, 2L, 16L))
      expect_error(shuffle_bytes(bytes, width, unshuffle), "internal error")

    # shuffle_bytes() would fail in raw() first
    expect_error(.Call(rws:::r_rws_shuffle, bytes, -1L, 0L, 4L, unshuffle), "'source_offset' must be a count")
    expect_error(.Call(rws:::r_rws_shuffle, bytes, 65L, 0L, 4L, unshuffle), "past the end")

    for (offset in c(-1L, NA_integer_))
      expect_error(shuffle_bytes(bytes, 4L, unshuffle, dest_offset = offset), "'dest_offset' must be a count")
  }

  x <- 1:100
  expect_error(pack_integers(x, -1L), "'dest_offset' must be a count")
  expect_error(unpack_integers(pack_integers(x), x, -1L), "'source_offset' must be a count")
})

test_that("data that does not compress round-trips", {
  expect_compressed_roundtrip(random_raw(4095))
  expect_compressed_roundtrip(random_raw(2^18))
  expect_compressed_roundtrip(random_raw(1e6))
  expect_compressed_roundtrip(runif(1e5))
  expect_compressed_roundtrip(list(runif(600), random_raw(5000), runif(3)))
})

test_that("long strings round-trip when compressed", {
  expect_compressed_roundtrip(strrep("ab", 5e5))
  expect_compressed_roundtrip(c(strrep("a", 2^18), strrep("b", 2^18 + 1), "c"))
  expect_compressed_roundtrip(rawToChar(as.raw(sample(97:122, 6e5, replace = TRUE))))
})

test_that("compression makes compressible data smaller", {
  expect_lt(compression_ratio(integer(1e5)), 0.001)
  expect_lt(compression_ratio(numeric(1e5)), 0.001)
  expect_lt(compression_ratio(runif(1e5)), 1)
  expect_lt(compression_ratio(rep(c("alpha", "beta", "gamma"), 1e4)), 0.1)
  expect_lt(compression_ratio(lapply(1:2000, function(i) c(i, i + 1))), 0.5)
})

test_that("values from a narrow range are packed into bits", {
  n <- 2e5

  # one bit for each element, two if there are missing values
  expect_lt(compression_ratio(sample(c(TRUE, FALSE), n, replace = TRUE)), 1.01 / 32)
  expect_lt(compression_ratio(sample(c(TRUE, FALSE, NA), n, replace = TRUE)), 1.01 * 2 / 32)

  # four bits for 12 levels, and for 15 levels and NA
  expect_lt(compression_ratio(sample.int(12L, n, replace = TRUE)), 1.01 * 4 / 32)
  expect_lt(compression_ratio(sample(c(1:15, NA), n, replace = TRUE)), 1.01 * 4 / 32)
  expect_gt(compression_ratio(sample(c(1:16, NA), n, replace = TRUE)), 4 / 32)

  # the range matters, and not how far it is from zero
  expect_lt(compression_ratio(sample(1990:2025, n, replace = TRUE)), 1.01 * 6 / 32)
  expect_lt(compression_ratio(-sample(10^9 + 0:3, n, replace = TRUE)), 1.01 * 2 / 32)
})

test_that("doubles that are whole numbers or short decimals are packed", {
  n <- 2e5

  expect_lt(compression_ratio(as.numeric(sample.int(1000L, n, replace = TRUE))), 1.01 * 10 / 64)
  expect_lt(compression_ratio(sample(c(0, 1, NA), n, replace = TRUE)), 1.01 * 2 / 64)

  dates <- as.Date("2020-01-01") + sample.int(2000L, n, replace = TRUE)
  expect_lt(compression_ratio(dates), 1.02 * 11 / 64)

  times <- as.POSIXct("2026-01-01", tz = "UTC") + sample.int(86400L * 30L, n, replace = TRUE)
  expect_lt(compression_ratio(times), 1.02 * 22 / 64)

  # nothing to pack
  expect_gt(compression_ratio(rnorm(n)), 0.85)

  skip_if_not(packs_decimals(), "a build that packs decimals")

  # hundredths between 0 and 163.83 take 14 bits
  hundredths <- sample.int(16384L, n, replace = TRUE) / 100
  expect_lt(compression_ratio(hundredths), 1.01 * 14 / 64)
  expect_lt(compression_ratio(round(runif(n, 0, 5), 1)), 1.01 * 6 / 64)
  # the two parts of a complex number are packed as one range, here of
  # tenths from 5 to 80
  halves <- complex(real = sample.int(8L, n, TRUE), imaginary = sample.int(8L, n, TRUE) / 2)
  expect_lt(compression_ratio(halves), 1.01 * 7 / 64)
})

test_that("packed tenths distinguish division from multiplication by a reciprocal", {
  skip_if_not(packs_decimals())
  # 3 / 10 and 3 * 0.1 differ by one bit. Exercise both a constant
  # block and the vector loop with a scalar tail.
  expect_compressed_roundtrip(rep(0.3, 10000))
  set.seed(1)
  expect_compressed_roundtrip(sample.int(9L, 10001L, TRUE) / 10)
})

test_that("packing does not make sorted values or runs larger", {
  n <- 2e5
  sorted <- sort(sample.int(n %/% 10L, n, replace = TRUE))
  expect_lt(compression_ratio(sorted), 0.1)
  expect_lt(compression_ratio(as.numeric(sorted)), 0.1)

  runs <- rep(sample.int(1000L, n / 100, replace = TRUE), each = 100)
  expect_lt(compression_ratio(runs), 0.03)
  expect_lt(compression_ratio(rep(c(TRUE, FALSE, NA), each = 1000, length.out = n)), 0.005)
})

test_that("packed integers and logical values round-trip", {
  n <- 5000
  max <- .Machine$integer.max

  expect_compressed_roundtrip(rep(NA, n))
  expect_compressed_roundtrip(rep(NA_integer_, n))
  expect_compressed_roundtrip(rep(TRUE, n))
  expect_compressed_roundtrip(rep(-7L, n))
  expect_compressed_roundtrip(rep(max, n))
  expect_compressed_roundtrip(rep(-max, n))
  expect_compressed_roundtrip(rep_len(c(TRUE, NA), n))
  expect_compressed_roundtrip(rep_len(c(NA, 5L), n))
  expect_compressed_roundtrip(rep_len(c(max, -max), n))
  expect_compressed_roundtrip(rep_len(c(max, -max, NA), n))
  expect_compressed_roundtrip(rep_len(c(max, 0L, NA), n))
  expect_compressed_roundtrip(rep_len(c(-max, 0L, NA), n))
  expect_compressed_roundtrip(rep_len(c(-max, -max + 1L), n))
  expect_compressed_roundtrip(rep_len(c(max - 1L, max, NA), n))

  # every number of bits, with and without a missing value
  for (bits in 1:31) {
    top <- if (bits == 31) max else bitwShiftL(1L, bits) - 1L
    x <- c(0L, top, sample.int(top, n, replace = TRUE))
    expect_compressed_roundtrip(x)
    expect_compressed_roundtrip(x - top %/% 2L)
    expect_compressed_roundtrip(c(x, NA))
    expect_compressed_roundtrip(c(NA, x[-1]))
  }

  # blocks that each have a range of their own
  x <- c(sample.int(3L, 70000, TRUE), sample.int(10^6, 70000, TRUE), rep(NA, 70000), -sample.int(50L, 70001, TRUE))
  expect_compressed_roundtrip(x)
  expect_compressed_roundtrip(factor(sample(letters, 1e5, replace = TRUE)))
})

test_that("packed doubles round-trip bit for bit", {
  n <- 5000
  quiet_na <- NA_real_ + 1
  specials <- list(NA_real_, quiet_na, NaN, -NaN, Inf, -Inf, -0, pi, .Machine$double.xmin, 5e-324)

  expect_compressed_roundtrip(rep(NA_real_, n))
  expect_compressed_roundtrip(rep(-0, n))
  expect_compressed_roundtrip(rep(1e300, n))
  expect_compressed_roundtrip(rep(0.1 + 0.2, n))

  bases <- list(
    as.numeric(sample.int(100L, n, replace = TRUE)),
    sample.int(1000L, n, replace = TRUE) / 100,
    round(rnorm(n, 0, 1000), 3),
    round(rnorm(n), 9),
    sample(c(1, 0.5, 0.25, 0.125, 0.0625), n, replace = TRUE),
    2^53 - sample.int(1000L, n, replace = TRUE),
    -2^53 + sample.int(1000L, n, replace = TRUE),
    2^53 + 2 * sample.int(1000L, n, replace = TRUE),
    2^52 + 1 + 2 * sample.int(1000L, n, replace = TRUE),
    -2^52 - 1 - 2 * sample.int(1000L, n, replace = TRUE),
    2^31 * sample.int(1000L, n, replace = TRUE),
    sample(c(0, 4294967294, 4294967295, 4294967296), n, replace = TRUE),
    (2^53 - 1) / 10 - sample.int(100L, n, replace = TRUE) / 10
  )

  for (base in bases) {
    expect_compressed_roundtrip(base)

    # with one, two, three and four kinds of element kept as they are
    for (k in 1:4) {
      x <- base
      for (special in sample(specials, k))
        x[sample.int(n, 20)] <- special
      expect_compressed_roundtrip(x)
    }
  }

  # elements that need more decimal places than those before them
  expect_compressed_roundtrip(c(rep(1, n), 0.5, rep(2, n), 0.25, 0.123456789))
  expect_compressed_roundtrip(c(9e15, rep(1, n), 0.5))
  expect_compressed_roundtrip(c(4e6, rep(1, n), 0.001, 0.0001))

  expect_compressed_roundtrip(as.Date("2020-01-01") + sample.int(2000L, 1e5, replace = TRUE))
  expect_compressed_roundtrip(complex(real = sample.int(8L, n, TRUE), imaginary = c(NA, sample.int(8L, n - 1, TRUE) / 2)))
  expect_compressed_roundtrip(c(round(rnorm(70000), 2), rnorm(70000), rep(NA_real_, 70000), seq_len(70001)))
})

test_that("doubles are packed alike wherever in a block the odd element is", {
  # The first elements of a block are planned one by one, and those after
  # them a run at a time and two together, for as long as each is what the
  # plan has come to: see plan_doubles(). So the element that is not is
  # put among the first, on either side of where a run begins, in each
  # half of a pair, and last, where in a block of an odd length it has no
  # other to make a pair with. It is there once, and so new to the plan
  # wherever it is, and then a second time in a run of its own, so that
  # one of the two is what the plan has come to by then.
  quiet_na <- NA_real_ + 1
  odd <- list(
    list(value = NA_real_, exponent = 2),
    list(value = quiet_na, exponent = 2),
    list(value = NaN, exponent = 2),
    list(value = -NaN, exponent = 2),
    list(value = Inf, exponent = 2),
    list(value = -Inf, exponent = 2),
    list(value = -0, exponent = 2),
    list(value = pi, exponent = 2),
    list(value = 5e-324, exponent = 2),
    list(value = 1e300, exponent = 2),
    # regular, and outside the range of the rest
    list(value = -250.75, exponent = 2, regular = TRUE),
    # regular over a higher power of ten, which the rest then have too
    list(value = 0.125, exponent = 3, regular = TRUE),
    list(value = 0.0625, exponent = 4, regular = TRUE)
  )

  for (n in c(2100, 2101)) {
    hundredths <- sample.int(10000L, n, replace = TRUE) / 100

    for (case in odd) {
      for (at in c(1, 2, 32, 33, 34, 544, 545, 546, 1057, n - 1, n)) {
        for (again in list(integer(), 1800)) {
          x <- hundredths
          x[c(at, again)] <- case$value
          expect_compressed_roundtrip(x)

          if (packs_decimals()) {
            regular <- if (isTRUE(case$regular)) x else x[-c(at, again)]
            expect_identical(packings(x), packing_of(regular, case$exponent, if (isTRUE(case$regular)) 0 else 1))
          }
        }
      }
    }
  }
})

test_that("doubles are packed alike whatever their elements turn into late in a block", {
  # A one-column row dictionary could replace the blocks this test reads.
  scope_envvars(RWS_MATRIX_ROWS = 0)

  n <- 5000
  quiet_na <- NA_real_ + 1

  # zeros of each sign, where it is the negative ones that are special:
  # with the first of either kind among the elements planned one by one,
  # and after them
  for (first in list(0, -0)) {
    zeros <- sample(c(0, -0), n, replace = TRUE)
    for (start in c(1, 40, 600)) {
      x <- c(rep(first, start), zeros)
      expect_compressed_roundtrip(x)
      expect_identical(packings(x), packing_of(0, 0, 1))
    }
  }

  # whole numbers around 2^50, which is as far as two are planned together
  limit <- 2^50
  spread <- sample.int(1000L, n, replace = TRUE)
  for (x in list(limit - spread, limit + spread, limit + spread - 500, c(rep(limit - 1, 600), limit + spread))) {
    for (signed in list(x, -x)) {
      expect_compressed_roundtrip(signed)
      expect_identical(packings(signed), packing_of(signed, 0, 0))
      expect_compressed_roundtrip(replace(signed, c(50, 3000), NA))
      expect_identical(packings(replace(signed, c(50, 3000), NA)), packing_of(signed[-c(50, 3000)], 0, 1))
    }
  }

  # numbers that are not, each of its own kind: three are kept as they are,
  # and a block with a fourth is not packed
  dates <- as.numeric(as.Date("2020-01-01") + sample.int(2000L, n, replace = TRUE))
  kinds <- list(NA_real_, quiet_na, NaN, Inf)
  x <- dates
  for (k in seq_along(kinds)) {
    x[c(700, 1900, 4100)[seq_len(min(k, 3))] + k] <- kinds[[k]]
    expect_compressed_roundtrip(x)

    regular <- x[is.finite(x)]
    if (k <= 3)
      expect_identical(packings(x), packing_of(regular, 0, k))
    else
      expect_identical(nrow(packings(x)), 0L)
  }

  skip_if_not(packs_decimals(), "a build that packs decimals")

  # The last block can keep the scale of the others, even if the last
  # few elements would otherwise put it past 32 bits.
  block <- block_length(0)
  hundredths <- sample.int(10000L, 3 * block, replace = TRUE) / 100
  late <- list(
    list(values = 0.125, special = 1),
    list(values = c(0.125, 0.0625), special = 2),
    list(values = c(0.5, 1e-9), special = 1)
  )

  for (case in late) {
    x <- hundredths
    x[length(x) - 3 - seq_along(case$values)] <- case$values
    expect_compressed_roundtrip(x)

    expected <- rbind(packing_of(x[seq_len(block)], 2, 0), packing_of(x[block + seq_len(block)], 2, 0))
    tail <- x[2 * block + seq_len(block)]
    expected <- rbind(expected, packing_of(tail[tail == round(tail, 2)], 2, case$special))

    expect_identical(packings(x), expected)
  }
})

test_that("known special doubles can recur in either lane and in an odd tail", {
  x <- as.numeric(sample.int(1000L, 3001, replace = TRUE))
  at <- c(1, 2, 33, 34, 545, 546, 3001)
  x[at] <- rep_len(c(NA_real_, NaN), length(at))
  expect_compressed_roundtrip(x)
  expect_identical(packings(x), packing_of(x[-at], 0, 2))

  # A third kind first appears in a later run.
  more <- c(1057, 1600, 1601, 3001)
  x[more] <- -0
  expect_compressed_roundtrip(x)
  expect_identical(packings(x), packing_of(x[-c(at, more)], 0, 3))

  # A fourth kind in the last element rules out packing the block.
  y <- replace(x, 3001, Inf)
  expect_compressed_roundtrip(y)
  expect_identical(nrow(packings(y)), 0L)

  if (packs_decimals()) {
    x <- x / 100
    x[2200] <- 0.125
    expect_compressed_roundtrip(x)
    expect_identical(packings(x), packing_of(x[-c(at, more)], 3, 3))
  }
})

test_that("packed doubles round-trip at every number of bits", {
  # a base at each end of the whole numbers that doubles have exactly, so
  # that codes of up to 32 bits are added to each
  limit <- 2^53

  for (bits in 1:32) {
    # lengths at which the last code ends in the middle of a byte
    n <- 5000 + bits
    top <- 2^bits - 1

    # Every code is as likely as any other, so that nothing does better
    # than packing them. With a special element, that is the highest code.
    regular <- c(0, top, floor(runif(n) * (top + 1)))
    special <- c(0, top - 1, NA, floor(runif(n) * top))
    special[3L + which(runif(n) * (top + 1) < 1)] <- NA

    for (x in list(regular, special)) {
      for (shifted in list(x, x - limit, limit - x)) {
        # The block of the elements comes after one of five bytes, which
        # has the tag and the length. Its decoded size takes three bytes,
        # and the method and the bits of an element follow.
        bytes <- rws_serialize(shifted, compress = TRUE)
        block <- as.integer(bytes[length(file_header(bytes)) + 9:10])
        expect_identical(block[[1]] %/% 16L, 4L)
        expect_identical(block[[2]], bits + 64L * anyNA(x))

        expect_true(identical(rws_unserialize(bytes), shifted, num.eq = FALSE, single.NA = FALSE))
      }

      if (packs_decimals()) {
        expect_compressed_roundtrip(x / 100)
        expect_compressed_roundtrip(-x / 1000)
      }
    }
  }
})

test_that("packed codes are read from the bits that they were written to", {
  # Eight elements packed with three bits each, where the codes are 0 to
  # 7 in order: the third and the sixth each have bits in two bytes.
  codes <- as.raw(c(0x88, 0xc6, 0xfa))
  end <- as.raw(c(0x01, 0x00, 0x1f))

  # a block with the tag of a vector and its length, and a block of its
  # elements: the decoded size, the method, the bits, and the base
  plain <- rws_serialize(1L, compress = FALSE)
  header <- file_header(rws_serialize(1L, compress = TRUE))
  items <- c(as.raw(c(0x02, 0x00)), plain[[length(file_header(plain)) + 1L]], as.raw(0x08))

  expect_identical(rws_unserialize(with_digest(c(header, items, as.raw(c(0x20, 0x30, 0x03, 0x00)), codes, end))), 0:7)
  expect_identical(rws_unserialize(with_digest(c(header, items, as.raw(c(0x20, 0x30, 0x03, 0x13)), codes, end))), -10:-3)

  # with a special element, which for integers is NA and has the highest code
  expect_identical(rws_unserialize(with_digest(c(header, items, as.raw(c(0x20, 0x30, 0x43, 0x14)), codes, end))), c(10:16, NA))

  # doubles also say what power of ten they are divided by
  plain <- rws_serialize(0.5, compress = FALSE)
  items <- c(as.raw(c(0x02, 0x00)), plain[[length(file_header(plain)) + 1L]], as.raw(0x08))

  expect_identical(rws_unserialize(with_digest(c(header, items, as.raw(c(0x40, 0x40, 0x03, 0x00, 0x00)), codes, end))), as.numeric(0:7))
  expect_identical(rws_unserialize(with_digest(c(header, items, as.raw(c(0x40, 0x40, 0x03, 0x00, 0x13)), codes, end))), as.numeric(-10:-3))

  special <- writeBin(-Inf, raw())
  expect_identical(
    rws_unserialize(with_digest(c(header, items, as.raw(c(0x40, 0x40, 0x43, 0x00, 0x14)), special, codes, end))),
    c(10:16, -Inf)
  )

  skip_if_not(packs_decimals(), "a build that packs decimals")
  expect_identical(rws_unserialize(with_digest(c(header, items, as.raw(c(0x40, 0x40, 0x03, 0x02, 0x00)), codes, end))), 0:7 / 100)
})

test_that("codes are packed into the same bytes at every number of bits, however many there are, and wherever", {
  guard <- as.raw(0xa5)
  max <- .Machine$integer.max

  for (bits in 1:32) {
    top <- 2^bits - 1

    # integers that are 2^32 apart do not exist, so codes of 32 bits start
    # at the lowest one, and only NA has the highest code
    base <- if (bits == 32L) -max else 0L

    # A few codes, which no loop that takes several at a time gets to; then
    # every number left over after such a loop, at the widths where a byte
    # holds 2, 4 or 8 codes; and enough for vector code, with some left over.
    # Around the cutoff for groups of eight, include every possible tail.
    for (count in c(3:34, 127:137, 255:263, 1000L)) {
      for (missing in c(FALSE, TRUE)) {
        # the lowest regular code and the highest are both there, so that
        # this is the number of bits that the codes take
        highest <- if (missing) top - 1 else min(top, 2^32 - 2)
        codes <- c(0, highest, floor(runif(count - 2L) * (highest + 1)))
        x <- as.integer(codes + base)

        if (missing) {
          codes[[count]] <- top
          x[[count]] <- NA
        }

        packed <- packed_codes(codes, bits)

        # every alignment of the packed bytes, written and read
        for (offset in 0:3) {
          expect_identical(pack_integers(x, offset), c(rep(guard, offset), packed, rep(guard, 16L)))
          expect_identical(unpack_integers(packed, x, offset), x)
        }
      }
    }
  }
})

test_that("each byte of the elements of a block is compressed by itself", {
  # Doubles between -1 and 1: the byte with the sign compresses, and the
  # low bytes do not.
  expect_identical(zstd_frames(sin(seq_len(2000))), 8L)

  # integers below 10^9 in no order
  scattered <- as.integer((seq_len(4000) * 2654435761) %% 1e9)
  expect_identical(zstd_frames(scattered), 4L)

  # bytes that are not parts of elements
  expect_identical(zstd_frames(as.raw(seq_len(20000) %% 7L)), 1L)

  # elements too few for each of their bytes to be worth a frame
  expect_identical(zstd_frames(sin(seq_len(1023))), 1L)
  expect_identical(zstd_frames(sin(seq_len(1024))), 8L)

  # the bytes that are noise cost the others nothing
  expect_lt(compression_ratio(runif(1e5)), 0.53)
})

test_that("compact finds repeated doubles in the middle of a block", {
  scope_compression_test()
  set.seed(125)
  n <- block_length(1)
  x <- rnorm(n)
  # Leave distinct values at both ends and around the one-third marks.
  interior <- c(1025:10000, 12001:21000, 23001:31000)
  x[sample(interior, 17000)] <- 0
  x[1:6] <- c(NA_real_, -0, NaN, -NaN, Inf, -Inf)

  bytes <- rws_serialize(x, "compact")
  blocks <- written_blocks(bytes)
  expect_identical(blocks$filter[blocks$size == 8 * n], "none")
  expect_true(blocks$compressed[blocks$size == 8 * n])
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("compact matches the fractional parts of distinct doubles", {
  scope_compression_test()
  set.seed(124)
  n <- block_length(1)
  # Like residuals for integer observations with repeated fitted values.
  # Each integer and fraction pair occurs only once.
  k <- sample.int(256L * 512L, n) - 1L
  x <- 256 + k %/% 512L + runif(512L)[1L + k %% 512L]
  expect_identical(anyDuplicated(x), 0L)

  bytes <- rws_serialize(x, "compact")
  blocks <- written_blocks(bytes)
  expect_identical(blocks$filter[blocks$size == 8 * n], "none")
  expect_true(blocks$compressed[blocks$size == 8 * n])
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("compact can match double planes that differ at the start", {
  scope_compression_test()
  set.seed(411)
  n <- block_length(1)
  # Six noisy planes, two of which agree in the middle half.
  bytes <- matrix(random_raw(8 * n), nrow = 8L)
  bytes[7:8, ] <- as.raw(c(240, 63))
  middle <- (n / 4 + 1):(3 * n / 4)
  bytes[2, middle] <- bytes[1, middle]
  x <- readBin(as.vector(bytes), "double", n, endian = "little")
  result <- rws_serialize(x, "compact")
  expect_lt(length(result), 5.75 * n)
  expect_true(identical(rws_unserialize(result), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("compact skips both extra frames starting at 64 KiB of unrelated doubles", {
  scope_compression_test()
  set.seed(196)
  # The high four bytes are different constants (0x3ff01234).
  # The low four vary independently of them and never repeat as a group.
  values <- 1 + 0x1234 * 2^-20 + sample.int(2^30, 8193L) * 2^-52
  for (n in 8191:8193) {
    x <- values[seq_len(n)]
    trials <- unname(compact_trials(x)[c("plain_trials", "whole_trials")])
    expect_identical(trials, if (n < 8192) c(1, 1) else c(0, 0))

    bytes <- rws_serialize(x, "compact")
    expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
  }
})

test_that("compact tries more frames when separate planes save little", {
  scope_compression_test()
  set.seed(831)
  n <- 8192L
  low <- sample.int(2^30, n)
  noisy <- sample.int(0x7fe00000, n, replace = TRUE)
  steady <- rep(0x3ff01234L, n)

  # Put repeats only at the end. These words are outside the sample
  # above and have different bytes, so the planes still don't match.
  words <- 0x44332210L + 1:8
  trials <- function(high, suffix) {
    bits <- low
    bits[n - length(suffix) + seq_along(suffix)] <- suffix
    bytes <- writeBin(as.vector(rbind(bits, high)), raw(), endian = "little")
    x <- readBin(bytes, "double", n, endian = "little")
    unname(compact_trials(x)[c("plain_trials", "whole_trials")])
  }

  # With noisy high bytes, try a combined frame even without a match
  # and an unshuffled one as soon as two distinct low words repeat.
  two <- rep(words[1:2], each = 2L)
  expect_identical(trials(noisy, rep(words[1], 2)), c(0, 1))
  expect_identical(trials(noisy, two), c(1, 1))
  expect_identical(trials(steady, two), c(0, 0))

  # Otherwise ask for eight distinct matches or 24 repeats of one word.
  expect_identical(trials(steady, rep(words[1:7], each = 2L)), c(0, 0))
  expect_identical(trials(steady, rep(words, each = 2L)), c(1, 0))
  expect_identical(trials(steady, rep(words[1], 24)), c(0, 0))
  expect_identical(trials(steady, rep(words[1], 25)), c(1, 0))
})

test_that("compact leaves out an unshuffled frame that a sample rules out", {
  scope_compression_test()
  set.seed(784)
  check <- function(x, trials) {
    counts <- compact_trials(x)
    expect_identical(unname(counts[c("plain_trials", "plain_skipped")]), trials)
    bytes <- rws_serialize(x, "compact")
    expect_identical(rws_unserialize(bytes), x)
    blocks <- written_blocks(bytes)
    blocks[blocks$size == length(writeBin(x, raw())), ]
  }

  # Small numbers in no order are packed, and take far more unshuffled.
  # Trials are counted for doubles, and those left out for integers too.
  x <- sample.int(1000L, block_length(1L), TRUE)
  expect_identical(check(x, c(0, 1))$filter, "pack")
  expect_identical(check(as.double(x[seq_len(block_length(1))]), c(0, 1))$filter, "pack")

  # Up to 64 KiB there is no sample.
  check(x[1:16384], c(0, 0))
  check(x[1:16385], c(0, 1))
  check(as.double(x[1:8192]), c(1, 0))
  check(as.double(x[1:8193]), c(0, 1))

  # Nor is there one of a block that comes to less than a 32nd of its
  # size, as the shuffled bytes of evenly spaced numbers do.
  check(1 + seq_len(block_length(1)) / 2^20, c(1, 0))
})

test_that("compact keeps an unshuffled frame of sequences that repeat without runs", {
  scope_compression_test()
  set.seed(784)

  # 'count' numbers of up to 'highest' in sequences of 'length', each one
  # of 'distinct'. A plane has just a byte of each number, and so too
  # little of a sequence to match.
  sequences <- function(count, length, distinct, highest = .Machine$integer.max) {
    pool <- matrix(sample.int(highest, length * distinct, TRUE), nrow = length)
    as.vector(pool[, sample.int(distinct, ceiling(count / length), TRUE)])[seq_len(count)]
  }
  check <- function(x) {
    expect_identical(compact_trials(x)[["plain_skipped"]], 0)
    bytes <- rws_serialize(x, "compact")
    blocks <- written_blocks(bytes)
    block <- blocks[blocks$size == 2^18, ]
    expect_identical(block$filter, "none")
    expect_true(block$compressed)
    expect_identical(rws_unserialize(bytes), x)
  }

  # The sample has several of each sequence.
  n <- block_length(1L)
  x <- sequences(n, 3L, 500L)
  expect_false(anyNA(match(x[1:3], x[-(1:3)])))
  check(x)

  # It has about one of each, where the block has nine.
  check(sequences(n, 7L, 1000L))

  # A number can be in several sequences.
  check(sequences(n, 7L, 1000L, 5000L))

  # The same in doubles, whose sample has more than one, and in sequences
  # of a length that divides the size of the block.
  n <- block_length(1)
  check(sequences(n, 7L, 500L) * pi)
  check(sequences(n, 16L, 300L) * pi)

  # One long sequence, over and over.
  for (period in c(9000L, 11000L, 13000L))
    check(rep_len(cumsum(sample.int(9L, period, TRUE)) / 7, n))
})

test_that("plain compression of repeated doubles is tried again when the values change", {
  set.seed(129)
  n <- block_length(1)
  first <- sample(rnorm(500), n, replace = TRUE)
  close <- sample(1 + seq_len(1024) * 2^-52, n, replace = TRUE)

  # The first 4 KiB still look the same, but nearly all the other
  # values now have six bytes in common.
  changed <- close
  changed[1:512] <- first[1:512]
  x <- c(first, first, changed, first, runif(n), first, sample.int(16, n, replace = TRUE))
  expect_identical(payload_blocks(x), payload_blocks_alone(x))
  expect_compressed_roundtrip(x)

  # A change between all four samples can go unnoticed on the first
  # block, but the samples move on the next. A short tail gets its
  # own trial too.
  hidden <- close
  for (quarter in 0:3) {
    at <- quarter * n / 4 + 1:128
    hidden[at] <- first[at]
  }

  x <- c(first, rep(hidden, 8))
  expect_identical(payload_blocks_alone(x)$filter, c("none", rep("shuffle", 8)))
  expect_identical(payload_blocks(x)$filter, c("none", "none", rep("shuffle", 7)))
  expect_compressed_roundtrip(x)

  tail <- hidden[seq_len(n / 2)]
  blocks <- written_blocks(rws_serialize(c(first, tail), compress = TRUE))
  expect_identical(blocks$filter[blocks$size == 8 * length(tail)], "shuffle")
})

test_that("repeated doubles can compress better with all eight bytes together", {
  set.seed(452)
  n <- block_length(1)

  # One value repeated often, and many values repeated less often.
  sparse <- rep(NA_real_, n)
  sparse[sample.int(n, n %/% 10)] <- rnorm(n %/% 10)
  sparse[1:6] <- c(0, -0, NaN, -NaN, Inf, -Inf)
  levels <- sample(rnorm(1000), n, replace = TRUE)
  expect_lt(compression_ratio(sparse), 0.15)
  expect_lt(compression_ratio(levels), 0.35)

  # A sample of repeats is reason to try, but the rest of the block
  # still makes shuffling win here.
  mixed <- runif(n)
  mixed[1:512] <- 0

  # Follow a block that packed, and end with a short block.
  packed <- as.numeric(sample.int(16L, n, replace = TRUE))
  x <- c(packed, sparse, levels, mixed, sparse[1:4096])
  blocks <- written_blocks(rws_serialize(x, compress = TRUE))
  data <- blocks[blocks$size >= 4096, ]
  expect_identical(data$filter, c("pack", "none", "none", "shuffle", "none"))
  expect_true(all(data$compressed[-1]))
  expect_compressed_roundtrip(x)
  expect_serialized_as_written(x, compress = TRUE)
})

test_that("a frame of one raw block is the frame that Zstandard gives bytes that do not compress", {
  set.seed(36)

  # The planes of a full block of doubles and of integers, which are the
  # ones written this way, and the least and the most that such a frame
  # holds.
  for (n in c(256L, 32768L, 65536L, 65791L)) {
    bytes <- random_raw(n)
    expect_identical(length(raw_frame(bytes)), n + 10L)
    expect_identical(raw_frame(bytes), zstd_frame(bytes))
  }

  # the frame of any other size is laid out differently, and is not written
  expect_identical(raw_frame(random_raw(255L)), raw())
  expect_identical(raw_frame(random_raw(65792L)), raw())
})

test_that("elements that compress to very little are compressed as a whole", {
  scope_compression_test()
  # A frame costs some tens of bytes, which is most of what there is to
  # one here.
  expect_identical(zstd_frames(seq(0, by = 0.25, length.out = 5000)), 1L)
  expect_identical(zstd_frames(rep(c(3L, 1000000L, -7L), each = 1000, length.out = 60000)), 1L)
  expect_identical(zstd_frames(seq_len(30000) / 7), 1L)
})

test_that("a block of one element over and over is written as its header", {
  # a block of 2^18 bytes says so in three, and a block of one byte ends
  # the stream
  size <- as.raw(c(0x80, 0x80, 0x10))
  end <- as.raw(c(0x01, 0x00, 0x1f))

  # The method, then no bits to an element and no special element, a power
  # of ten for doubles, and the base.
  expect_identical(utils::tail(without_digest(rws_serialize(numeric(2^15), compress = TRUE)), 10), c(size, as.raw(c(0x40, 0x00, 0x00, 0x00)), end))
  expect_identical(utils::tail(without_digest(rws_serialize(rep(-7L, 2^16), compress = TRUE)), 9), c(size, as.raw(c(0x30, 0x00, 0x0d)), end))
  expect_identical(utils::tail(without_digest(rws_serialize(rep(TRUE, 2^16), compress = TRUE)), 9), c(size, as.raw(c(0x30, 0x00, 0x02)), end))

  # An element that is special: for integers and logical values that is
  # NA, and for doubles its bits come after the base.
  expect_identical(utils::tail(without_digest(rws_serialize(rep(NA, 2^16), compress = TRUE)), 9), c(size, as.raw(c(0x30, 0x40, 0x00)), end))
  expect_identical(
    utils::tail(without_digest(rws_serialize(rep(-0, 2^15), compress = TRUE)), 18),
    c(size, as.raw(c(0x40, 0x40, 0x00, 0x00)), writeBin(-0, raw()), end)
  )

  # each block of a vector has a header of its own, and nothing else
  block <- c(size, as.raw(c(0x30, 0x00, 0x02)))
  bytes <- without_digest(rws_serialize(rep(1L, 3 * 2^16), compress = TRUE))
  expect_identical(utils::tail(bytes, 21), c(block, block, block, end))
  expect_length(bytes, length(file_header(bytes)) + 6L + 21L)

  skip_if_not(packs_decimals(), "a build that packs decimals")
  expect_identical(utils::tail(without_digest(rws_serialize(rep(0.25, 2^15), compress = TRUE)), 10), c(size, as.raw(c(0x40, 0x00, 0x02, 0x32)), end))
})

test_that("blocks of one element over and over round-trip bit for bit", {
  max <- .Machine$integer.max
  quiet_na <- NA_real_ + 1

  # each with an element of its type that has other bits
  pairs <- list(
    list(0L, NA_integer_), list(NA_integer_, 0L), list(-max, max), list(TRUE, NA), list(NA, FALSE),
    list(0, -0), list(-0, 0), list(NA_real_, NaN), list(NaN, NA_real_), list(NA_real_, quiet_na), list(NaN, -NaN),
    list(Inf, -Inf), list(pi, 0), list(0.1, 0.2), list(2^53, 2^53 - 1), list(5e-324, 0)
  )

  for (pair in pairs) {
    value <- pair[[1]]
    block <- 2^18 / (if (is.double(value)) 8 else 4)

    # One block, and two with a third that is long enough to be looked at
    # for this, or too short.
    for (n in c(block, 2 * block + 4096, 2 * block + 3)) {
      x <- rep(value, n)
      expect_compressed_roundtrip(x)

      # with one element that differs: the first, the last, and the ones
      # on either side of where a block ends
      for (place in unique(c(1, block, min(block + 1, n), n))) {
        y <- x
        y[[place]] <- pair[[2]]
        expect_compressed_roundtrip(y)
      }
    }
  }
})

test_that("blocks that pack as the one before them did are only packed", {
  # Prediction can also encode the runs in the double blocks below.
  scope_envvars(RWS_PREDICT = 0)

  set.seed(6)
  block <- block_length(1L)

  # Sixteen levels fill four bits, and nothing is smaller. Thirteen do
  # not, and compress to less with their bytes shuffled: but they pack as
  # the sixteen did, and into bits that do not compress as they are.
  x <- c(sample.int(16L, block, replace = TRUE), sample.int(13L, 11 * block, replace = TRUE))
  alone <- payload_blocks_alone(x)
  expect_identical(alone$filter, rep(c("pack", "shuffle"), c(1, 11)))

  # The first block is tried every way, the seven after it are packed, and
  # the ninth is tried every way again. No block follows one that
  # shuffling won.
  blocks <- payload_blocks(x)
  expect_identical(blocks$filter, rep(c("pack", "shuffle"), c(8, 4)))
  expect_identical(blocks[-(2:8), ], alone[-(2:8), ])
  expect_true(all(blocks$written[2:8] == blocks$written[[1]]))

  expect_compressed_roundtrip(x)

  # a last block that is shorter than the others is tried every way
  x <- c(sample.int(16L, block, replace = TRUE), sample.int(13L, block / 2, replace = TRUE))
  blocks <- written_blocks(rws_serialize(x, compress = TRUE))
  expect_identical(blocks$filter[blocks$size == 2^17], "shuffle")
  expect_compressed_roundtrip(x)

  # Blocks of one element over and over are not tried at all, and count
  # as blocks since the one that was: the ninth is tried every way.
  sixteen <- sample.int(16L, block, replace = TRUE)
  thirteen <- sample.int(13L, block, replace = TRUE)
  x <- c(sixteen, rep(5L, 7 * block), thirteen)
  expect_identical(payload_blocks(x)$filter, rep(c("pack", "shuffle"), c(8, 1)))
  expect_identical(payload_blocks(c(sixteen, rep(5L, 6 * block), thirteen))$filter, rep("pack", 8))
  expect_compressed_roundtrip(x)

  # A block that packing wins again is a trial like the first: the tenth
  # block here follows the ninth.
  x <- c(rep(sixteen, 9), thirteen)
  expect_identical(payload_blocks(x)$filter, rep("pack", 10))
  expect_identical(payload_blocks(thirteen)$filter, "shuffle")
  expect_compressed_roundtrip(x)

  # A block that is tried every way because it is not like the one before
  # it is a trial too. Sixteen levels take twice the bits of four, and the
  # thirteen then follow the sixteen.
  x <- c(sample.int(4L, block, replace = TRUE), sixteen, thirteen)
  expect_identical(payload_blocks(x)$filter, rep("pack", 3))
  expect_compressed_roundtrip(x)

  # Doubles are no different. These fill eight bits, and the ones that
  # follow are in order 64 at a time, which is not enough of an order to
  # be told from none before they are packed.
  first <- as.numeric(sample.int(256L, block / 2, replace = TRUE))
  stretches <- as.numeric(apply(matrix(sample.int(256L, 3 * block / 2, replace = TRUE), 64), 2, sort))
  x <- c(first, stretches)
  expect_identical(payload_blocks_alone(x)$filter, rep(c("pack", "shuffle"), c(1, 3)))
  expect_identical(payload_blocks(x)$filter, rep("pack", 4))
  expect_compressed_roundtrip(x)

  # one vector is no trial for the next
  x <- list(sixteen, thirteen)
  expect_identical(payload_blocks(x)$filter, c("pack", "shuffle"))
  expect_compressed_roundtrip(x)
})

test_that("a block that is not like the one before it is written as it would be alone", {
  # A single block of cents can use a one-column dictionary whose
  # sorted values take decimal prediction. Compare the literal blocks.
  scope_envvars(RWS_MATRIX_ROWS = 0)
  set.seed(66)
  block <- block_length(1L)

  levels <- sample.int(12L, 2 * block, replace = TRUE)
  scattered <- sample.int(65536L, 2 * block, replace = TRUE)
  skewed <- pmin(rgeom(2 * block, 0.05), 255L)
  decimals <- round(runif(block, 0, 100), 2)
  max <- .Machine$integer.max

  vectors <- list(
    # elements that take more bits, in order and in no order
    then_sequence = c(levels, seq_len(2 * block), levels),
    then_wide = c(levels, sample.int(2^20, 2 * block, replace = TRUE), levels),

    # elements that take as many bits and have come to be in order, or in
    # runs, which leaves them packing as before and compressing to nothing
    then_counting = c(scattered, rep(0:65535, 10), scattered),
    then_runs = c(levels, rep(sample.int(12L, block / 16, replace = TRUE), each = 64L), levels),

    # elements that pack into bits that compress less, or not at all, and
    # doubles in short runs, which pack into bits that compress less and
    # are smaller shuffled
    then_more_often = c(runif(2 * block) < 0.02, runif(4 * block) < 0.3),
    then_flat = c(skewed, sample.int(256L, 4 * block, replace = TRUE)),
    then_short_runs = as.numeric(c(skewed, rep(sample.int(256L, block / 2, replace = TRUE), each = 4L))),

    # elements that do not pack: doubles that are no decimals, and integers
    # further apart than 32 bits, after ones that fill 27
    then_noise = c(decimals, decimals, runif(block), decimals),
    then_apart = c(sample.int(2^27, 2 * block, replace = TRUE), rep(c(NA, -max, max, 0L), block / 2)),

    # a block of one element over and over, and one right after the block
    # that the elements in order are held against
    then_constant = c(levels, rep(7L, block), levels, rep(NA, block), levels),
    then_constant_then_counting = c(scattered[seq_len(block)], rep(7L, block), rep(0:65535, 3)),

    # every other block
    alternating = rep(c(levels[seq_len(block)], seq_len(block)), 5)
  )

  for (name in names(vectors)) {
    x <- vectors[[name]]
    expect_identical(payload_blocks(x), payload_blocks_alone(x))
    expect_compressed_roundtrip(x)
  }

  # Packed values of twelve levels compress by a tenth, except in a block
  # here and there that Zstandard gives up on, which is smaller shuffled.
  x <- sample.int(12L, 40 * block, replace = TRUE)
  alone <- payload_blocks_alone(x)
  expect_true(all(c("pack", "shuffle") %in% alone$filter))
  expect_identical(payload_blocks(x), alone)
  expect_compressed_roundtrip(x)
})

# Keep delta encoding from replacing the shuffled blocks under test.
test_that("blocks that shuffle as the one before them did are not packed", {
  scope_compression_test()
  set.seed(35)
  block <- block_length(1L)
  top <- as.integer(2^24)

  # Values in order pack into bits that do not compress, and shuffle into
  # far less. Values that come six at a time, in phrases, shuffle into no
  # more, and pack into a third of that: the packed phrases are found
  # again whole. A sample of them is no phrase, though, and compresses no
  # better than a sample of the values in order.
  ordered <- sort(sample.int(top, block, replace = TRUE))
  phrases <- matrix(sample.int(top, 6 * 1024, replace = TRUE), 6)
  phrased <- as.vector(phrases[, sample.int(1024L, 2 * block, replace = TRUE)])[seq_len(10 * block)]

  x <- c(ordered, phrased)
  alone <- payload_blocks_alone(x)
  expect_identical(alone$filter, rep(c("shuffle", "pack"), c(1, 10)))

  # The first block is packed as well, the seven after it are not, and
  # the ninth is again, which the last two follow.
  blocks <- payload_blocks(x)
  expect_identical(blocks$filter, rep(c("shuffle", "pack"), c(8, 3)))
  expect_identical(blocks[-(2:8), ], alone[-(2:8), ])
  expect_compressed_roundtrip(x)

  # A ninth block that packing loses on again is gone by as the first
  # was: the tenth is not packed.
  x <- c(rep(ordered, 9), phrased[seq_len(block)])
  expect_identical(payload_blocks(x)$filter, rep("shuffle", 10))
  expect_compressed_roundtrip(x)

  # A last block that is shorter than the others is packed as well,
  # where a full one would not be. Two full blocks come before it: the
  # last of them keeps nothing for a next one.
  x <- c(rep(ordered, 2), phrased[seq_len(block / 2)])
  blocks <- written_blocks(rws_serialize(x, compress = TRUE))
  expect_identical(blocks$filter[blocks$size == 2^17], "pack")
  expect_identical(payload_blocks(c(rep(ordered, 2), phrased[seq_len(block)]))$filter, rep("shuffle", 3))
  expect_compressed_roundtrip(x)

  # Blocks of one element over and over count as blocks since the one that
  # packing lost on: the ninth block is packed as well.
  x <- c(ordered, rep(5L, 7 * block), phrased[seq_len(block)])
  expect_identical(payload_blocks(x)$filter, rep(c("shuffle", "pack"), c(1, 8)))
  x <- c(ordered, rep(5L, 6 * block), phrased[seq_len(block)])
  expect_identical(payload_blocks(x)$filter, rep(c("shuffle", "pack", "shuffle"), c(1, 6, 1)))
  expect_compressed_roundtrip(x)

  # doubles are no different
  x <- as.numeric(c(ordered[seq_len(block / 2)], phrased[seq_len(5 * block)]))
  expect_identical(payload_blocks_alone(x)$filter, rep(c("shuffle", "pack"), c(1, 10)))
  expect_identical(payload_blocks(x)$filter, rep(c("shuffle", "pack"), c(8, 3)))
  expect_compressed_roundtrip(x)

  # one vector is nothing to go by for the next
  x <- list(rep(ordered, 2), phrased[seq_len(2 * block)])
  expect_identical(payload_blocks(x)$filter, rep(c("shuffle", "pack"), c(2, 2)))
  expect_compressed_roundtrip(x)
})

test_that("a block that is not like one that was not packed is written as it would be alone", {
  set.seed(350)
  block <- block_length(1L)
  top <- as.integer(2^24)

  # Blocks of values in order, which shuffle into far less than they pack
  # into, so that the blocks after the first are not packed while they are
  # more of the same. Sixteen values from as wide a range take the same
  # bits and shuffle into less still: only a sample of them packed tells
  # them from values in order.
  ordered <- as.vector(apply(matrix(sample.int(top, 4 * block, replace = TRUE), block), 2, sort))
  few <- sample(c(1L, top, sample.int(top, 14L)), 4 * block, replace = TRUE)

  # The same few values in blocks that start out in order, for as long as
  # the start of a block in order is a few values too. And more values
  # than a few, which shuffle into more as well, and pack into less.
  starts <- apply(matrix(sample.int(top / 64, 4 * 1024L, replace = TRUE), 1024L), 2, sort)
  few_started <- replace(few, rep(seq_len(block) <= 1024L, 4), starts)
  many <- sample(c(1L, top, sample.int(top, 126L)), 2 * block, replace = TRUE)

  # as doubles, which fill twice the blocks: fewer than are left unpacked
  # before one is packed whatever it is like
  whole <- as.numeric(ordered[seq_len(2 * block)])

  vectors <- list(
    # more of the same, which is not packed and is no larger for it
    ordered = ordered,
    ordered_doubles = as.numeric(ordered),
    ordered_or_missing = replace(as.numeric(ordered), seq(5, 4 * block, by = 1001), NA),

    # few values after values in order, and every other block, as integers
    # and as doubles, where some are missing
    then_few = c(ordered, few),
    then_few_doubles = c(whole, as.numeric(few)),
    then_few_or_missing = c(whole, as.numeric(replace(few, seq(5, 4 * block, by = 7), NA))),
    few_alternating = c(rbind(matrix(ordered, block), matrix(few, block))),
    few_alternating_doubles = as.numeric(c(rbind(matrix(ordered, block), matrix(few, block)))),
    then_few_started = c(ordered, few_started),
    then_few_started_doubles = c(whole, as.numeric(few_started)),
    then_many = c(ordered, many),
    then_many_doubles = c(whole, as.numeric(many)),

    # values in no order, from a range as wide and from one that takes
    # half the bits
    then_scattered = c(ordered, sample.int(top, 2 * block, replace = TRUE)),
    then_narrow = c(ordered, sample.int(4096L, 2 * block, replace = TRUE)),

    # values that are in order no longer, from the middle of a block on
    then_shuffled = c(ordered[seq_len(2.5 * block)], sample(ordered[-seq_len(2.5 * block)]))
  )

  for (name in names(vectors)) {
    x <- vectors[[name]]
    expect_identical(payload_blocks(x), payload_blocks_alone(x))
    expect_compressed_roundtrip(x)
  }
})

test_that("planes between two that still do not compress are written as they are", {
  # An adjacent predictor can see the counting bytes in these planes.
  scope_envvars(RWS_PREDICT = 0)

  set.seed(36)
  doubles <- block_length(1)
  integers <- block_length(1L)

  all_noise <- rep(TRUE, 6)
  hollow <- c(TRUE, FALSE, FALSE, FALSE, FALSE, TRUE)

  # Six planes of noise, and then blocks in which the four in the middle
  # compress to next to nothing. Those four are not looked at while the two
  # around them still come out as they went in: for seven blocks, which are
  # written as large as the first. The ninth block has all its planes
  # compressed, and none of them is between two that did not compress.
  x <- c(plane_elements(doubles, all_noise), plane_elements(10 * doubles, hollow))
  alone <- payload_blocks_alone(x)
  expect_true(all(alone$written[-1] < alone$written[[1]] / 2))

  blocks <- payload_blocks(x)
  expect_identical(blocks$written[2:8], rep(blocks$written[[1]], 7))
  expect_identical(blocks[-(2:8), ], alone[-(2:8), ])
  expect_compressed_roundtrip(x)

  # integers are no different
  x <- c(plane_elements(integers, rep(TRUE, 3)), plane_elements(10 * integers, c(TRUE, FALSE, TRUE)))
  alone <- payload_blocks_alone(x)
  expect_true(all(alone$written[-1] < 0.75 * alone$written[[1]]))

  blocks <- payload_blocks(x)
  expect_identical(blocks$written[2:8], rep(blocks$written[[1]], 7))
  expect_identical(blocks[-(2:8), ], alone[-(2:8), ])
  expect_compressed_roundtrip(x)

  # a last block that is shorter than the others has all its planes compressed
  x <- c(plane_elements(doubles, all_noise), plane_elements(doubles / 2, hollow))
  blocks <- written_blocks(rws_serialize(x, compress = TRUE))
  expect_lt(blocks$written[blocks$size == 2^17], 2^17 / 2)
  expect_compressed_roundtrip(x)

  # Blocks of one element over and over have no planes to compress, and
  # count as blocks since the one that had: the eighth block is not looked
  # at, and the ninth is.
  noise <- plane_elements(doubles, all_noise)
  last <- plane_elements(doubles, hollow)
  x <- c(noise, rep(1.5, 6 * doubles), last)
  blocks <- payload_blocks(x)
  expect_identical(blocks$written[[8]], blocks$written[[1]])
  expect_compressed_roundtrip(x)

  x <- c(noise, rep(1.5, 7 * doubles), last)
  expect_identical(payload_blocks(x)$written[[9]], payload_blocks(last)$written)
  expect_compressed_roundtrip(x)

  # one vector says nothing about the next
  x <- list(noise, last)
  expect_identical(payload_blocks(x)$written, c(payload_blocks(noise)$written, payload_blocks(last)$written))
  expect_compressed_roundtrip(x)

  # A block that had every plane compressed because it was not like the one
  # before it is what the next block is held against. The second block here
  # has three planes of noise left, and the middle one of those compresses
  # in the third, where it is not looked at.
  second <- plane_elements(doubles, c(FALSE, FALSE, FALSE, TRUE, TRUE, TRUE))
  third <- plane_elements(doubles, c(FALSE, FALSE, FALSE, TRUE, FALSE, TRUE))
  x <- c(noise, second, third)
  blocks <- payload_blocks(x)
  expect_identical(blocks[1:2, ], payload_blocks_alone(x)[1:2, ])
  expect_identical(blocks$written[[3]], blocks$written[[2]])
  expect_lt(payload_blocks(third)$written, blocks$written[[3]])
  expect_compressed_roundtrip(x)
})

test_that("planes are compressed where one of those around them has come to compress", {
  # A one-column row dictionary could replace the blocks this test reads.
  scope_envvars(RWS_MATRIX_ROWS = 0)

  set.seed(366)
  doubles <- block_length(1)
  integers <- block_length(1L)

  # six planes of noise, and then 'noisy'
  after_noise <- function(noisy) {
    c(plane_elements(2 * doubles, rep(TRUE, 6)), plane_elements(9 * doubles, noisy), plane_elements(2 * doubles, rep(TRUE, 6)))
  }

  vectors <- list(
    # noise all the way, where nothing is to be found
    noise = plane_elements(20 * doubles, rep(TRUE, 6)),

    # the lowest of the planes comes to compress, or the highest, and the
    # ones between them are noise as before
    lowest = after_noise(c(FALSE, TRUE, TRUE, TRUE, TRUE, TRUE)),
    highest = after_noise(c(TRUE, TRUE, TRUE, TRUE, TRUE, FALSE)),

    # the ones between them come to compress as well
    from_lowest = after_noise(c(FALSE, FALSE, FALSE, FALSE, FALSE, TRUE)),
    from_highest = after_noise(c(TRUE, FALSE, FALSE, FALSE, FALSE, FALSE)),
    lower_half = after_noise(c(FALSE, FALSE, FALSE, TRUE, TRUE, TRUE)),
    upper_half = after_noise(c(TRUE, TRUE, TRUE, FALSE, FALSE, FALSE)),
    all = after_noise(rep(FALSE, 6)),

    # every other block
    alternating_lower = rep(
      c(plane_elements(doubles, rep(TRUE, 6)), plane_elements(doubles, c(FALSE, FALSE, FALSE, TRUE, TRUE, TRUE))),
      6
    ),
    alternating_upper = rep(
      c(plane_elements(doubles, rep(TRUE, 6)), plane_elements(doubles, c(TRUE, FALSE, FALSE, FALSE, FALSE, FALSE))),
      6
    ),

    # integers
    integers_lowest = c(
      plane_elements(2 * integers, rep(TRUE, 3)),
      plane_elements(9 * integers, c(FALSE, FALSE, TRUE))
    ),
    integers_highest = c(
      plane_elements(2 * integers, rep(TRUE, 3)),
      plane_elements(9 * integers, c(TRUE, FALSE, FALSE))
    )
  )

  for (name in names(vectors)) {
    x <- vectors[[name]]
    expect_identical(payload_blocks(x), payload_blocks_alone(x))
    expect_compressed_roundtrip(x)
  }
})

test_that("data that does not compress is stored as it is", {
  x <- random_raw(1e6)
  plain <- rws_serialize(x, compress = FALSE)
  compressed <- rws_serialize(x, compress = TRUE)

  # a few bytes for each block that holds it
  expect_lt(length(compressed), length(plain) + 50)
})

test_that("serializing to memory leaves blocks that are stored as they are in their vectors", {
  block <- 2^18

  # a last block that is shorter too, unless it is small
  expect_identical(borrowed_size(random_raw(3 * block + 4096), compress = TRUE), 3 * block + 4096)
  expect_identical(borrowed_size(random_raw(3 * block + 4095), compress = TRUE), 3 * block)

  # elements are a block of their own from fewer bytes than others are
  expect_identical(borrowed_size(random_integers(1024L), compress = TRUE), 4096)
  expect_identical(borrowed_size(random_doubles(block / 8 + 512), compress = TRUE), block + 4096)

  # only the blocks that came out no smaller any other way
  x <- c(random_raw(block), raw(block), random_raw(block), raw(block), random_raw(5000))
  expect_identical(payload_blocks(x)$compressed, c(FALSE, TRUE, FALSE, TRUE))
  expect_identical(borrowed_size(x, compress = TRUE), 2 * block + 5000)
  expect_identical(borrowed_size(raw(4 * block), compress = TRUE), 0)
  expect_identical(borrowed_size(runif(1e5), compress = TRUE), 0)

  # What reaches a block through the writer's buffer is copied, though the
  # block is stored as it is: the buffer is filled again.
  small <- lapply(1:8, function(i) random_raw(1e5))
  expect_false(any(written_blocks(rws_serialize(small, compress = TRUE))$compressed))
  expect_identical(borrowed_size(small, compress = TRUE), 0)

  # So is what R's serialization writes, which nothing holds once it is
  # written. What it hands back to the writer is left where it is like
  # anything else: see write_native().
  env <- new.env(parent = emptyenv())
  env$x <- random_integers(2048L)
  code <- compiler::compile(as.call(list(as.name("identity"), env, random_raw(2 * block))))
  expect_false(all(payload_blocks(code)$compressed))
  expect_identical(borrowed_size(code, compress = TRUE), 8192)

  # and that includes what is made for R's serialization to write
  expect_identical(borrowed_size(fresh_state(random_integers(2048L)), compress = TRUE), 8192)
})

test_that("serializing to memory leaves blocks in their vectors past a look for an interrupt", {
  # The writer looks for one once 16 MiB have gone through it. No R
  # code runs at a look that finds none, so nothing has to be copied
  # out of the way of R code. test-internals.R has the look of an R whose
  # interrupt flags rws cannot find, which does copy.
  x <- random_raw(2^24 + 2^20)
  for (mode in c("fast", "balanced"))
    expect_identical(borrowed_size(x, mode), 2^24 + 2^20)
})

test_that("balanced leaves prediction keys unmade past a look for an interrupt", {
  # Before a callback, balanced makes the keys it put off, as R code could
  # change the vectors they come from. A look that finds no interrupt is
  # no callback.
  scope_compression_test(on = "RWS_PREDICT")
  set.seed(253)
  x <- list(sample.int(5000L, 131072L, TRUE), random_raw(2^24 + 2^20))
  expect_identical(.Call(rws:::r_rws_diagnostics, x)[["predict_key_rows"]], 0)
})

test_that("the raw result keeps references and borrowed spans after a large string table", {
  scope_envvars(compression_switches)
  set.seed(742)
  labels <- sprintf("id-%08d", sample.int(65536L))
  payload <- random_raw(2^19)
  x <- list(labels, payload, labels[c(65536L, 1L)], labels, payload)

  for (mode in c("none", "fast")) {
    expect_true(borrowed_size(x, mode) >= length(payload))
    # The table grows to hold the labels, then is gone by the time
    # the writer allocates the raw result.
    written <- .Call(rws:::r_rws_replayed, x, mode, 0)
    expect_gt(written[[4L]], length(labels))
    expect_identical(written[[5L]], 0)
    bytes <- rws_serialize(x, mode)
    expect_true(identical(written[[1L]], bytes))
    expect_true(identical(written_bytes(x, mode), bytes))
    out <- rws_unserialize(bytes)
    expect_identical(out, x)
    expect_true(same_object(out[[1L]], out[[4L]]))
    expect_true(same_object(out[[2L]], out[[5L]]))
  }
})

test_that("growing the span table keeps borrowed bytes in order", {
  scope_envvars(compression_switches)
  set.seed(741)
  # The first allocation holds 16 spans. Leave some bytes in the buffer
  # between spans, and finish once with a span and once with a tail.
  spans <- lapply(1:33, function(i) random_raw(4096L + i))
  for (n in c(16L, 17L, 33L)) {
    x <- spans[seq_len(n)]
    total <- sum(as.double(lengths(x)))
    x[[2L]] <- list(random_raw(4095L), x[[2L]])
    expect_identical(borrowed_size(x, "none"), total)
    for (mode in c("none", "fast")) {
      for (object in list(x, c(x, list("end")))) {
        bytes <- rws_serialize(object, mode)
        expect_true(identical(bytes, written_bytes(object, mode)))
        expect_identical(rws_unserialize(bytes), object)
      }
    }
  }
})

test_that("the output lets go of its bytes as they are copied into the raw result", {
  scope_envvars(compression_switches)
  set.seed(742)
  strings <- sprintf("%08x", random_integers(5e5))
  numbers <- sample.int(2^24, 2^21, TRUE)
  payload <- random_raw(2^20)

  # Without compression it is strings that go through the buffer, and with
  # it all but the bytes that no block makes smaller. The rest is borrowed,
  # ahead of, between and behind what the buffer has.
  cases <- list(
    strings,
    numbers,
    list(payload, strings, payload[-1L], numbers, random_raw(5000), payload[-2L]),
    lapply(1:2000, function(i) list(random_raw(4096), strings[i], numbers[1:1500 + i]))
  )

  mib <- 2^20
  for (mode in c("none", "fast", "balanced")) {
    for (x in cases) {
      result <- .Call(rws:::r_rws_polled, x, NULL, mode, NA, FALSE)
      bytes <- result[[1L]]
      kept <- result[[6L]]
      expect_lt(kept, 2 * mib)
      # it goes by the mebibyte, where the buffer has that much
      if (length(bytes) - borrowed_size(x, mode) >= mib)
        expect_true(kept >= mib)
      expect_true(identical(bytes, written_bytes(x, mode)))
      expect_identical(rws_unserialize(bytes), x)
    }
  }
})

test_that("serializing to memory with compression gives the bytes that writing to a file does", {
  block <- 2^18
  large <- random_doubles(1e5)
  small <- random_doubles(10)

  env <- new.env(parent = emptyenv())
  env$x <- random_integers(2048L)

  cases <- list(
    # blocks that are stored and blocks that are not, in turn, and a last
    # block that is shorter
    c(random_raw(block), raw(block), random_raw(block), raw(block), random_raw(5000)),
    c(raw(block), random_raw(block), raw(block), random_raw(100)),
    c(random_doubles(block / 8), numeric(block / 8), random_doubles(block / 8 + 100)),
    c(random_integers(block / 4), seq_len(block / 4), random_integers(block / 4 + 100)),

    # either side of the size from which a block is left where it is
    random_integers(1023L),
    random_integers(1024L),
    random_integers(1025L),

    # the same vector, found again and written again
    list(large, large, list(large)),
    list(small, large, "a", random_integers(1e5), small),
    structure(large, names = as.character(seq_along(large)), note = random_integers(1e5)),
    data.frame(a = large, b = random_integers(1e5), c = seq_along(large), d = as.character(large)),

    # more blocks than a writer has room to keep track of at first
    lapply(1:100, function(i) random_integers(1024L)),

    # what the buffer holds between two of them is blocks of its own
    list(large, lapply(1:5e4, function(i) c(i, i + 1)), random_integers(1e5)),
    lapply(1:8, function(i) random_raw(1e5))
  )

  for (x in cases) {
    expect_serialized_as_written(x, compress = TRUE)
    expect_compressed_roundtrip(x)
  }

  # what R's serialization writes, around what it hands back to the writer
  constant <- random_raw(2 * block)
  code <- compiler::compile(as.call(list(as.name("list"), env, constant)))
  expect_serialized_as_written(code, compress = TRUE)
  value <- eval(rws_unserialize(rws_serialize(code, compress = TRUE)))
  expect_identical(value[[1]]$x, env$x)
  expect_identical(value[[2]], constant)
})

test_that("a block stored as it is in a shared tail is borrowed once", {
  v <- random_integers(1024L)
  tail <- cons(v, NULL)
  rm(v)
  heads <- list(cons(1, tail), cons(2, tail))

  expect_serialized_as_written(heads, compress = TRUE)
  expect_compressed_roundtrip(heads)

  expect_identical(borrowed_size(heads, compress = TRUE), 4096)
})

test_that("blocks left in vectors that exist only while an ALTREP vector is written are serialized as they are written", {
  x <- lapply(1:4, function(i) fresh_state(random_integers(2048L)))

  # Each would be collected as soon as it is written if the writer did not
  # hold it, and no block of it is copied before the writer is done.
  bytes <- serialize_collecting(x, compress = TRUE)
  expect_true(identical(bytes, written_bytes(x, compress = TRUE)))
  expect_identical(rws_unserialize(bytes), x)
})

test_that("sharing is preserved when compressed", {
  x <- runif(1000)
  names <- c("a", "b")
  l <- list(x, structure(list(1, 2), names = names, payload = x), structure(list(3, 4), names = names))

  out <- rws_unserialize(rws_serialize(l, compress = TRUE))
  expect_identical(out, l)
  expect_true(same_object(out[[1]], attr(out[[2]], "payload")))
  expect_true(same_object(names(out[[2]]), names(out[[3]])))
})

test_that("a compressed workspace round-trips through a file", {
  workspace <- new.env(parent = globalenv())
  workspace$x <- sample.int(10L, 5e5, replace = TRUE)
  workspace$y <- workspace$x
  workspace$z <- runif(2e5)
  workspace$noise <- random_raw(7e5)
  workspace$text <- strrep("abc", 2e5)
  workspace$.hidden <- "a"
  workspace$f <- function() length(x)
  environment(workspace$f) <- workspace

  plain <- tempfile(fileext = ".rws")
  compressed <- tempfile(fileext = ".rws")
  on.exit(unlink(c(plain, compressed)))
  rws_save(plain, workspace, compress = FALSE)
  expect_invisible(rws_save(compressed, workspace, compress = TRUE))
  expect_lt(file.size(compressed), 0.8 * file.size(plain))

  target <- new.env(parent = globalenv())
  names <- rws_load(compressed, target)
  expect_identical(names, ls(workspace, all.names = TRUE))
  for (name in c("x", "z", "noise", "text", ".hidden"))
    expect_identical(target[[name]], workspace[[name]])

  expect_true(same_object(target$x, target$y))
  expect_true(same_object(environment(target$f), target))
})

test_that("a compressed object round-trips through a file", {
  x <- list(
    seq_len(3e5) %% 50L,
    random_raw(3e5),
    runif(1e5),
    letters,
    strrep("xyz", 1e5),
    seq_len(2e5) / 3
  )

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  expect_invisible(rws_write(x, file, compress = TRUE))
  expect_identical(rws_read(file), x)
  expect_identical(readBin(file, "raw", file.size(file)), rws_serialize(x, compress = TRUE))
})

test_that("a compressed data frame of many short columns round-trips through a file", {
  # A block of a few bytes and then a block for the column, some hundreds
  # of times over: far more than the file gathers before it writes.
  x <- as.data.frame(matrix(runif(600 * 512), nrow = 512))

  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))
  rws_write(x, file, compress = TRUE)
  expect_gt(file.size(file), 4 * 2^18)

  # Ahead of the comparison below: identical() fetches the row names, which
  # then look shared to a writer, and are written with an id from there on.
  expect_true(identical(readBin(file, "raw", file.size(file)), rws_serialize(x, compress = TRUE)))
  expect_identical(rws_read(file), x)

  # and as the workspace it would be saved in
  workspace <- new.env(parent = emptyenv())
  workspace$x <- x
  rws_save(file, workspace, compress = TRUE)

  target <- new.env(parent = emptyenv())
  rws_load(file, target)
  expect_identical(target$x, x)
})

test_that("the blocks of many short columns reach a compressed file in few writes", {
  skip_if(is.na(write_calls()), "the system keeps no count of writes")

  # Valgrind runs one thread at a time, and at the end of each time slice
  # passes the turn on by writing to a pipe of its own, which the system
  # counts as a write of the process.
  skip_if(under_valgrind(), "valgrind's own writes are counted")

  x <- as.data.frame(matrix(runif(600 * 512), nrow = 512))
  file <- tempfile(fileext = ".rws")
  on.exit(unlink(file))

  before <- write_calls()
  rws_write(x, file, compress = TRUE)
  writes <- write_calls() - before

  # Two blocks to a column, which come to six times what the file gathers
  # before it writes. One write to a block would be over a thousand.
  expect_gt(file.size(file), 4 * 2^18)
  expect_lt(writes, 60)
})

test_that("a long compressed write can be interrupted", {
  # A write looks for an interrupt only in what R notes of one, as Ctrl-C
  # does from outside of R. R for Windows has no way to send itself one.
  skip_if(.Platform$OS.type == "windows")
  # each attempt would wait a minute for an interrupt that never comes
  skip_if(!takes_sigint(), "this process ignores SIGINT, as one started with '&' does")

  workspace <- long_workspace()
  directory <- tempfile()
  dir.create(directory)
  on.exit(unlink(directory, recursive = TRUE))
  file <- file.path(directory, "workspace.rws")

  # Makes the file $3 once it is running, then sends the interrupt once the
  # write's temporary file is in the directory $1, so that the write has
  # begun, or gives up after 30 seconds.
  sender <- '
    : > "$3"
    i=0
    while [ "$i" -lt 3000 ]; do
      for f in "$1"/*; do
        if [ -e "$f" ]; then kill -INT "$2"; exit; fi
      done
      sleep 0.01
      i=$((i + 1))
    done
  '
  started <- tempfile()
  on.exit(unlink(started), add = TRUE)

  # The write starts only once the sender is running: on a machine busy
  # starting other processes, a shell can take longer to start than the
  # whole write takes. A write that is over before the interrupt comes
  # waits for it, so that none is left for later, and is tried again.
  for (attempt in 1:3) {
    unlink(started)
    system2(
      "sh",
      c("-c", shQuote(sender), "sh", shQuote(directory), Sys.getpid(), shQuote(started)),
      wait = FALSE
    )
    deadline <- Sys.time() + 30
    while (!file.exists(started) && Sys.time() < deadline)
      Sys.sleep(0.001)
    if (!file.exists(started))
      stop("the sender did not start within 30 seconds")

    # An interrupt that comes before the write is not the sender's, and is
    # left to R.
    saved <- FALSE
    tryCatch(
      {
        rws_save(file, workspace, compress = TRUE)
        saved <- TRUE
        Sys.sleep(60)
      },
      interrupt = function(condition) NULL
    )
    if (!saved)
      break
    unlink(file)
  }

  # A write that did not look would have finished, and left the file.
  expect_false(saved)
  expect_identical(list.files(directory, all.files = TRUE, no.. = TRUE), character())
})

test_that("a time limit takes effect once a compressed write is done", {
  workspace <- long_workspace()
  file <- tempfile(fileext = ".rws")
  on.exit({
    setTimeLimit()
    unlink(file)
  })

  # R looks at a time limit only where it runs its event handlers, which a
  # look for an interrupt in a write does not. The limit is reached during
  # the write, so it can stop no more than what comes after it.
  tryCatch(
    {
      setTimeLimit(elapsed = 0.005, transient = TRUE)
      rws_save(file, workspace, compress = TRUE)
      setTimeLimit()
    },
    error = function(condition) setTimeLimit()
  )
  loaded <- new.env(parent = emptyenv())
  rws_load(file, loaded)
  expect_identical(as.list(loaded, sorted = TRUE), as.list(workspace, sorted = TRUE))
})

test_that("a long compressed read can be stopped", {
  workspace <- long_workspace()
  file <- tempfile(fileext = ".rws")
  on.exit({
    setTimeLimit()
    unlink(file)
  })

  # R looks at a time limit where it looks for an interrupt. A read that
  # did not look would end with every binding made.
  rws_save(file, workspace, compress = TRUE)
  target <- new.env(parent = emptyenv())
  expect_error(
    {
      setTimeLimit(elapsed = 0.02, transient = TRUE)
      rws_load(file, target)
    },
    "time limit"
  )
  setTimeLimit()
  expect_lt(length(ls(target)), 40)
})

test_that("a read that ends in strings that repeat can be stopped", {
  # One vector of NA, in 65 blocks. Only with the last of them has as much
  # gone by as there is between two looks for an interrupt, and nothing
  # is left to read by then but strings that need no more than a look at
  # what was read before. The look for an interrupt has to come with them.
  workspace <- new.env(parent = emptyenv())
  workspace$x <- rep(NA_character_, 2^24 + 2^17)

  file <- tempfile(fileext = ".rws")
  on.exit({
    setTimeLimit()
    unlink(file)
  })

  rws_save(file, workspace, compress = TRUE)
  blocks <- written_blocks(readBin(file, "raw", file.size(file)))
  expect_identical(nrow(blocks), 65L)
  expect_lt(sum(blocks$size[1:64]), 16 * 2^20)

  # R does not look at the clock each time it is asked to look for an
  # interrupt, and a read here asks once. So the read is tried until one
  # is stopped before its binding is made: without the look, none is.
  # The limit of a read that was not stopped is taken back where it is
  # still no error for R to notice it, which it can at any time.
  stopped <- FALSE
  for (attempt in 1:30) {
    target <- new.env(parent = emptyenv())
    try(
      {
        setTimeLimit(elapsed = 0.01, transient = TRUE)
        rws_load(file, target)
        setTimeLimit()
      },
      silent = TRUE
    )
    setTimeLimit()

    stopped <- length(ls(target)) == 0L
    if (stopped)
      break
  }
  expect_true(stopped)
})

test_that("'compress' is checked", {
  file <- tempfile()
  expect_error(rws_serialize(1, compress = NA), "TRUE or FALSE")
  for (mode in list("zstd", "fas", "FAST", "", NA_character_, character(), c("fast", "none")))
    expect_error(rws_serialize(1, compress = mode), "none.*fast.*balanced.*compact")
  expect_error(rws_serialize(1, compress = c(TRUE, FALSE)), "TRUE or FALSE")
  expect_error(rws_write(1, file, compress = 1), "TRUE or FALSE")
  expect_error(rws_save(file, new.env(), compress = NULL), "TRUE or FALSE")
  expect_false(file.exists(file))
})

test_that("truncated compressed input is an error", {
  e <- new.env(parent = emptyenv())
  e$x <- c(a = 1)
  decimals <- c(NA, -0, round(seq_len(600) / 7, 2))
  x <- list(rep(1:4, 300), "a", quote(f(x)), e, sourceless_fn(), runif(600), decimals, sum)

  # Each cut gets a digest, so that the decoder is what finds it.
  stream <- without_digest(rws_serialize(x, compress = TRUE))
  for (n in seq_len(length(stream) - 1L))
    expect_error(rws_unserialize(with_digest(stream[seq_len(n)])), "rws: |unserialize|ReadItem|read")

  expect_error(rws_unserialize(with_digest(c(stream, as.raw(0)))), "trailing")
})

test_that("corrupt compressed input does not crash", {
  # As in the test for input that is not compressed, nothing here is stored
  # with R's own serialization.
  e <- new.env(parent = emptyenv())
  e$x <- c(a = 1)
  decimals <- c(NA, -0, round(seq_len(600) / 7, 2))
  x <- list(rep(c(1:4, NA), 300), c("a", "b", "a"), quote(f(x, y = 1)), e, sourceless_fn(), numeric(600), decimals, runif(600))

  # Each change gets a digest, so that the decoder reads it.
  stream <- without_digest(rws_serialize(x, compress = TRUE))
  for (i in seq_along(stream)) {
    for (value in as.raw(c(0, 1, 127, 128, 255))) {
      corrupt <- stream
      corrupt[[i]] <- value
      suppressMessages(suppressWarnings(try(rws_unserialize(with_digest(corrupt)), silent = TRUE)))
    }
  }

  succeed()
})

test_that("a block is written the way that is smallest with its header", {
  # The last element of each is a block of its own, which is two bytes
  # longer than the element when it is stored as it is. Compressed or
  # packed, the element comes out no larger, and the header does.
  vectors <- list(c(rep(1L, 65536), 2000000000L), c(numeric(32768), 1e300), c(numeric(32768), 123456789.123))
  for (x in vectors) {
    whole <- length(rws_serialize(x, compress = TRUE))
    rest <- length(rws_serialize(x[-length(x)], compress = TRUE))
    expect_lte(whole - rest, utils::object.size(x[[1]]) - utils::object.size(x[0]) + 2)
  }
})

test_that("a compressed block has to decode to the size it claims", {
  x <- strrep("abc", 1000)
  bytes <- rws_serialize(x, compress = TRUE)
  at <- length(file_header(bytes))

  # one block: its decoded size in two bytes, the method, the stored
  # size, and a Zstandard frame
  expect_identical(bytes[[at + 3L]], as.raw(0x01))
  expect_identical(as.integer(bytes[[at + 4L]]), length(without_digest(bytes)) - at - 4L)
  expect_identical(rws_unserialize(bytes), x)

  for (change in c(-1L, 1L)) {
    resized <- bytes
    resized[[at + 1L]] <- as.raw(as.integer(bytes[[at + 1L]]) + change)
    expect_error(rws_unserialize(redigest(resized)), "invalid compressed block")
  }

  # a frame without its magic number, and one cut short
  garbled <- bytes
  garbled[[at + 5L]] <- as.raw(0x00)
  expect_error(rws_unserialize(redigest(garbled)), "invalid compressed block")

  stream <- without_digest(bytes)
  short <- stream[-length(stream)]
  short[[at + 4L]] <- as.raw(as.integer(bytes[[at + 4L]]) - 1L)
  expect_error(rws_unserialize(with_digest(short)), "invalid compressed block")
})

test_that("a compressed block has no frame that adds nothing to it", {
  x <- strrep("abc", 1000)
  bytes <- rws_serialize(x, compress = TRUE)
  at <- length(file_header(bytes))
  stream <- without_digest(bytes)
  head <- stream[seq_len(at + 4L)]
  frame <- stream[-seq_len(at + 4L)]

  # Zstandard decodes the frames around such a frame as if it were not
  # there, so the block would read as it did
  resized <- function(frames) {
    head[[at + 4L]] <- as.raw(length(frames))
    with_digest(c(head, frames))
  }
  expect_identical(rws_unserialize(resized(frame)), x)
  for (empty in empty_frames()) {
    expect_error(rws_unserialize(resized(c(empty, frame))), "invalid compressed block")
    expect_error(rws_unserialize(resized(c(frame, empty))), "invalid compressed block")
  }

  # between the frames of a block that has one for each byte of an element
  x <- sin(seq_len(2000))
  bytes <- rws_serialize(x, compress = TRUE)
  expect_identical(zstd_frames(x), 8L)
  blocks <- written_blocks(bytes)
  block <- which(blocks$size == 16000)
  second <- frame_starts(bytes)[[2]]
  expect_true(second > blocks$payload[block])
  expect_true(identical(rws_unserialize(grown_block(bytes, block, second, raw())), x))
  for (empty in empty_frames())
    expect_error(rws_unserialize(grown_block(bytes, block, second, empty)), "invalid compressed block")
})

test_that("doubles packed as decimals are read where division is exact, and refused elsewhere", {
  plain <- rws_serialize(0.5, compress = FALSE)
  tag <- plain[[length(file_header(plain)) + 1L]]
  header <- file_header(rws_serialize(0.5, compress = TRUE))

  # A block with the tag of a vector of doubles and its length of one,
  # and at the end a block that ends the stream. Between them the double:
  # packed with no bits to an element, a power of ten, and a base of 5.
  items <- c(as.raw(c(0x02, 0x00)), tag, as.raw(0x01))
  end <- as.raw(c(0x01, 0x00, 0x1f))
  whole <- with_digest(c(header, items, as.raw(c(0x08, 0x40, 0x00, 0x00, 0x0a)), end))
  tenths <- with_digest(c(header, items, as.raw(c(0x08, 0x40, 0x00, 0x01, 0x0a)), end))

  expect_identical(rws_unserialize(whole), 5)
  if (packs_decimals())
    expect_identical(rws_unserialize(tenths), 0.5)
  else
    expect_error(rws_unserialize(tenths), "cannot be read exactly")

  # The largest and smallest bases, which are the last whole numbers
  # that all doubles up to them have exactly, and the ones past them.
  largest <- as.raw(c(rep(0x80, 7), 0x20))
  smallest <- as.raw(c(rep(0xff, 7), 0x1f))
  expect_identical(rws_unserialize(with_digest(c(header, items, as.raw(c(0x08, 0x40, 0x00, 0x00)), largest, end))), 2^53)
  expect_identical(rws_unserialize(with_digest(c(header, items, as.raw(c(0x08, 0x40, 0x00, 0x00)), smallest, end))), -2^53)

  # Two doubles that are both special, with a bit each to say which, and
  # one double that cannot be both.
  special <- writeBin(c(Inf, NA_real_), raw())
  pair <- c(as.raw(c(0x02, 0x00)), tag, as.raw(0x02))
  expect_identical(
    rws_unserialize(with_digest(c(header, pair, as.raw(c(0x10, 0x40, 0x81, 0x00, 0x00)), special, as.raw(0x01), end))),
    c(Inf, NA_real_)
  )
  expect_error(
    rws_unserialize(with_digest(c(header, items, as.raw(c(0x08, 0x40, 0x81, 0x00, 0x00)), special, as.raw(0x01), end))),
    "invalid packing"
  )

  above <- as.raw(c(0x82, rep(0x80, 6), 0x20))
  below <- as.raw(c(0x81, rep(0x80, 6), 0x20))
  expect_error(rws_unserialize(with_digest(c(header, items, as.raw(c(0x08, 0x40, 0x00, 0x00)), above, end))), "invalid packing")
  expect_error(rws_unserialize(with_digest(c(header, items, as.raw(c(0x08, 0x40, 0x00, 0x00)), below, end))), "invalid packing")
})

test_that("an unknown extended method cannot be read as an ordinary filter", {
  header <- file_header(rws_serialize(1, compress = TRUE))
  for (patches in c(FALSE, TRUE)) {
    header <- set_features(header, "patches", value = patches)
    # The high nibble alone would select patches.
    block <- with_digest(c(header, as.raw(c(0x08, 0x52, 0x04)), raw(16)))
    expect_error(rws_unserialize(block), "unknown compression method")
  }
})

test_that("shifted vectors and doubles that repeat far apart round-trip", {
  scope_envvars(compression_switches)
  set.seed(433)
  x <- random_integers(300000L)
  shifted <- list(x, x[-1L])
  values <- rnorm(5000L)
  repeated <- c(values, sample(values, 90001L, TRUE))
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(shifted, mode)
    expect_identical(rws_unserialize(bytes), shifted)

    # A one-column row dictionary would take these.
    Sys.setenv(RWS_MATRIX_ROWS = 0)
    bytes <- rws_serialize(repeated, mode)
    Sys.unsetenv("RWS_MATRIX_ROWS")
    expect_identical(rws_unserialize(bytes), repeated)
  }
})

test_that("the first unused length marker is read as a length", {
  header <- file_header(rws_serialize(1L, TRUE))
  marker <- as.raw(c(243, rep(255, 8), 1)) # UINT64_MAX - 12
  vector <- c(as.raw(12), marker, varints(65536L), as.raw(c(0, 31)))
  bytes <- with_digest(c(header, varints(length(vector)), as.raw(0), vector))
  expect_error(rws_unserialize(bytes), "length exceeds input size")
})

test_that("a block cannot claim to be larger than a block", {
  header <- file_header(rws_serialize(numeric(1e5), compress = TRUE))

  # a decoded size of 2^18 + 1, stored
  oversized <- with_digest(c(header, as.raw(c(0x81, 0x80, 0x10, 0x00)), raw(2^18 + 1)))
  expect_error(rws_unserialize(oversized), "invalid block size")

  empty <- with_digest(c(header, as.raw(c(0x00, 0x00))))
  expect_error(rws_unserialize(empty), "invalid block size")

  for (codec in 7:15) {
    unknown <- with_digest(c(header, as.raw(c(0x01, codec, 0x00))))
    expect_error(rws_unserialize(unknown), "unknown compression method")
  }
})

test_that("blocks with a filter that makes no sense are rejected", {
  header <- file_header(rws_serialize(1, compress = TRUE))
  block <- function(...) with_digest(c(header, as.raw(c(...)), raw(16)))

  # each block claims to decode to 8 bytes; the method byte has the filter
  # in its high four bits
  expect_error(rws_unserialize(block(0x08, 0x50)), "unknown block filter")
  expect_error(rws_unserialize(block(0x08, 0xf1, 0x04)), "unknown block filter")

  # Tag 11, the float32 filter, needs its feature bit.
  expect_error(rws_unserialize(block(0x08, 0xb0)), "unknown block filter")
  expect_error(rws_unserialize(block(0x08, 0xb1)), "unknown block filter")

  # shuffled, but not compressed
  expect_error(rws_unserialize(block(0x08, 0x10)), "invalid block")
  expect_error(rws_unserialize(block(0x08, 0x20)), "invalid block")

  # not a whole number of elements
  expect_error(rws_unserialize(block(0x06, 0x30, 0x01, 0x00)), "invalid block")
  expect_error(rws_unserialize(block(0x0c, 0x40, 0x01, 0x00, 0x00)), "invalid block")

  # integers packed with 33 bits each, and with two special elements
  expect_error(rws_unserialize(block(0x08, 0x30, 0x21, 0x00)), "invalid packing")
  expect_error(rws_unserialize(block(0x08, 0x30, 0x81, 0x00)), "invalid packing")

  # integers that start at 2^32 - 1
  expect_error(rws_unserialize(block(0x08, 0x30, 0x00, 0xfe, 0xff, 0xff, 0xff, 0x1f)), "invalid packing")

  # Doubles with more kinds of special element than there are codes, and
  # as many elements as kinds: two with no bits to an element, and three
  # with one, which is followed by the three bits.
  expect_error(rws_unserialize(block(0x10, 0x40, 0x80, 0x00, 0x00, rep(0x00, 16))), "invalid packing")
  expect_error(rws_unserialize(block(0x18, 0x40, 0xc1, 0x00, 0x00, rep(0x00, 24), 0x00)), "invalid packing")

  # doubles packed with 33 bits each, and divided by 10^10
  expect_error(rws_unserialize(block(0x08, 0x40, 0x21, 0x00, 0x00)), "invalid packing")
  expect_error(rws_unserialize(block(0x08, 0x40, 0x01, 0x0a, 0x00)), "invalid packing")

  # packed bits that claim to have been compressed from nothing
  expect_error(rws_unserialize(block(0x08, 0x31, 0x00, 0x00, 0x01)), "invalid block size")
})

test_that("a column of labels uses its own indices and the stream's strings", {
  scope_envvars(RWS_DIGITS = "0")
  set.seed(74)
  before <- sprintf("before-%05d", 1:10000)
  labels <- c(before[1], before[4096], "new", NA_character_)
  x <- sample(labels, 2^18 + 17, replace = TRUE)
  attr(x, "note") <- "new"
  values <- list(before, x, x, rev(x), c("new", before[4096]))
  bytes <- rws_serialize(values, compress = TRUE)
  expect_true(has_feature(bytes, "dictionaries"))
  # Even this far into the global string table the indices take two bits.
  expect_lt(length(bytes) - length(rws_serialize(before, compress = TRUE)), 2 * 0.26 * length(x))
  out <- rws_unserialize(bytes)
  expect_identical(out, values)
  expect_true(same_object(out[[2]], out[[3]]))
  expect_serialized_as_written(values, compress = TRUE)

  file <- tempfile()
  on.exit(unlink(file), add = TRUE)
  workspace <- list2env(list(a = before, b = x, c = x, d = "new"), parent = emptyenv())
  rws_save(file, workspace, compress = TRUE)
  target <- new.env(parent = emptyenv())
  expect_identical(rws_load(file, target), letters[1:4])
  expect_identical(target$b, x)
  expect_true(same_object(target$b, target$c))
  expect_identical(target$d, "new")
})

test_that("dictionary entries keep their encoding marks, missing values and empty strings", {
  set.seed(75)
  utf8 <- "\u00e9"
  latin1 <- iconv(utf8, "UTF-8", "latin1")
  bytes <- "\xff\xfe"
  Encoding(bytes) <- "bytes"
  labels <- c(utf8, latin1, bytes, "", "NA", NA_character_)
  x <- sample(labels, 10000, replace = TRUE)
  out <- rws_unserialize(rws_serialize(x, compress = TRUE))
  expect_identical(out, x)
  expect_identical(Encoding(out), Encoding(x))
  expect_identical(lapply(out, charToRaw), lapply(x, charToRaw))
})

test_that("the dictionary is bounded and falls back without changing the stream's ids", {
  scope_envvars(RWS_DIGITS = "0")
  set.seed(76)
  uses_dictionary <- function(x, compress = TRUE) {
    bytes <- rws_serialize(x, compress = compress)
    has_feature(bytes, "dictionaries")
  }
  labels <- sprintf("label-%04d", 1:4096)
  x <- c(labels, sample(labels, 2^16 - length(labels), replace = TRUE))
  expect_true(uses_dictionary(x))
  expect_false(uses_dictionary(x, compress = FALSE))
  expect_true(uses_dictionary(x[-length(x)]))
  expect_false(uses_dictionary(c(x, "one more")))
  expect_false(uses_dictionary(rep("only", 10000)))
  expect_false(uses_dictionary(rep(letters, each = 10000)))
  expect_false(uses_dictionary(sprintf("id-%d", 1:10000)))
  for (n in c(4095, 4096, 65535, 65536, 65537, 2 * 65536 + 1)) {
    y <- sample(letters, n, replace = TRUE)
    expect_identical(uses_dictionary(y), n >= 4096)
    expect_compressed_roundtrip(y)
  }
  expect_compressed_roundtrip(list("one more", c(x, "one more"), x, labels, "one more"))
})

test_that("a string dictionary needs its flag, a valid size and indices in range", {
  plain <- rws_serialize(1, compress = FALSE)
  plain[flags_byte] <- as.raw(bitwOr(as.integer(plain[flags_byte]), 4L))
  expect_error(rws_unserialize(plain), "dictionaries require compression")

  header <- file_header(rws_serialize(1, compress = TRUE))
  flagged <- header
  flagged[flags_byte] <- as.raw(bitwOr(as.integer(header[flags_byte]), 4L))
  # A stored block with three indices into a dictionary of 'a' and NA.
  item <- function(k = 2, index = 0L, prefix = flagged) {
    data <- c(
      as.raw(c(0x9d, 3, k, 0x0a, 0x61, 0)),
      writeBin(c(1L, index, 1L), raw()),
      as.raw(0x1f)
    )
    with_digest(c(prefix, as.raw(c(length(data), 0)), data))
  }
  expect_identical(rws_unserialize(item()), c(NA, "a", NA))
  expect_error(rws_unserialize(item(prefix = header)), "unexpected string dictionary")
  expect_error(rws_unserialize(item(0)), "dictionary size")
  expect_error(rws_unserialize(item(4)), "dictionary size")
  expect_error(rws_unserialize(item(index = 2L)), "dictionary index")
  expect_error(rws_unserialize(item(index = -1L)), "dictionary index")
})

test_that("strings that repeat fill a block as far as any strings do", {
  # A writer makes room for the ten bytes of the longest integer ahead of
  # each string, and cuts a block where there is less. With references of
  # one byte that is nine bytes short of a full block, and with every
  # other one of two bytes it is eight or nine.
  x <- rep(c("a", "b"), 3e5)
  blocks <- written_blocks(rws_serialize(x, compress = TRUE))
  expect_identical(blocks$size[1:2], rep(2^18 - 9, 2))
  expect_compressed_roundtrip(x)

  labels <- sprintf("label-%d", 1:100)
  x <- c(labels, rep(labels[c(1, 100)], 3e5))
  blocks <- written_blocks(rws_serialize(x, compress = TRUE))
  expect_identical(blocks$size[1:3], 2^18 - c(8, 9, 8))
  expect_compressed_roundtrip(x)
})

test_that("outliers can use the remaining special codes without changing their bits", {
  skip_if_not(packs_decimals(), "a build that packs decimals")
  n <- 32768L
  prices <- sample.int(100000L, n, TRUE) / 100
  for (value in list(1.23456789, -1e10, c(-0, 0.123456, Inf), c(NaN, NA_real_, 5e9))) {
    for (at in c(1L, 12345L, n - 5L)) {
      x <- prices
      x[at + seq_along(rep(value, 2L)) - 1L] <- rep(value, 2L)
      expect_compressed_roundtrip(x)
      expect_identical(packings(x)$special, as.numeric(length(value)))
      expect_lt(compression_ratio(x), 18 / 64)
    }
  }
  expect_compressed_roundtrip(c(prices, replace(prices, 1:4, c(-0, Inf, NaN, 1.23456789)), prices))
})

test_that("a short column can save bytes even with few uses per label", {
  scope_envvars(RWS_DIGITS = "0")
  set.seed(94)
  before <- sprintf("id-%05d", 1:12000)
  labels <- c(before[9000:9299], "fresh", NA_character_)
  x <- structure(sample(rep(labels, 6)), note = "short")
  values <- list(before, x, "fresh", rev(x), before[1:2])
  expect_compressed_roundtrip(values)
  bytes <- rws_serialize(values, TRUE)
  expect_true(has_feature(bytes, "dictionaries"))
  expect_gt(.Call(rws:::r_rws_diagnostics, values)[["dict_used"]], 0)

  runs <- rep(letters, each = 100L)
  expect_false(has_feature(rws_serialize(runs, TRUE), "dictionaries"))
  expect_compressed_roundtrip(list(runs, before, x))
  expect_identical(.Call(rws:::r_rws_diagnostics, runs)[["dict_cost"]], 1)
})

test_that("diagnostics account for exactly the compressed stream", {
  scope_envvars(RWS_DIGITS = "0")
  set.seed(101)
  diagnose <- function(x) {
    bytes <- rws_serialize(x, TRUE)
    stats <- .Call(rws:::r_rws_diagnostics, x)
    categories <- c("metadata", "numeric", "character", "native", "raw", "mixed")
    expect_identical(sum(stats[categories]), as.numeric(length(bytes)))
    expect_identical(sum(stats[grepl("_bytes$", names(stats))]), length(without_digest(bytes)) - as.numeric(length(file_header(bytes))))
    expect_identical(sum(stats[grepl("_blocks$", names(stats))]), as.numeric(nrow(written_blocks(bytes))))
    expect_identical(bytes, rws_serialize(x, TRUE))
    stats
  }
  x <- sample(letters, 65536, TRUE)
  stats <- diagnose(list(integer(65536), runif(32768), x, letters, 1:10, random_raw(2^18)))
  expect_gt(stats[["pack_exceptions"]], 0)
  expect_gt(stats[["dict_short"]], 0)
  expect_identical(stats[["dict_used"]], 1)
  expect_gt(stats[["dict_reference_estimate"]], stats[["dict_index_estimate"]])
  expect_gt(stats[["mixed"]], 0)
  expect_gt(stats[["character"]], 0)
  expect_gt(stats[["raw"]], 0)
  expect_gt(diagnose(rep(letters, 1000))[["dict_periodic"]], 0)
  expect_gt(diagnose(sprintf("id-%05d", 1:6000))[["dict_limit"]], 0)
  expect_gt(diagnose(rep(c(-1e12, 1e12), 1000))[["pack_width"]], 0)
  if (packs_decimals()) {
    # The original range is too wide. Only the outlier plan can pack it.
    prices <- sample.int(100000L, 32768, TRUE) / 100
    prices[12345] <- -1e10
    stats <- diagnose(prices)
    expect_identical(stats[["decimal_plans"]], 1)
    expect_identical(stats[["packed_blocks"]] + stats[["repacked_blocks"]], 1)
    expect_identical(stats[["pack_lost"]], 0)

    constant <- rep(0.5, 32768)
    packed <- packings(constant)
    expect_identical(packed$exponent, 1)
    expect_identical(diagnose(constant)[["decimal_plans"]], as.numeric(sum(packed$exponent > 0)))
  }

  # The rows of a wide matrix are counted as they are written, not as they
  # are measured: see rws_start_parts().
  scope_envvars(RWS_MATRIX_ROWS = "1")
  wide <- matrix(sample.int(30000L, 48L), 48L, 8192L)
  other <- sample.int(length(wide), length(wide) / 10L)
  wide[other] <- wide[other] + sample.int(1000L, length(other), TRUE)
  expect_true(has_feature(rws_serialize(wide, TRUE), "wide"))
  diagnose(wide)
})

test_that("Numeric palettes preserve distinct bit patterns", {
  set.seed(97)
  scope_envvars(RWS_PALETTE = "1")
  compare <- function(x) {
    Sys.unsetenv("RWS_PALETTE")
    before <- rws_serialize(x, TRUE)
    Sys.setenv(RWS_PALETTE = "1")
    expect_true(identical(rws_unserialize(before), x, num.eq = FALSE, single.NA = FALSE))
    after <- rws_serialize(x, TRUE)
    expect_gt(.Call(rws:::r_rws_diagnostics, x)[["palette_blocks"]], 0)
    expect_lt(length(after), length(before))
    expect_true(identical(rws_unserialize(after), x, num.eq = FALSE, single.NA = FALSE))
    expect_serialized_as_written(x, TRUE)
    after <- set_features(after, "palette", value = FALSE)
    expect_error(rws_unserialize(redigest(after)), "unknown block filter")
  }
  values <- c(runif(1000L), 0, -0, Inf, -Inf, NA_real_, NaN, -NaN)
  compare(sample(values, 65539, TRUE))
  compare(sample(c(NA_integer_, sample.int(2^30, 507)), 65536, TRUE))
  expect_compressed_roundtrip(list(runif(32768), sample.int(100L, 65536, TRUE)))
  expect_compressed_roundtrip(sample(runif(2049), 131072, TRUE))
})

test_that("palettes keep first-use order and check the last index at both widths", {
  scope_compression_test(RWS_PALETTE = 1)
  set.seed(264)
  ids <- c(0:8, sample(0:8, 8194L, TRUE))
  for (values in list(sample.int(2^30, 9L), c(runif(5), -0, 0, NA_real_, NaN))) {
    x <- values[ids + 1L]
    bytes <- rws_serialize(x)
    blocks <- written_blocks(bytes)
    expect_identical(blocks$filter[2], "palette")
    payload <- c(writeBin(9L, raw(), size = 2), writeBin(values, raw()), packed_codes(ids, 4))
    at <- blocks$payload[2] - 1L
    expect_identical(bytes[at + seq_along(payload)], payload)
    expect_identical(writeBin(rws_unserialize(bytes), raw()), writeBin(x, raw()))

    # An odd number of four-bit indices leaves one in the last byte.
    bytes[at + length(payload)] <- as.raw(9)
    expect_error(rws_unserialize(redigest(bytes)), "invalid palette index")
  }
})

test_that("Ordered integers and exact decimals can use adjacent differences", {
  set.seed(98)
  scope_envvars(RWS_DELTA = "1")
  compare <- function(x) {
    Sys.setenv(RWS_DELTA = 0)
    before <- rws_serialize(x, TRUE)
    Sys.setenv(RWS_DELTA = "1")
    expect_true(identical(rws_unserialize(before), x, num.eq = FALSE, single.NA = FALSE))
    after <- rws_serialize(x, TRUE)
    expect_gt(.Call(rws:::r_rws_diagnostics, x)[["delta_blocks"]], 0)
    expect_lt(length(after), length(before))
    expect_true(identical(rws_unserialize(after), x, num.eq = FALSE, single.NA = FALSE))
    expect_serialized_as_written(x, TRUE)
    after <- set_features(after, "delta", value = FALSE)
    expect_error(rws_unserialize(redigest(after)), "unknown block filter")
  }
  ids <- cumsum(sample.int(8L, 131079, TRUE))
  compare(ids)
  compare(replace(ids, c(10L, 9000L, 65536L), NA_integer_))
  if (packs_decimals())
    compare((1e11 + ids) / 100)
  compare(as.integer(seq_len(65536) * 11L))
  expect_compressed_roundtrip(c(-2147483647L, 2147483647L, ids, NA_integer_))
  expect_compressed_roundtrip(c(-0, Inf, ids / 10, NA_real_, NaN, runif(40000)))
  expect_compressed_roundtrip(sample(ids))
})

test_that("integer deltas preserve signed differences and partial groups of codes", {
  scope_compression_test(RWS_DELTA = 1)
  set.seed(264)
  # Only the first group contains the minimum and only the tail contains
  # the maximum. Losing either would leave a two-bit range.
  steps <- sample(-2:0, 8197L, TRUE)
  steps[256L] <- -3L
  steps[length(steps)] <- 1L
  x <- cumsum(c(-100L, steps))
  bytes <- rws_serialize(x)
  blocks <- written_blocks(bytes)
  expect_identical(blocks$filter[2], "delta")
  codes <- packed_codes(steps + 3L, 3)
  expect_identical(bytes[blocks$payload[2] + 18L + seq_along(codes)], codes)
  expect_identical(rws_unserialize(bytes), x)

  # The span needs all 32 bits. Move the minimum through all four lanes
  # and put the maximum at the end of each possible tail.
  for (n in 8192:8195) {
    offsets <- sample(1:3, n, TRUE)
    offsets[n - 7L] <- 0L
    offsets[n] <- 4L
    wide <- as.integer(cumsum(c(-1500000000, 350000 + offsets)))
    for (sign in c(1L, -1L)) {
      bytes <- rws_serialize(sign * wide)
      blocks <- written_blocks(bytes)
      expect_identical(blocks$filter[2], "delta")
      codes <- packed_codes(if (sign > 0) offsets else 4L - offsets, 3)
      expect_identical(bytes[blocks$payload[2] + 18L + seq_along(codes)], codes)
      expect_identical(rws_unserialize(bytes), sign * wide)
    }
  }

  # The minimum is in the first group and the maximum in a later one.
  offsets <- sample(1:3, 8192L, TRUE)
  offsets[7L] <- 0L
  offsets[1000L] <- 4L
  wide <- as.integer(cumsum(c(-1500000000, 350000 + offsets)))
  for (sign in c(1L, -1L)) {
    bytes <- rws_serialize(sign * wide)
    blocks <- written_blocks(bytes)
    expect_identical(blocks$filter[2], "delta")
    codes <- packed_codes(if (sign > 0) offsets else 4L - offsets, 3)
    expect_identical(bytes[blocks$payload[2] + 18L + seq_along(codes)], codes)
    expect_identical(rws_unserialize(bytes), sign * wide)
  }

  # The missing value does not advance the predictor.
  expect_compressed_roundtrip(append(x, NA_integer_, after = 4096L))
  # Subtracting in 32 bits would make the two huge jumps look like
  # small steps that fit in the same few bits as the rest.
  edge <- -2147483647L
  extremes <- c(edge, -edge, edge, edge + cumsum(steps + 3L))
  expect_false(any(written_blocks(rws_serialize(extremes))$filter == "delta"))
  expect_compressed_roundtrip(extremes)
})

test_that("delta headers and reconstructed ranges are checked independently", {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "delta")
  delta <- function(bits = 0, exponent = 0, missing = 0, first = 0L, real = FALSE, codes = raw()) {
    # Eight elements starting at 'first', with a minimum difference of one.
    start <- writeBin(c(first, 0L, 1L, 0L), raw())
    payload <- c(start, as.raw(c(bits, exponent, missing)), codes)
    tag <- if (real) 0x8d else 0x8c
    block <- if (real) c(64, 0xa0) else c(32, 0x90)
    with_digest(c(header, as.raw(c(2, 0, tag, 8, block, length(payload))), payload, as.raw(c(1, 0, 31))))
  }
  expect_identical(rws_unserialize(delta()), 0:7)
  expect_identical(rws_unserialize(delta(real = TRUE)), as.numeric(0:7))
  expect_error(rws_unserialize(delta(bits = 1)), "invalid delta packing")
  expect_error(rws_unserialize(delta(codes = raw(1))), "invalid delta packing")
  expect_error(rws_unserialize(delta(bits = 33)), "invalid delta packing")
  expect_error(rws_unserialize(delta(exponent = 1)), "invalid delta packing")
  expect_error(rws_unserialize(delta(exponent = 10, real = TRUE)), "invalid delta packing")
  expect_error(rws_unserialize(delta(1, missing = 1, real = TRUE, codes = raw(1))), "invalid delta packing")
  expect_error(rws_unserialize(delta(missing = 2)), "invalid delta packing")
  expect_error(rws_unserialize(delta(first = 2147483647L)), "delta outside numeric range")
})

test_that("large and long-tailed dictionaries have bounded chunks and explicit escapes", {
  scope_envvars(RWS_LARGE_DICTIONARIES = "1", RWS_DIGITS = "0")
  set.seed(95)
  labels <- sprintf("id-%05d", 1:12000)
  large <- sample(rep(labels[1:5500], 11))
  tail <- sample(c(sample(c(letters, NA_character_), 53000, TRUE), labels))
  for (x in list(large, tail, c(large, tail, labels), c(rep(large, 2), NA_character_))) {
    attr(x, "note") <- "chunked"
    expect_identical(.Call(rws:::r_rws_diagnostics, x)[["dict_chunked"]], 1)
    bytes <- rws_serialize(x, TRUE)
    expect_true(has_feature(bytes, "chunks"))
    expect_identical(rws_unserialize(bytes), x)
    expect_serialized_as_written(x, TRUE)
    bytes[flags_byte] <- as.raw(bitwAnd(as.integer(bytes[flags_byte]), 239L))
    expect_error(rws_unserialize(redigest(bytes)), "dictionary size")
  }
  expect_compressed_roundtrip(list(tail, tail, labels, rev(large)))
  expect_false(has_feature(rws_serialize(labels, TRUE), "chunks"))
})

test_that("the index of a large dictionary does not cut later text off from earlier text", {
  scope_envvars(compression_switches)
  set.seed(432)
  word <- function(n, size) vapply(seq_len(n), function(i) paste(sample(letters, size, TRUE), collapse = ""), "")

  # As in the github_events workspace of tools/workspaces.R (#432): the
  # links repeat the ids, and between the two is a column that takes a
  # large dictionary. Its index is a block with a filter.
  ids <- word(9000, 24)
  people <- word(5000, 10)
  authors <- sample(c(rep(people[1:1500], 5), people[1501:5000]))
  links <- paste0("https://example.org/items/", ids)
  x <- list(ids, authors, links)

  kept <- rws_serialize(x, "compact")
  expect_true(bitwAnd(as.integer(kept[flags_byte]), 0x10L) != 0L)
  expect_true(passes_filter(kept))
  expect_true(identical(rws_unserialize(kept), x))

  Sys.setenv(RWS_LARGE_DICTIONARIES = 0)
  ordinary <- rws_serialize(x, "compact")
  expect_false(bitwAnd(as.integer(ordinary[flags_byte]), 0x10L) != 0L)
  expect_lt(length(kept), length(ordinary))
})

test_that("a large dictionary is kept only where its index is smaller than the references", {
  scope_envvars("RWS_LARGE_DICTIONARIES", RWS_DIGITS = "0")
  compact_size <- function(x, value) {
    if (is.na(value))
      Sys.unsetenv("RWS_LARGE_DICTIONARIES")
    else
      Sys.setenv(RWS_LARGE_DICTIONARIES = value)
    bytes <- rws_serialize(x, "compact")
    expect_identical(rws_unserialize(bytes), x)
    length(bytes)
  }

  # Words that come in phrases, as in a text. References to them are a
  # byte or two each, which Zstandard takes much further where they
  # repeat. Before it, they look larger than an index of 12 bits a word,
  # and after it they are far smaller (#432).
  set.seed(432)
  vocabulary <- sprintf("w%05d", sample.int(99999L, 25000L))
  common <- 1 / (seq_along(vocabulary) + 30)
  phrases <- matrix(sample(vocabulary, 12000, TRUE, prob = common), nrow = 4)
  text <- as.vector(phrases[, sample(3000, 50000, TRUE, prob = 1 / (1:3000 + 5))])
  Sys.unsetenv("RWS_LARGE_DICTIONARIES")
  expect_false(has_feature(rws_serialize(text, "compact"), "chunks"))
  expect_identical(compact_size(text, NA), compact_size(text, "0"))

  # Labels in no order still take a dictionary. So does the first region
  # of a column that goes on to hold the text: each region is decided on
  # its own, and a dictionary for the later ones made this column larger
  # than it is with none at all.
  labels <- sample(rep(sprintf("id-%05d", 1:5500), 11))
  expect_lt(compact_size(labels, NA), 0.95 * compact_size(labels, "0"))
  mixed <- c(labels, text[1:100000])
  Sys.unsetenv("RWS_LARGE_DICTIONARIES")
  expect_true(has_feature(rws_serialize(mixed, "compact"), "chunks"))
  expect_lt(compact_size(mixed, NA), compact_size(mixed, "0"))

  # References that repeat those of an earlier region take next to
  # nothing, which the trial of a later region sees and the first cannot.
  # A dictionary for every region made this column 2.8 times the size of
  # its first third.
  expect_lt(compact_size(rep(labels, 3), NA), 2.3 * compact_size(labels, NA))

  # New strings are part of both trials, a block at a time: here they
  # come to more than one block, and one of them is longer than a block.
  long <- sample(c(labels, strrep("a", 300000), sprintf("%0100d", 1:3000), NA))
  Sys.unsetenv("RWS_LARGE_DICTIONARIES")
  expect_true(has_feature(rws_serialize(long, "compact"), "chunks"))
  expect_lt(compact_size(long, NA), compact_size(long, "0"))

  # The indices of a region are the only integers of a character vector
  # without attributes, so they are its blocks with a filter, whichever
  # one the search for integers chose. These are over thousands of
  # labels in no order, which no search writes without one.
  dictionaries <- function(x) {
    Sys.unsetenv("RWS_LARGE_DICTIONARIES")
    bytes <- rws_serialize(x, "compact")
    expect_identical(rws_unserialize(bytes), x)
    sum(written_blocks(bytes)$filter != "none")
  }

  # After two trials that keep a dictionary, the rest of the column goes
  # by the estimate. The second region here has the pairs of the first in
  # another order, which is enough of the same for a trial and too little for
  # references to gain by it. The third has 27 labels, and 12,000 strings
  # used once that follow its indices in the order of the rows.
  region <- function() sample(rep(sprintf("id-%05d", 1:5500), 12))[1:65536]
  first <- region()
  pairs <- as.vector(matrix(first, nrow = 2)[, sample(32768)])
  tail <- sample(c(sample(c(letters, NA_character_), 53000, TRUE), sprintf("rare-%05d", 1:12000)))
  # The last repeats the first, and is not tried any more.
  x <- c(first, pairs, tail, first)
  expect_identical(dictionaries(x), 4L)
  expect_identical(compact_trials(x)[["dict_trial_rows"]], 16384 + 65536)

  # One repeated NA costs a byte per reference and needs zero bits
  # per index. After 32 bytes of framing the saving must be at least
  # another 32 for a third region to get a dictionary.
  two <- c(first, region())
  expect_identical(compact_trials(two)[["dict_trial_rows"]], 16384)
  expect_identical(dictionaries(c(two, rep(NA_character_, 64))), 2L)
  expect_identical(dictionaries(c(two, rep(NA_character_, 65))), 3L)

  # The second trial is of what a region gains from ordinary references
  # before it, for the regions after it. Those of the first trial stand
  # for them whatever lies between: a region of other strings, or a
  # string longer than the writer looks back.
  expect_identical(dictionaries(c(first, sprintf("%040d", 1:65536), first, first)), 1L)
  expect_identical(dictionaries(c(first[-1], strrep("b", 2^21), first, first)), 1L)

  # One label in a fifth of the rows, among strings used once. That is few
  # repeats for a dictionary, and the look at some of the rows that comes
  # before anything else has to find enough of them.
  rare <- sample(c(sprintf("key-%06d", 1:52000), rep("none", 13536)))
  expect_identical(dictionaries(rare), 1L)
  expect_lt(compact_size(rare, NA), compact_size(rare, "0"))
})

test_that("a trial of part of a region sees the phrases of the rows before it", {
  # Contexts take the words in fewer bytes than either.
  scope_envvars("RWS_LARGE_DICTIONARIES", RWS_DIGITS = "0", RWS_CONTEXTS = "0")
  # Words of which a share comes in phrases, after a vector that has all of
  # them, so that the column is references alone.
  set.seed(827)
  vocabulary <- sprintf("w%05d", sample.int(99999L, 25000L))
  common <- 1 / (seq_along(vocabulary) + 5)^1.15
  phrases <- matrix(sample(vocabulary, 18000L, TRUE, prob = common), nrow = 3L)
  sizes <- function(share) {
    text <- phrases[, sample(6000L, 43690L, TRUE, prob = 1 / (1:6000 + 5))]
    loose <- runif(ncol(text)) >= share
    text[, loose] <- sample(vocabulary, 3L * sum(loose), TRUE, prob = common)
    x <- list(sample(vocabulary), as.vector(text))
    vapply(c("1", "0"), function(value) {
      Sys.setenv(RWS_LARGE_DICTIONARIES = value)
      bytes <- rws_serialize(x, "compact")
      expect_true(identical(rws_unserialize(bytes), x))
      length(bytes)
    }, 0L)
  }

  few <- sizes(0.3)
  expect_lt(few[["1"]], 0.95 * few[["0"]])

  # Zstandard matches the references of the phrases, and an index would
  # take more. Compressed on their own, a quarter of the rows hold too few
  # of the phrases twice to show that.
  many <- sizes(0.6)
  expect_identical(many[["1"]], many[["0"]])
})

test_that("a trial matches blocks of text to one another only where the writer does", {
  scope_envvars("RWS_LARGE_DICTIONARIES", RWS_DIGITS = "0", RWS_TEXT_PREFIX = "0")
  # Long labels that share most of their characters with one further back
  # than a block, which balanced mode does not match them to.
  set.seed(827)
  pool <- replicate(1000L, paste(sample(c(letters, 0:9), 90L, TRUE), collapse = ""))
  x <- rep(paste0(sprintf("%06d-", 1:16384), rep_len(pool, 16384L)), each = 4L)
  size <- function(x, value, mode) {
    Sys.setenv(RWS_LARGE_DICTIONARIES = value)
    bytes <- rws_serialize(x, mode)
    expect_identical(rws_unserialize(bytes), x)
    length(bytes)
  }
  expect_lt(size(x, "1", "balanced"), 0.8 * size(x, "0", "balanced"))
  expect_lt(size(x, "1", "compact"), 0.8 * size(x, "0", "compact"))

  # Nor in the trial of a region that repeats some of the first one, whose
  # first block alone is matched to that.
  labels <- sample(rep(sprintf("id-%05d", 1:5500), 12))[1:65536]
  second <- sub("^", "b", x)
  second[1:13107] <- labels[1:13107]
  x <- c(labels, second, sub("^", "c", x))
  expect_lt(size(x, "1", "balanced"), 0.9 * size(x, "0", "balanced"))
  expect_lt(size(x, "1", "compact"), 0.9 * size(x, "0", "compact"))
})

test_that("a dictionary of new labels may take a little more in its trial", {
  scope_envvars("RWS_LARGE_DICTIONARIES", RWS_DIGITS = "0")
  # Words of which a share comes in pairs. The trial puts a dictionary just
  # behind the references for both of these.
  text <- function(vocabulary, skew, share, n) {
    common <- 1 / (seq_along(vocabulary) + 5)^skew
    pairs <- matrix(sample(vocabulary, 12000L, TRUE, prob = common), nrow = 2L)
    words <- pairs[, sample(6000L, n / 2, TRUE, prob = 1 / (1:6000 + 5))]
    loose <- runif(ncol(words)) >= share
    words[, loose] <- sample(vocabulary, 2L * sum(loose), TRUE, prob = common)
    as.vector(words)
  }
  size <- function(x, value) {
    Sys.setenv(RWS_LARGE_DICTIONARIES = value)
    bytes <- rws_serialize(x, "compact")
    expect_true(identical(rws_unserialize(bytes), x))
    length(bytes)
  }

  # The words are new, and get lower numbers from a dictionary that has the
  # most common ones first.
  set.seed(827)
  vocabulary <- sprintf("w%05d", sample.int(99999L, 8000L))
  new <- text(vocabulary, 1.15, 0.28, 65536L)
  expect_lt(size(new, "1"), 0.98 * size(new, "0"))

  # How much more does not depend on how long the words are.
  new <- text(vocabulary, 1.15, 0.6, 65536L)
  expect_identical(size(new, "1"), size(new, "0"))
  new[40000L] <- strrep("a", 2^22)
  expect_identical(size(new, "1"), size(new, "0"))

  # The stream has these words, so a dictionary changes nothing about their
  # numbers. This one would make the column larger.
  set.seed(827)
  vocabulary <- sprintf("w%05d", sample.int(99999L, 25000L))
  known <- list(sample(vocabulary), text(vocabulary, 1, 0.62, 262144L))
  expect_true(size(known, "1") <= size(known, "0"))
})

test_that("few rows are compressed to choose a dictionary for each region", {
  scope_envvars(compression_switches, RWS_DIGITS = "0")
  rows <- function(x) compact_trials(x)[["dict_trial_rows"]]
  planned <- function(x) compact_trials(x)[["dict_planned_rows"]]
  set.seed(827)

  # Nearly every string is a new one, which a look at some of them shows.
  keys <- sample(sprintf("key-%06d", 1:70000))
  expect_identical(planned(keys), 0)
  expect_identical(rows(keys), 0)

  # Subjects in much the same order at every visit, after enough strings for
  # a reference to take three bytes. The stretches that are looked at would
  # have none of the subjects twice if they were evenly spaced. Contexts
  # would plan the dictionary once more, to compare themselves with it.
  subjects <- sample(sprintf("subject-%05d", 1:8360))
  visits <- replicate(8, subjects[apply(matrix(1:8360, 10), 2, sample)])[1:65536]
  Sys.setenv(RWS_CONTEXTS = "0")
  expect_identical(planned(list(keys, visits)), 65536)
  expect_identical(rows(list(keys, visits)), 16384)
  Sys.unsetenv("RWS_CONTEXTS")

  # Seasons in the order of the players need no trial, as the estimate is far
  # ahead. In a data frame a quarter of the first region is tried against
  # coded indices, and not again to write it.
  seasons <- sample(1:10, 26000, TRUE)
  players <- data.frame(
    season = sequence(seasons),
    player = rep(sprintf("player-%05d", seq_along(seasons)), seasons),
    stringsAsFactors = FALSE
  )
  expect_gt(nrow(players), 131072L)
  expect_true(has_feature(rws_serialize(players, "compact"), "chunks"))
  expect_identical(rows(players$player), 0)
  expect_identical(rows(players), 16384)
  Sys.setenv(RWS_LARGE_DICTIONARIES = "0")
  expect_true(has_feature(rws_serialize(players, "compact"), "large_contexts"))
  Sys.unsetenv("RWS_LARGE_DICTIONARIES")

  # A short region is tried with at least 4,096 of its rows.
  labels <- sample(rep(sprintf("id-%05d", 1:5500), 12))[1:65536]
  few <- sample(rep(sprintf("few-%04d", 1:2000), 5))
  expect_identical(rows(few), 4096)

  # A second region that repeats nothing of the first is not tried.
  expect_identical(rows(c(labels, sub("id", "no", sample(labels)))), 16384)

  # A region that repeats the first is tried too, all of it, and decides for
  # the rest.
  expect_identical(rows(rep(labels, 4)), 16384 + 65536)
  expect_identical(rows(c(labels, rep_len(labels[1:128], 2048))), 16384 + 2048)

  # So is one that comes after a region with labels of its own.
  others <- sub("id", "no", sample(labels))
  apart <- c(labels, others, labels, labels, labels)
  expect_identical(rows(apart), 16384 + 65536)
  size <- function(x) length(rws_serialize(x, "compact"))
  expect_lt(size(apart), 1.1 * size(c(labels, others, labels)))

  # Or one that repeats the region before it, and not the first.
  later <- c(labels, others, others)
  expect_identical(rows(c(later, others, others)), 16384 + 65536)
  expect_lt(size(c(later, others, others)), 1.1 * size(later))
  later <- c(labels, rep(NA_character_, 65536), others, others)
  expect_lt(size(c(later, others, others)), 1.1 * size(later))

  # A region near the limit of what counts as repeating is tried or not
  # whatever the addresses of its strings are.
  near <- vapply(letters[1:8], FUN.VALUE = 0, function(letter) {
    first <- sub("id", letter, labels)
    second <- sub("id", paste0(letter, "-no"), others)
    second[1:10224] <- first[1:10224]
    rows(c(first, second))
  })
  expect_identical(length(unique(near)), 1L)

  # Runs of the first string of all are pairs like any others.
  runs <- others
  runs[1:8192] <- "zero"
  zeros <- vapply(1:8, FUN.VALUE = 0, function(i) {
    rows(list("zero", c(sample(labels), runs)))
  })
  expect_identical(zeros, rep(16384, 8))
  expect_identical(rows(list("zero", c(runs, runs))), 16384 + 65536)

  # One in 16 pairs of a short region is not rounded down: 4 of 78 are too
  # few, and 5 are enough. These are among the last of the first region,
  # which no others hide.
  short <- function(pairs) {
    c(labels[65520 + 0:pairs], rep(sprintf("last-%d", 1:3), length.out = 78 - pairs))
  }
  tails <- vapply(4:5, FUN.VALUE = 0, function(pairs) rows(c(labels, short(pairs))))
  expect_identical(tails, c(16384, 16384 + 79))

  # And so is one that repeats only part of the first, wherever that is.
  half <- sub("id", "or", sample(labels))
  half[1:32768] <- labels[1:32768]
  expect_identical(rows(c(labels, half)), 16384 + 65536)
  expect_lt(size(c(labels, half, half)), 1.1 * size(c(labels, half)))
})

test_that("a dictionary of every label is weighed by the breaks in its index", {
  scope_envvars("RWS_LARGE_DICTIONARIES", RWS_DIGITS = "0")
  rows <- function(x) compact_trials(x)[["dict_trial_rows"]]
  size <- function(x, value = NA) {
    if (is.na(value))
      Sys.unsetenv("RWS_LARGE_DICTIONARIES")
    else
      Sys.setenv(RWS_LARGE_DICTIONARIES = value)
    bytes <- rws_serialize(x, "compact")
    expect_identical(rws_unserialize(bytes), x)
    length(bytes)
  }

  # Players with a row or a few for each. Packed, the index takes more than
  # the references do, but it only stays or goes on to the next label.
  set.seed(827)
  ids <- sprintf("player-%05d", sample(99999L, 30000L))
  runs <- function(rows, n) rep(ids, 1 + rpois(length(ids), rows - 1))[seq_len(n)]
  grouped <- runs(2.2, 32768L)
  expect_lt(size(grouped), 0.7 * size(grouped, "0"))
  expect_identical(rows(grouped), 0)

  # Some rows can be out of place, up to a point.
  broken <- function(share) {
    at <- sample(length(grouped), share * length(grouped))
    replace(grouped, at, sample(unique(grouped), length(at), TRUE))
  }
  few <- broken(0.02)
  expect_lt(size(few), 0.85 * size(few, "0"))
  many <- broken(0.2)
  expect_identical(size(many), size(many, "0"))

  # With few labels used twice, the estimate is not far enough ahead to go
  # without a trial.
  Sys.unsetenv("RWS_LARGE_DICTIONARIES")
  expect_identical(rows(runs(1.2, 4096L)), 4096)

  # The estimate for a column holds for that one alone.
  labels <- sample(rep(sprintf("id-%05d", 1:5500), 12))[1:65536]
  Sys.unsetenv("RWS_LARGE_DICTIONARIES")
  expect_identical(rows(list(grouped, labels)), 16384)

  # Orders and their lines, in the same order. References to strings that the
  # file has in that order take little, and a dictionary has them as well.
  keys <- replicate(6000L, paste(sample(c(0:9, letters[1:6]), 32, TRUE), collapse = ""))
  lines <- list(keys, rep(keys, 1 + rpois(length(keys), 2)))
  expect_identical(size(lines), size(lines, "0"))

  # One label in most of the rows, and others twice, too few in a row to be
  # worth an index of them all. Strings follow the index of just the one, so
  # that needs a trial.
  most <- rep("none", 65536L)
  at <- seq(4L, by = 16L, length.out = 3500L)
  most[at] <- most[at + 1L] <- ids[1:3500]
  most[60001:61000] <- ids[4001:5000]
  Sys.unsetenv("RWS_LARGE_DICTIONARIES")
  expect_identical(rows(list(sprintf("other-%05d", 1:9000), "none", most)), 16384)
})

test_that("Sparse numeric patches keep the exact bytes of exceptions", {
  set.seed(96)
  scope_envvars(RWS_PATCHES = "1")
  compare <- function(x) {
    Sys.unsetenv("RWS_PATCHES")
    before <- rws_serialize(x, TRUE)
    Sys.setenv(RWS_PATCHES = "1")
    expect_true(identical(rws_unserialize(before), x, num.eq = FALSE, single.NA = FALSE))
    after <- rws_serialize(x, TRUE)
    expect_gt(.Call(rws:::r_rws_diagnostics, x)[["patches_blocks"]], 0)
    expect_lt(length(after), length(before))
    expect_true(identical(rws_unserialize(after), x, num.eq = FALSE, single.NA = FALSE))
    expect_serialized_as_written(x, TRUE)
    after <- set_features(after, "patches", value = FALSE)
    expect_error(rws_unserialize(redigest(after)), "unknown block filter")
  }
  counts <- sample.int(511L, 65536, TRUE)
  compare(replace(counts, c(1L, 777L, 65536L), c(NA_integer_, -2000000000L, 2000000000L)))
  if (packs_decimals()) {
    prices <- sample.int(100000L, 32768L, TRUE) / 100
    special <- c(-0, pi, Inf, -Inf, NA_real_, NaN, -NaN, 1.23456789)
    for (k in c(4L, 8L))
      compare(replace(prices, seq_len(k), rep_len(special, k)))

    # When all the exceptions fit in the first child, splitting can
    # beat patches. A discarded patch must leave no feature bit behind.
    for (k in c(64L, 1024L)) {
      clustered <- replace(prices, seq_len(k), rep_len(special, k))
      Sys.unsetenv("RWS_PATCHES")
      split <- rws_serialize(clustered, TRUE)
      Sys.setenv(RWS_PATCHES = "1")
      expect_identical(rws_serialize(clustered, TRUE), split)
      expect_compressed_roundtrip(clustered)
      stats <- .Call(rws:::r_rws_diagnostics, clustered)
      expect_identical(stats[["patches_blocks"]], 0)
      expect_identical(sum(stats[1:6]), as.numeric(length(split)))
      expect_identical(sum(written_blocks(split)$size == 8192), 32L)

      # Distributed exceptions leave many children with a wide range.
      at <- as.integer(seq.int(1025L, length(prices), length.out = k))
      compare(replace(prices, at, rep_len(special, k)))
    }
    expect_compressed_roundtrip(replace(prices, 1:1025, pi))
    expect_compressed_roundtrip(replace(prices, 1:3, special[1:3]))
  }
  control <- replace(sample.int(100L, 65536, TRUE), 1L, 2000000000L)
  expect_compressed_roundtrip(list(control, counts, runif(32768), random_integers(65536)))
})

test_that("patch records must describe valid positions and lengths", {
  header <- file_header(rws_serialize(1L, TRUE))
  header <- set_features(header, "patches")
  patched <- function(a = 0, b = 7, count = 2, bits = 0, extra = raw()) {
    # Eight zeros, with two four-byte replacements.
    payload <- c(
      raw(8), as.raw(c(0, bits, count, 0)),
      as.raw(c(a, 0)), writeBin(100L, raw()),
      as.raw(c(b, 0)), writeBin(-7L, raw()), extra
    )
    with_digest(c(header, as.raw(c(2, 0, 0x8c, 8, 32, 0x50, length(payload))), payload, as.raw(c(1, 0, 31))))
  }
  expect_identical(rws_unserialize(patched()), c(100L, integer(6), -7L))
  expect_identical(
    rws_unserialize(patched(bits = 1, extra = as.raw(2))),
    c(100L, 1L, integer(5), -7L)
  )
  expect_error(rws_unserialize(patched(1, 7, bits = 1, extra = as.raw(2))), "invalid patch position")
  expect_error(rws_unserialize(patched(extra = raw(1))), "invalid patch parameters")
  expect_error(rws_unserialize(patched(count = 0)), "invalid patch parameters")
  expect_error(rws_unserialize(patched(count = 9)), "invalid patch parameters")
  expect_error(rws_unserialize(patched(bits = 33)), "invalid patch parameters")
  expect_error(rws_unserialize(patched(2, 2)), "invalid patch position")
  expect_error(rws_unserialize(patched(3, 2)), "invalid patch position")
  expect_error(rws_unserialize(patched(0, 8)), "invalid patch position")
})

test_that("a stream marks all the numeric filters selected across its blocks", {
  scope_compression_test()
  options <- c("RWS_PALETTE", "RWS_DELTA", "RWS_PATCHES", "RWS_PREDICT")
  set_compression_switches("1", options)
  set.seed(112)
  counts <- sample.int(511L, 65536L, TRUE)
  counts[1:2] <- c(1L, 511L)
  counts[c(101, 30001, 60001)] <- c(NA_integer_, -2000000000L, 2000000000L)
  x <- list(
    sample(runif(1000L), 32768L, TRUE),
    cumsum(sample.int(8L, 65536L, TRUE)),
    counts,
    as.double(sample.int(10000L, 32768L, TRUE)) * 3600
  )
  bytes <- rws_serialize(x, TRUE)
  stats <- .Call(rws:::r_rws_diagnostics, x)
  expect_true(all(stats[c("palette_blocks", "delta_blocks", "patches_blocks")] > 0))
  expect_gt(stats[["predict_blocks"]], 0)
  for (name in c("patches", "palette", "delta", "predict"))
    expect_true(has_feature(bytes, name))
  expect_serialized_as_written(x, TRUE)
  Sys.unsetenv(options)
  expect_true(identical(rws_unserialize(bytes), x, num.eq = FALSE, single.NA = FALSE))
})

test_that("the text experiment compares frames and leaves numeric and raw payloads alone", {
  set.seed(93)
  text <- paste(sample(c(letters, state.name), 40000, TRUE), collapse = " ")
  values <- list(runif(32768), sample(runif(50), 65536, TRUE), charToRaw(text))
  encode <- function(x) rws_serialize(x, TRUE)
  scope_envvars("RWS_TEXT_ZSTD")
  before <- lapply(values, encode)
  fast <- encode(text)
  Sys.setenv(RWS_TEXT_ZSTD = "1")
  expect_identical(lapply(values, encode), before)
  expect_lt(length(encode(text)), length(fast))
  expect_compressed_roundtrip(list(text, values, text, seq_len(35) / 3))
})

test_that("compact compares text frames even when small payloads share a block", {
  scope_compression_test()
  set.seed(200)
  text <- paste(sample(c(letters, state.name), 20000, TRUE), collapse = " ")
  mixed <- list(text, 1L)
  # The same bytes as two buffered raw vectors only have a few tags.
  raw <- list(charToRaw(substr(text, 1, 50000)), charToRaw(substring(text, 50001)))
  encode <- function(x) rws_serialize(x, "compact")
  before <- encode(mixed)
  payload <- encode(raw)
  Sys.unsetenv("RWS_TEXT_ZSTD")
  bytes <- encode(mixed)
  expect_lt(length(bytes), length(before))
  expect_identical(rws_unserialize(bytes), mixed)
  expect_identical(encode(raw), payload)
})

test_that("compact skips the text trial above a quarter of atomic data", {
  scope_compression_test()
  set.seed(200)
  text <- paste(sample(c(letters, state.name), 20000, TRUE), collapse = " ")
  # Two buffered payloads together cross a quarter of the total when
  # each exceeds a sixth of the text. Leave room for tags and lengths.
  n <- nchar(text, type = "bytes") %/% 6L
  below <- list(text, raw(n - 256L), raw(n - 256L))
  above <- list(text, raw(n + 256L), raw(n + 256L))
  encode <- function(x) rws_serialize(x, "compact")
  small <- encode(below)
  large <- encode(above)
  Sys.unsetenv("RWS_TEXT_ZSTD")
  bytes <- encode(below)
  expect_lt(length(bytes), length(small))
  expect_identical(rws_unserialize(bytes), below)
  expect_identical(encode(above), large)
  expect_identical(rws_unserialize(large), above)
})

test_that("compact compression compares encodings again when the distribution changes", {
  set.seed(6)
  n <- block_length(1L)
  x <- c(sample.int(16L, n, TRUE), sample.int(13L, 7 * n, TRUE))
  compact <- rws_serialize(x, "compact")
  expect_lt(length(compact), length(rws_serialize(x, TRUE)))
  expect_identical(rws_unserialize(compact), x)
  for (v in list(runif(n), sample(runif(64), n, TRUE), c(x, NA_real_, -0, Inf), random_raw(n))) {
    b <- rws_serialize(v, "compact")
    expect_true(identical(rws_unserialize(b), v, num.eq = FALSE, single.NA = FALSE))
    expect_true(length(b) <= length(rws_serialize(v, TRUE)))
  }

  file <- tempfile()
  rws_write(x, file, "compact")
  expect_identical(rws_read(file), x)
  rws_save(file, list2env(list(x = x)), "compact")
  target <- new.env()
  rws_load(file, target)
  expect_identical(target$x, x)
  unlink(file)
})

test_that("local changes can justify the headers of smaller blocks", {
  n <- 32768L
  prices <- sample.int(100000L, n, TRUE) + 0
  prices[c(100, 9000, 18000, 31000)] <- c(pi, -pi, sqrt(2), exp(1))
  expect_compressed_roundtrip(prices)
  expect_lt(compression_ratio(prices), 18 / 64)
  blocks <- written_blocks(rws_serialize(prices, compress = TRUE))
  expect_identical(sum(blocks$size == 8192), 32L)
  stats <- .Call(rws:::r_rws_diagnostics, prices)
  expect_identical(sum(stats[grepl("_blocks$", names(stats))]), as.numeric(nrow(blocks)))
  expect_identical(sum(stats[1:6]), as.numeric(length(rws_serialize(prices, TRUE))))

  ranges <- c(sample.int(31L, n, TRUE), 1000000L + sample.int(31L, n, TRUE))
  expect_lt(compression_ratio(ranges), 6 / 32)
  expect_compressed_roundtrip(c(ranges, ranges, ranges[1:50001]))
  noise <- rnorm(n)
  expect_identical(nrow(payload_blocks(noise)), 1L)
  expect_compressed_roundtrip(c(noise, prices, prices[1:12345], noise))
})

test_that("subdivision preserves borrowing of unchanged regions", {
  set.seed(91)
  x <- random_integers(65536L)
  x[1:512] <- sample.int(2^27, 512L, TRUE)
  expect_identical(nrow(payload_blocks(x)), 1L)
  expect_identical(borrowed_size(x, TRUE), 2^18)
  expect_compressed_roundtrip(x)
  y <- c(as.numeric(sample.int(100000L, 16384L, TRUE)), random_doubles(16384L))
  expect_identical(nrow(payload_blocks(y)), 0L)
  expect_identical(borrowed_size(y, TRUE), 2^17)
  expect_compressed_roundtrip(y)
})

test_that("a block is split only if its smallest encoding takes a thirty-second of it", {
  # Each run of 4,096 doubles has a range of its own, which a block of
  # 32,768 bytes packs alone. With two values to a run the whole block
  # already comes to under a thirty-second of its size and stays whole,
  # although its split would be smaller: see tools/subdivision.md.
  set.seed(1)
  runs <- rep(seq_len(8L) * 100000L, each = 4096L)
  two <- as.numeric(runs + sample.int(2L, 32768L, TRUE))
  three <- as.numeric(runs + sample.int(3L, 32768L, TRUE))
  for (mode in c("balanced", "compact")) {
    bytes <- rws_serialize(two, mode)
    blocks <- written_blocks(bytes)
    expect_identical(sum(blocks$size == 32768), 0L)
    expect_lt(blocks$written[blocks$size == 2^18], 2^18 / 32)
    expect_identical(rws_unserialize(bytes), two)

    bytes <- rws_serialize(three, mode)
    blocks <- written_blocks(bytes)
    expect_identical(sum(blocks$size == 32768), 8L)
    expect_identical(sum(blocks$size == 2^18), 0L)
    expect_identical(rws_unserialize(bytes), three)
  }
})
