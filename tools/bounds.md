# Checking that accesses stay in bounds

The bounds checker looks for reads and writes that can go past the
memory a pointer was given. **The library still has unproved checks.**
See [Where it stands](#where-it-stands) for the current totals.
[The borrows checker](borrows.md) checks how long pointers are used.

## Running it

With Cargo and clang on the path, run these commands from the repository
root. The Rust checker and its regression tests run without Python.

```sh
cd tools/bounds-proof
cargo run --release --locked -- --only rws-decompress --stats
cargo run --release --locked -- --stats
cargo test --release --locked
```

The first command checks one file. The second checks the whole library.
The checker exits with status 1 when it reports unproved checks and 2
on a command-line or compilation error. It runs separately from the R
package build and CI.

- `--only` matches part of a file name. Notes from all files are still
  available to the selected sources.
- `--quick` stops after clang. Otherwise the Rust prover takes up the
  remaining checks, with up to 30 seconds per function. Use `--seconds`
  to change the limit or `--seconds inf` to remove it. Checks that time
  runs out on count as unproved.
- `--reach` looks for [unreachable checks](#whether-a-proof-means-anything).
- `--keep DIR` keeps the original, instrumented and optimized LLVM IR.
- Set `CLANG` or pass `--clang` to select the compiler. Pass additional
  C compiler flags as a single string with `--flags`.

### Regression tests and Python reference

Both suites read the same C and LLVM cases in
[`tools/bounds-proof/tests/fixtures`](bounds-proof/tests/fixtures).
Each entry in `cases.txt` names a directory of C files compiled together.
Mark each line that should be reported with `//!` at the end. The tests
also run every case in reachability mode. The direct LLVM cases cover
instructions that clang could simplify away in the C tests.

The original Python checker is available from the repository root.

```sh
python tools/test-bounds.py
python tools/bounds.py --only rws-decompress --stats
python tools/test-bounds.py --prover compare
python tools/bounds.py --prover compare --seconds inf --stats
```

The first two commands need only Python and clang. The Python driver
also accepts `--prover rust` to use a persistent Rust worker per process.
With `--prover compare` it sends both provers the same IR and checks the
exact set of unproved test numbers for each function. Use `--seconds inf`
so a timeout in one prover cannot cause a mismatch. To compare the two
drivers as well, run the native and Python commands with the same flags
and compare their reports and the `*.ll.tests.ll` files in separate
`--keep` directories.

### Timing the checker

From the repository root, use the same clang for each run.

```sh
cargo run --release --locked --manifest-path tools/bounds-proof/Cargo.toml -- --seconds inf --timings --stats
python tools/bounds.py --seconds inf --timings --stats
python tools/bounds.py --prover rust --seconds inf --timings --stats
```

The timings go to standard error. Proof time includes distributing
functions and collecting results. Total time also includes compiling,
instrumenting and optimizing the library and writing the report. Both
are wall times and exclude the Cargo build.

On an arm64 Mac with Apple clang 21, Python 3.15.3 and Rust 1.89.0,
three runs per configuration with ten workers gave the following medians.
All reports were identical. Clang left checks in 345 functions.

| Driver | Prover | Proof time | Total time |
|---|---|---:|---:|
| Python | Python | 30.37 s | 35.74 s |
| Python | Rust | 3.82 s | 9.31 s |
| Rust | Rust | 4.36 s | 7.89 s |

## How it works

1. Clang writes the LLVM IR of a source without optimizing it. The checker
   gives each pointer two numbers, how far it is into its object and how
   large that is, and puts a test ahead of each access.
2. Clang optimizes that. A test that it can prove is gone afterwards.
3. The prover looks at each test that is left. It collects what has
   to hold on the way there and around each loop, and looks for a
   contradiction in whole numbers. It does this for what clang does not:
   columns of a matrix, several elements at once, a width that is a variable.
4. What neither proves is reported.

For example, the varint encoder writes one byte for every seven bits
it shifts out of a 64-bit integer, followed by one last byte. The prover
checks that every trip around the loop shifts out at least seven bits
and that the value has enough bits left to go around again. This bounds
the number of bytes written even when clang moves the loop test.

When clang subtracts a byte offset by multiplying an index by a negative
stride and adding the result to the buffer size, the intermediate value
can wrap. The prover uses the ordinary difference only when it can show
that the buffer has at least that many bytes.

The checker measures space for an array in whole elements. It divides
the bytes left by the element size before comparing with a proposed count.
Multiplying the count by the size first could let a wrapped product pass.
This applies at calls, at pointer field assignments and at returns.
On arm64, clang can pass a large struct by value as a pointer to a copy.
When the parameter is a struct and the debug information says to follow
the pointer (`DW_OP_deref`), the checker uses the size of that struct.

Clang can test for either of two adjacent filter tags by masking off the
low bit. It can also subtract the end of a range and compare unsigned.
The prover relates both tests to the original tag, so that a minimum
length for a range of tags applies to the corresponding metadata reads.
For a block length, clang can instead subtract the minimum and compare
the unsigned difference with the number of allowed lengths. The prover
accounts for wraparound in both forms.

A function such as `hex_key()` can return zero in many places. When
clang combines these returns, the prover considers up to twelve paths
into the same block. At a call, only a `range` attribute on the return
value bounds the result. An argument can have a range of its own.

Each function that other sources can call, or that has a note, is looked at
by itself. Other functions are looked at where they are called, and need no
notes unless clang leaves them as they are. The signature and notes of a
static function apply only in the source that defines it.

## The notes

They are in `src/rws-bounds.h` and empty in every build.

| Note | Says |
|---|---|
| `RWS_CONSTANT(name)`, `RWS_VALUE(name)` | let clang evaluate a named constant and use it in a note |
| `RWS_HAS(n)` | the field points to `n` elements, or is `NULL` |
| `RWS_UNTIL(field)` | what the field points to ends where `field` points |
| `RWS_AT_MOST(n)` | the field is never more than `n` |
| `RWS_WHERE(claim)` | the unsigned field and the other fields in the claim satisfy it together |
| `RWS_FIXED` | the field is not changed once the struct was made |
| `RWS_INITIALIZES(p, field)` | the function may set the fixed field `p->field` while it is zero |
| `RWS_TAKES(p, n)` | the function is given `n` elements at `p`, or `NULL` |
| `RWS_REQUIRES(claim)` | this is so when the function is called |
| `RWS_PRESERVES(p, field)` | on every normal return, `p->field` has the value it had at entry |
| `RWS_STEADY(p)` | nothing changes the struct at `p` while the function runs |
| `RWS_RETURNS(n)` | what the function returns has `n` elements, or is `NULL` |
| `RWS_RETURNS_AT_MOST(n)` | the unsigned result is at most `n` |
| `RWS_RETURNS_ZERO_OR_AT_LEAST(n)` | the unsigned result is zero or at least `n` |
| `RWS_ENSURES(claim)`, `RWS_ENSURES_IF_TRUE(claim)` | this is so once it has returned |
| `RWS_TABLE_BOUND(table, i, claim)` | `i` is in range and the claim holds for every row of this constant array of structs |
| `RWS_EACH_BELOW(p, n)` | each element that is set or read through the variable `p` is less than `n` |
| `RWS_GHOST(...)` | code that only the checker has |
| `RWS_BOUND(claim)` | this is so; in a loop, each time that the code comes here |
| `RWS_ROOM(p)` | within one of these claims: the bytes that there are at `p` |
| `RWS_TRUSTED_BOUND(claim, why)` | this is so, for a reason the checker cannot see |

All but the last and `RWS_STEADY()` are checked as well as used: what a
function requires where it is called, what it ensures where it returns, and
what a field or an element has where it is set. A reader of a block inside a
block works in the output of the outer one, so that `work` has a size that no
field says. `work_room` is a ghost for that.

A field carrying `RWS_WHERE()` is set after the fields it depends on.
In a struct initializer, several tags can follow the same length. The
checker defers the length check until each tag is set, provided no call
or read of a member intervenes. A subsequent change to the length must
also satisfy the notes on those tags.

For `RWS_PRESERVES()` the checker first follows the struct pointer in
the unoptimized IR. It can follow local pointer slots, a pointer in a
local helper struct and direct calls in the same source. Calls into
other sources need a matching field contract or a pointer to `const`.
If no use can change the field, that settles the check. Otherwise the
checker compares its value on entry and at every normal return. This
also covers a function that changes the field and restores it.

For `RWS_TABLE_BOUND()` the checker verifies the index and evaluates the
claim on each row of the original initializer. Ordinary lookups see a
constant array of the same type with unknown contents and the checked
relation at the given index. This keeps clang from folding tests on two
fields into unrelated tests on the index.

The outer reader starts with `work_room` zero. If the header says there
are blocks, `rws_reader_start_blocks()` sets it. Both that function and
`rws_read_header()`, which calls it, have `RWS_INITIALIZES(r, work_room)`.
The field must be zero at the call and at the assignment. Other calls
preserve the fixed value. A function returning a new struct by value
sets its own fields, as `inner_reader()` does.

Notes are not a reason to write code in another way. Where a loop is not
proved, say with `RWS_BOUND()` what holds each time around it. A ghost that
counts down what is left is easier to prove than a product. Where that is not
enough, `RWS_TRUSTED_BOUND()` says why it is so. Nothing looks at that reason
again, so make the claim no wider than it has to be: if it takes a check that
came before, have it hold only where that check passed.

## Whether a proof means anything

Notes that contradict each other would prove everything. `--reach` puts a
test that can fail in the place of each one, and reports those that are
"proved" even so. The cases are checked that way on every run. Look at
what it says after adding notes. Some of it is harmless: code that is dead in
this build, and what comes after a line that is reported.

## What it takes for granted

- No object exceeds 2^60 bytes. The largest possible element count is
  that many bytes divided by the size of one element.
- A pointer to anything but bytes that has no note is to one object.
- A function that is not given a struct does not change it, and one that is
  given a pointer to `const` does not write through it.
- A struct that a function is given lies in no buffer that it writes to.
  Typed accesses to a nested struct stay within that member. A pointer
  loaded from an unrelated member does not alias the enclosing struct.
- R's vectors are as long as `XLENGTH()` says each time. For ordinary
  vector types `Rf_allocVector()` returns the requested length, and
  `PROTECT()` returns the same object. The checker recognizes R API calls
  through the runtime table by member index or by the byte offsets in
  clang's debug information.
- `errno` is one C `int`. `fread()` returns at most the requested number
  of elements. `readlinkat()` returns at most the requested number of
  bytes or returns −1. A string passed to `strlen()` includes its
  terminating byte. The checker uses that fact for an otherwise unknown
  extent, leaving explicit bounds on a prefix alone.
- The checker skips Zstandard and its wrappers. It takes for granted
  that `rws_zstd_compress()`, `rws_zstd_text()`, `rws_zstd_raw_frame()`
  and `rws_zstd_match()` return at most the destination capacity.
- What a field with a note is set to is looked at where that is done. Whoever
  sets a pointer and its number sets the number first. The checker also
  handles `{ pointer, count }` when the next store sets that pointer's
  count in the same object.
- Nothing but the variable that `RWS_EACH_BELOW()` names is used to set those
  elements, and each of them was set before it is read.

It does not look at null pointers, memory that was never set, or whether
what a function of R's or of the C library is given is large enough.

## Where it stands

In January 2027, with `--stats --seconds inf`, the checker and Apple
clang 21 settle 14,903 of the library's 17,207 checks before the
integer prover runs. Either prover proves 407 more. Of the 1,897
left, 400 are on memory of unknown size. Homebrew clang 23.1.8 leaves
the same totals across the library. All checks left in the four files
below are on memory of known size.

| Source | Checks | Unproved with Apple clang 21 | Unproved with clang 23.1.8 |
|---|---:|---:|---:|
| `rws-io.c` | 970 | 0 | 0 |
| `rws-format.c` | 302 | 0 | 0 |
| `rws-compress.c` | 1,691 | 46 | 45 |
| `rws-decompress.c` | 390 | 0 | 1 |

The writer counts bytes sent to a file separately from bytes in memory.
When filling borrowed spans from the end, it checks their offsets and
remaining lengths. The checker proves that the copies fit, including
when the writer shrinks the source buffer during commit. The writer
checks the fit source count against the allocation before hashing
and checks for a complete header before replacing it in memory.
Both compilers also prove the path copies, including the short name
used after a failed attempt to create a temporary file.

Both `rws_writer_write()` and `rws_compress_buffer()` preserve the
input buffer's capacity, so `rws_writer_reserve()` has room after a
flush. The compression proof follows the writer through `process_block()`
and the local `block_search`. The interrupt test hook only receives
its own counters.

The checker follows the allocation of the compression workspace through
its three buffers, including the extra room for frames. It checks the
copies of compressed planes, the run-length encoder and the growth of
the buffers that keep measured blocks. The remaining checks in
`rws-compress.c` include sample offsets, gathering records by stream,
sparse encodings and the sizes of split blocks. In `rws-write.c`,
`trial_flush()` still has to show that the length passed to
`rws_string_planes()` fits in a block.

Apple clang 21 and Homebrew clang 23.1.8 both leave zero open checks
in `rws-format.c`. The checker verifies that every filter's version
fits in the feature bitmap and that every packed entry has an element
width of at least four bytes. With at most 32 bits per code, even rounding
the packed length up to a whole byte leaves it within the decoded size.

The codec and filter fields of `rws_encoding` now say how many bytes
must be present for `rws_account_method()` and `rws_block_version()`.
The checker verifies these lengths when choosing a candidate. A trial
can return zero to decline, and a constant packed block can still be
chosen with zero bytes.

Apple clang 21 and the prover settle all 390 checks in
`rws-decompress.c`. This relies on 14 claims with
`RWS_TRUSTED_BOUND()` and the notes of functions in other files.
The checker verifies those notes where the functions are defined.
With Homebrew clang 23.1.8, one precondition of the call to
`rws_read_block_data()` in `read_records()` remains open.
