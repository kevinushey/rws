# Stream boundaries and checksums

A file or raw vector contains one stream. The end marker must consume
the last decoded byte. For compressed input the last block must also
consume the last stored byte before the digest. An eight-byte digest
ends the stream, and no bytes may follow it. This catches a second
stream appended by mistake, a stream cut short and, through the digest,
a changed byte that still has a valid encoding.

[#304](https://github.com/kevinushey/rws/issues/304) required one
stream per input and deferred the checksum: the cost of hashing depends
heavily on the data, and a check at the end came too late to prevent a
workspace load from installing bindings.
[#347](https://github.com/kevinushey/rws/issues/347) asked to revisit
it, and made `rws_load()` assign nothing until it has read the end
marker, so a digest checked there stops a damaged load before any
assignment. The format was still provisional, so the digest went into
the format itself. No feature bit announces it, and every stream has one.

## What the digest covers

The digest is XXH64 with seed zero, from the copy of xxHash that the
bundled Zstandard already contains, stored little-endian. It covers
every stored byte before it, in two parts:

1. everything after the feature bitmap, as it is stored: the versions of
   rws and R, the encoding name, the blocks or uncompressed content and the end marker;
2. the bytes from the magic through the bitmap, including the content
   type, version and bitmap length (`11 + bitmap length` bytes, at most
   266).

A writer to a file rewrites the bitmap once the last block is out, as
the last flush can still choose a method that needs a feature. Hashing
the header last lets it hash everything else as it goes, without
reading the file back.

## Why XXH64

The writer and the reader of a file hash it in pieces, so the hash has
to have a streaming interface that is fast in pieces of any size. XXH64
hashes about 25 GB/s that way on an M4 Pro, and needs nothing beyond
what Zstandard bundles.

XXH3 was tried and was slower in rws. One call over 16 MB took 0.34 ms,
twice as fast as XXH64. Its streaming functions took 0.87 to 0.91 ms,
against 0.66 ms for XXH64, whether compiled with Zstandard, in a file of
their own or with `__attribute__((flatten))` on rws's wrappers. Forcing
inlining helped one call over everything, which a file never makes, and
did not help upstream xxHash 0.8.4 at all. How fast XXH3 streams depends
on what the compiler inlines, so a build was slower than with XXH64 for
every uncompressed case timed. Using it would need a different
definition, such as hashing fixed pieces of the stream with single
calls, with buffers to assemble them.

Other candidates were not tried. Hashes such as wyhash and rapidhash
have no streaming interface. Those built on AES instructions need a
check at run time on x86-64. CRC32C needs code for each platform, and
carry-less multiplication to be faster than XXH64. BLAKE3 and the
cryptographic hashes are several times slower on one core, and the
digest only has to catch accidental damage.

## Where it is checked

A raw vector is all in memory, so `rws_unserialize()` checks it right
after validating the header. A newer version or an unknown feature is
reported as such. A damaged raw vector is reported before anything in
it is decoded, so no wrapper method runs and no package is loaded.

A file is hashed as it is read. The reader takes the header up to the
end of the bitmap on its own, keeps it, and hashes everything after it
as it comes in. It stops reading the stream where the digest starts,
going by the size of the file when it was opened. After the end marker,
it reads the digest and compares. A damaged file can therefore still
fail in the decoder first. Either way `rws_load()` has assigned nothing
yet, since it reads the end of the stream before assigning, and no
package has been loaded and no unwrap method has run for it: the reader
checks a file early where it would do that, as the next section says.

Hashing every file before decoding it was considered and not taken, as
it reads the file twice. For the uncompressed draws below, reading the
file again and hashing it took 128% of the time of a load without a
digest.

## What a file is checked ahead of

Bytecode, builtins and ALTREP vectors are stored as R's `serialize()`
writes them, and R's `unserialize()` reads them back. It can crash on
bytes that R did not write, and allocates whatever a length in them
asks for. Of the 1,064 single-bit changes to the 133 such bytes of
`tests/fixtures/v2/objects.rws`, 16 crashed R
([#621](https://github.com/kevinushey/rws/issues/621)). So before the
first such item of a file, the reader hashes the rest of the file,
compares the digest and seeks back to where it was. It still hashes
what it goes on to read, and compares again at the end: what it returns
is what it hashed.

The reader does the same before other code that a file can make it run
([#718](https://github.com/kevinushey/rws/issues/718)), unless it has
done so already:

- before it looks up the unwrap method of a wrapped object, which can
  load a package, and calls it with what it read;
- before `..getNamespace()`, which loads a namespace that is not loaded;
- before `findPackageEnv()`, which attaches a package that is not
  attached.

One changed bit could otherwise run an unwrap method on a value that was
never written, or load a package that the file did not name.

Only a file with such an item pays for this, and only for the bytes
after the first one. These are minimums of 40 runs in milliseconds on
an Apple M4 Pro with R 4.6.1, with both builds in one R process as
below. The base build is `722c7db`. Each file holds a list of a
compiled function and the data, in one order or the other.

| Data | Mode | File MB | Function last | Function first |
| --- | --- | ---: | ---: | ---: |
| Draws | none | 16.0 | 1.72 → 1.76 (+2%) | 1.75 → 3.09 (+77%) |
| Draws | fast | 14.1 | 5.22 → 5.24 (+0%) | 5.31 → 6.56 (+23%) |
| Draws | balanced | 14.1 | 5.27 → 5.28 (+0%) | 5.27 → 6.41 (+22%) |
| Flights | none | 32.0 | 7.60 → 7.47 (-2%) | 8.49 → 11.55 (+36%) |
| Flights | fast | 5.1 | 11.90 → 11.65 (-2%) | 12.53 → 12.81 (+2%) |
| Flights | balanced | 3.4 | 13.69 → 13.71 (+0%) | 13.18 → 13.46 (+2%) |

A wrapped object or a namespace in the place of the function costs the
same: 1.66 → 2.88 ms and 1.73 → 2.85 ms ahead of the uncompressed draws,
and 5.16 → 6.25 ms and 5.26 → 6.36 ms ahead of the balanced ones, with
`d58ce73` as the base build. The read ahead takes a buffer of 256 KiB and
the state of a second hash, whatever the size of the file: one of 800 MB
that starts with a wrapped object took 170 ms rather than 90 to read, with
the same peak of 832 MB. A namespace that is loaded already is only looked
up, and could be left out. It is not, as that would seldom matter: a file
with a function of a package has compiled code, and is checked early for
that. Of 16 workspaces of `tools/workspaces.R` that could be built without
a download, 6 were, and namespaces add 1.

That is 0.06 to 0.1 ms per MB of file after the function, about half
of it for hashing those bytes a second time. A reader that stopped
hashing once the digest had matched would save that half, and would no
longer notice a file that changes while it is read.

A damaged length can ask for more memory than there is, and R's error
would then hide the damage
([#866](https://github.com/kevinushey/rws/issues/866)). So the reader also
compares a file before it allocates a vector of more than 64 MiB that is
over four times the size of the file. Reading the rest of the file again
then takes little time next to filling the vector. Below that, a length
can still ask for up to four times the size of a file, which for a very
large one can be more than there is.

The reader makes the same comparison before two errors that damage can
cause and that are not an `rws_corrupt_error`: a QR decomposition that
does not come back as it was saved, and a file that holds a workspace
where an object is read, or the reverse. A string with a zero byte in
it, which R cannot hold, is refused as corrupt, from a file or from
memory.

A damaged file can still end in another error before its digest is
compared. A changed version byte or feature bitmap can read as a newer
format, an `rws_unsupported_error`, as in a raw vector, whose header is
validated first. A build that cannot restore some numbers exactly, such
as one that does not replay every QR decomposition, reports that as an
`rws_unsupported_error` when it finds them, damaged or not. The errors
of R code that runs while a file is read, such as the loading of a
package or an unwrap method, keep their classes too, but that code runs
only for a file that has matched its digest. A warning that strings
cannot be translated from the encoding that the header names can come
before that: a calling handler runs for it, and `options(warn = 2)` makes
an error of it.

## Cost

The digest costs about 0.65 ms per 16 MB on this Mac, wherever it is
computed: the bundled XXH64 hashes about 25 GB/s. That is small beside
compression, and large beside copying uncompressed doubles, which is
nearly all that their serialization does. A raw vector of uncompressed
doubles took three times as long to read back, and its file nearly
twice as long to load.

These are minimums of 15 runs in milliseconds on an Apple M4 Pro with
R 4.6.1. The build without the digest is `f6b2f9c`. Both builds were
loaded into one R process and called alternately in random order, on
the inputs described below.

| Data | Mode | Serialize | Unserialize | Save | Load |
| --- | --- | ---: | ---: | ---: | ---: |
| Flights | none | 6.10 → 7.37 (+21%) | 4.63 → 6.04 (+30%) | 13.05 → 14.14 (+8%) | 6.09 → 7.48 (+23%) |
| Flights | fast | 21.56 → 21.92 (+2%) | 11.02 → 11.47 (+4%) | 23.20 → 23.83 (+3%) | 11.22 → 11.61 (+3%) |
| Flights | balanced | 35.05 → 35.72 (+2%) | 13.44 → 13.57 (+1%) | 36.91 → 36.55 (-1%) | 13.75 → 13.99 (+2%) |
| Draws | none | 0.26 → 0.90 (+252%) | 0.26 → 0.86 (+234%) | 3.11 → 3.31 (+7%) | 0.95 → 1.69 (+77%) |
| Draws | fast | 9.31 → 9.92 (+7%) | 3.82 → 4.36 (+14%) | 10.50 → 10.92 (+4%) | 4.81 → 5.22 (+8%) |
| Draws | balanced | 9.38 → 10.05 (+7%) | 3.80 → 4.30 (+13%) | 10.45 → 11.09 (+6%) | 4.70 → 5.18 (+10%) |

## Measurements before the digest

These are medians in milliseconds on macOS arm64 with R 4.6.1, measured
before the digest was added. They were taken in separate processes, and
put the load of uncompressed draws at 1.84 ms rather than 0.95 ms. Save
and load are ordinary workspace file operations. The hash columns time
a separate pass of the bundled XXH64 over bytes already in memory.

| Data | Mode | File bytes | Save | Load | Hash file bytes | Hash raw vector |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Flights | none | 32,004,813 | 15.37 | 9.65 | 1.369 | 1.363 |
| Flights | fast | 5,073,658 | 24.41 | 14.46 | 0.226 | 0.225 |
| Flights | balanced | 3,726,394 | 38.29 | 15.50 | 0.166 | 0.166 |
| Flights | compact | 2,241,805 | 426.91 | 37.36 | 0.105 | 0.105 |
| Draws | none | 16,000,055 | 3.67 | 1.84 | 0.718 | 0.717 |
| Draws | fast | 14,120,031 | 11.09 | 4.84 | 0.616 | 0.617 |
| Draws | balanced | 14,120,031 | 11.23 | 5.21 | 0.624 | 0.620 |
| Draws | compact | 14,120,031 | 38.44 | 4.87 | 0.636 | 0.626 |

The inputs were `list(flights = nycflights13::flights)` and, after
`set.seed(304)`, `list(draws = matrix(rnorm(2000000), ncol = 20))`.
For each mode, save `list2env(x)` and load into a fresh environment.
Serialize the list itself for the raw vector.
