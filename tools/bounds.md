# Checking that accesses stay in bounds

The bounds checker looks for reads and writes that can go past the
memory a pointer was given. **The library still has unproved checks.**
See [Where it stands](#where-it-stands) for the current totals.
[The borrows checker](borrows.md) checks how long pointers are used.

## Running it

With Cargo and clang on the path, run these commands from the repository
root.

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
- `--jobs N` or `-j N` sets the number of workers for compilation and
  proof. The default is three quarters of the available CPUs, rounded
  down, with at least one worker. Use `--jobs 1` to run serially.
- `--limits` lists each function and the limits it reached on standard
  error, once across all passes. A limit can apply to just one attempt
  at a proof. The checker may still settle the check another way.
- `--timings` reports total proof and command wall times on standard error.
  `--profile` also lists the time spent on each function, slowest first,
  with its run count and solver cache hits, misses and resets. The rows
  combine repeated audit and suggestion passes. Function times overlap
  when multiple workers run at once.
- `--quick` stops after clang. Otherwise the Rust prover takes up the
  remaining checks, with up to 30 seconds per function. Use `--seconds`
  to change the limit or `--seconds inf` to remove it. Checks that time
  runs out on count as unproved. The [other limits](#proof-limits)
  still apply with `--seconds inf`.
- `--from` takes function names separated by commas and reports only
  the checks of functions that those can come to. A function counts as
  called by whatever names it, in its code or in a table, so that one
  handed on to be called later is included. The totals and the exit
  status then cover those functions alone.
- `--reach` looks for [unreachable checks](#whether-a-proof-means-anything).
- `--keep DIR` keeps the original, instrumented and optimized LLVM IR.
- Set `CLANG` or pass `--clang` to select the compiler. Pass additional
  C compiler flags as a single string with `--flags`.

### Proof limits

To see where a reachability check runs into a limit, run

```sh
cargo run --release --locked -- --reach --jobs 2 --limits
```

The prover counts alternatives and constraints as it expands a branch.
If their total exceeds 4,096, it takes no constraints from that choice.
It drops a polynomial expansion if a product would take more than 1,024
term pairs, a substitution grows past 1,024 terms, a term would have
more than 64 factors, or a coefficient grows past 4,096 bits.

Each proof attempt has a budget for solver queries. When pairing lower
and upper bounds, the solver stops the attempt as soon as the result
exceeds 120 distinct rows. An incomplete expansion or solver query cannot
establish a proof.

Each function caches up to 16,384 solver answers, with room for 262,144
row references across the keys. The prover compacts the keys after
removing duplicates. When a new answer would exceed either limit, the
prover clears the cache to make room for later queries. It skips caching
a key that is too large on its own.

The partial answers to recursive queries have a separate budget of
16,384 entries and 262,144 slots for dependencies, groups, alternatives
and rows across all active loop assumptions. If a result does not fit,
the prover uses it for the current query and recomputes it if needed.
These limits bound individual operations. Total memory use also depends
on the inputs and worker count.

### Choosing the next checks to work on

From `tools/bounds-proof`, the Rust driver can group open checks, look
for checks hidden behind them and try possible notes without editing C.

```sh
cargo run --release --locked -- --groups --audit --stats --only rws-qr
cargo run --release --locked -- --suggest 4 --only rws-contexts --seconds inf
```

`--groups` gives two views of the same checks. The first groups them
by index arithmetic where recognizable, such as a variable stride, or
by operation otherwise. The second follows the pointer back to a
parameter, field or return value where possible. The unknown column
counts open checks for which the checker has no buffer size.

A check that fails stops that path. For example, an unproved `i < n`
may let a later access to `p[i]` pass. With `--audit`, the checker
removes the guards for open checks and checks those files again.
It repeats this until no further checks open. The extra checks are
reported as conditional and counted separately from the ordinary total.
This also catches changes in what clang can optimize. It does not
retract notes across calls or replace `--reach`.

`--suggest N` tries up to N candidates for `RWS_TAKES`, `RWS_HAS`
and `RWS_RETURNS`. It pairs pointers with nearby unsigned counts
by name, for example `symbols` with `symbols_room` or an array of
`slots` with `capacity`. It tries the most frequent candidates first.
With `--only` it draws candidates from matching files but checks each one
against the **whole library**, including callers in other files. It
reuses results for unchanged instrumented files and skips return
suggestions for functions without a checked definition.

Each row compares one note in isolation with the same audited baseline.
Net checks closed equals ordinary checks closed minus new checks and
the increase in conditional checks. The change in unknown sizes is
shown separately. A positive score can still leave new obligations at
callers. Check that the count has the right meaning and units, then
rerun the whole library after adding notes together. The exit status
reflects the baseline.

### Regression tests

`cargo test --release --locked` reads the C and LLVM cases in
[`tools/bounds-proof/tests/fixtures`](bounds-proof/tests/fixtures).
Each entry in `cases.txt` names a directory of C files compiled together.
Mark each line that should be reported with `//!` at the end. The tests
also run every case in reachability mode. The direct LLVM cases cover
instructions that clang could simplify away in the C tests.

The C cases use up to four workers. To run one build job, one Rust
test and one C case at a time, use

```sh
RAYON_NUM_THREADS=1 RUST_TEST_THREADS=1 cargo test --release --locked --jobs 1
```

### Timing the checker

Run this from the repository root.

```sh
cargo run --release --locked --manifest-path tools/bounds-proof/Cargo.toml -- --seconds inf --timings --stats
```

The timings go to standard error. Proof time includes distributing
functions and collecting results. Total time also includes compiling,
instrumenting and optimizing the library and writing the report. Both
are wall times and exclude the Cargo build.

On an arm64 Mac with Apple clang 21 and Rust 1.89.0, three runs with
ten workers gave a median proof time of 12.32 s and a median total of
16.73 s. Clang left checks in 476 functions.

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

The decimal formatter keeps going after the final significant digit
when it has to pad a number with zeros. The prover checks the starting
value against powers of the divisor and verifies that every path back
to the loop divides the value or sets it to zero. For a number below
`10^15`, after fourteen divisions by ten the value must be below ten.
The width limit then bounds the padding separately.

For an encoder that returns a pointer, the checker can also bound its
advance in bytes. If the write starts at a nonnegative offset from the
buffer base, the total unsigned distance is at most that offset plus
the advance. The sum may wrap, which can only make the distance smaller.
When a reserve changes both the used count and the capacity, the prover
checks the available space separately on each incoming path.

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

For an offset rounded down with a bit mask, the prover bounds the
amount removed by the bits the mask clears. It also bounds unsigned
saturating addition and subtraction. For example, a capacity less a
reservation, floored at zero, cannot exceed the capacity.

For a table indexed by the high bits of a hash, `hash >> shift` is
at most the result of shifting an unsigned word of all ones by the
same amount. The prover checks that the words have the same width
and use the same shift value. A left shift by a constant `k` gives
at most the unsigned index times `2^k`. Bits lost to wraparound can
only reduce the result.

A lookup can assign a new number on just one path through several
nested branches. The prover follows each incoming value back to the
same loop counter. If all paths keep its value or add one, the result
is at most the old counter plus one, even for wrapping arithmetic.
The induction step can then compare the number of assigned IDs with
the number of rows visited. When the loop proof runs out of work, it
keeps any established invariants and retries once with a small allowance
per candidate. The retry checks the entry and every back edge again.
A branch that directly establishes the next index bound needs no solver
budget.

When visiting matrix columns in reverse, a loop can compute the next
column by unsigned subtraction before deciding whether to continue.
The prover checks that the decrement fits on every path back to the
loop header. That lets it bound the column index times the row count
while allowing the decrement to wrap on exit.

The matrix dictionary starts with two slots and doubles the capacity
until it reaches twice the row count. The checker proves the initial
capacity fits. Each doubling starts below the target, so the table
never needs more than four slots per row. For a table of `2^k` slots,
the high `k` bits of the hash give an index below the capacity.

When a conditional expression chooses a sum or difference, the
operation may wrap where clang first evaluates it. The prover tries
both results on the selected path. In `tally_levels()`, for example,
the path that uses `levels - 1` requires at least one level.

Clang turns a test such as `n > SIZE_MAX / width` into
`llvm.umul.with.overflow`, and the test that a note's product did not wrap
is one. The prover reads that and `llvm.uadd.with.overflow`: where the
test says that nothing wrapped, the product or sum is within its bits and
is the number that the arithmetic gives.

For a matrix offset such as `column * rows + row`, the unsigned
product cannot exceed the full mathematical product. With two unsigned
operands of width `k`, a wrapping sum loses `2^k` and a wrapping
difference gains `2^k`. These bounds hold even when clang cannot
prove that the individual operations fit.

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
| `RWS_PRESERVES(p, field)` | on every normal return, `p->field` has the value it had at entry; `field` can go through further structs, as in `RWS_PRESERVES(w, plan->rows)` |
| `RWS_STEADY(p)` | nothing changes the struct at `p` while the function runs |
| `RWS_RETURNS(n)` | what the function returns has `n` elements, or is `NULL` |
| `RWS_RETURNS_NEW` | nothing that is in the memory the function returns is read: it is new, or scratch space that is set again before it is read |
| `RWS_RETURNS_AT_MOST(n)` | the unsigned result is at most `n` |
| `RWS_ADVANCES_AT_MOST(p, n)` | the unsigned byte distance from `p` to the returned pointer is at most `n`. This gives no storage at the result |
| `RWS_RETURNS_ZERO_OR_AT_LEAST(n)` | the unsigned result is zero or at least `n` |
| `RWS_RETURNS_GIVEN(p)` | what the function returns is `p`, and so has what that has |
| `RWS_ENSURES(claim)`, `RWS_ENSURES_IF_TRUE(claim)` | this is so once it has returned, for the second only where what it returned is neither zero nor `NULL`; `result` names what it returned, and `result->field` a field of the struct that it returns a pointer to, which also says that the pointer is not `NULL` |
| `RWS_TABLE_BOUND(table, i, claim)` | `i` is in range and the claim holds for every row of this constant array of structs |
| `RWS_EACH_BELOW(p, n)` | each element accessed through a local array or a pointer set once is less than `n` |
| `RWS_ELEMENTS_BELOW(n)` | each element of an inline array field is less than the positive constant `n`; each element set in the array that a pointer field holds is less than `n`, a constant or made of other fields of the struct |
| `RWS_IDS_BELOW(base, n)` | each ID in an inline array of `uint32_t` is below `base + n`, with a positive constant span |
| `RWS_TAKES_BELOW(p, n)` | each element the helper reads or writes through `p` is less than `n` |
| `RWS_CHECKS_RANGE(p, base, n)` | the function checks a read-only integer array, starting with element zero |
| `RWS_CHECKED_AT(p, i, valid)` | the next element checked is `p[i]`. If `valid` is true, all elements through `i` are in `[base, base + n)` |
| `RWS_TAKES_RANGE(p, base, n)` | the caller has checked that range for the prefix given by `RWS_TAKES(p, length)` |
| `RWS_GHOST(...)` | code that only the checker has |
| `RWS_BOUND(claim)` | this is so; in a loop, each time that the code comes here |
| `RWS_ROOM(p)` | within one of these claims: the bytes that there are at `p` |
| `RWS_TRUSTED_BOUND(claim, why)` | this is so, for a reason the checker cannot see |
| `RWS_TRUSTED_PREFIX(p, n, why)` | the allocation includes `n` bytes immediately before the pointer parameter `p` |

The checker takes both trusted notes, `RWS_STEADY()` and
`RWS_RETURNS_NEW` as given. For the others it checks what a function
requires where it is called, what it ensures where it returns, and
what a field or an element has where it is set. A reader of a block inside a
block works in the output of the outer one, so that `work` has a size that no
field says. `work_room` is a ghost for that.

A count and its pointer are set by two statements, and between them the
note is not so. Where both are in one block of the function, the checker
looks at the second to see that what is stored has the room, and lets the
first be. It does that only when nothing between them can go by the note:
no read of the field that has the note, and no call that is handed the
struct or can come to a function that names a struct of its type. Otherwise
the first is checked against what was there before.

A note is made of whole numbers, parameters and fields, with `+ - * / %`,
`<< >>`, `&`, the comparisons, `&& || !` and `?:`. `NULL` is zero, and
`sizeof` takes the name of a type. Everything in it is unsigned and 64 bits
wide, and a cast in it changes nothing. Its sums, products and shifts do not
wrap: each check of a note also shows that of its arithmetic, with the
numbers that it is checked for, and where the note is taken as given its
arithmetic is taken not to have wrapped. So a caller whose `n * width` can
wrap is reported, where it would otherwise pass a small size that the
function takes for all of it. `x * (n / x)` is known not to wrap. A
difference can wrap, as it does in C.

A function that returns a number can say what the number is:
`RWS_ENSURES(result == (n * bits + 7) / 8)` for an exact size, which needs a
requirement that keeps `n * bits + 7` within 64 bits, `RWS_ENSURES(result >= n)` for the least it can be, and
`RWS_ENSURES(result == 0 || w->size <= n)` for what holds unless it
returned zero.

`XLENGTH(x)` or `LENGTH(x)` in a note is the number of elements of the R
vector `x`, a parameter, field or return value. `RWS_TAKES(p, XLENGTH(x))`
says that `p` has one element for each of `x`, as `INTEGER(x)` does.
`RWS_ENSURES(XLENGTH(result) == length)` checks that a function returns
a vector of the length that its caller asked for. `TYPEOF(x)` is
its type, so that a function can require one: what `DATAPTR_RO(x)` returns
has elements of the size that the type of `x` gives them, and only a byte
for each where nothing says which type that is. A test of one type settles
the size. A claim of one type or another does not, even where both have
elements of one size: clang does not use it.

A note that cannot be read where it applies stops the function that it is
read in from being checked: one that names a `double`, or a field of a
struct that the calling source knows nothing of. The checker reports that
function once, with the reason, and goes on with the rest of the source.

A note on the definition of a function counts wherever the function is
called, in every source, as one on a declaration does.

For example, `keep_references()` takes `n` indices. The length note
`RWS_TAKES(indices, n)` checks how many indices it may read. The
separate `RWS_TAKES_BELOW(indices, RWS_CHUNK_ROWS)` checks whether the
values can index the reference array. The checker verifies stores through
the caller's local pointer and uses the bound on reads.
The store of a dictionary ID in `chunk_saves()` still needs a proof.

Element bounds use unsigned comparisons. A helper taking a pointer to
`const` can accept a tighter bound. A helper that can also write needs
the same bound as its caller. Both need the same element width. The
checker follows subscripts through nested arrays and local pointers set
once. If two paths give different bounds, it uses neither on a read
and reports a write. It also reports unsupported uses such as changing
the width of the elements or passing the array to an unknown writer.

The context tally keeps IDs from previous trials. An ID below the
current base belongs to an earlier trial. For `RWS_IDS_BELOW(base, n)`,
the checker loads the current base at each access, including accesses
through a saved pointer. Raising the base preserves the upper bound.
Lowering it requires an immediately preceding zero fill of the whole
array. The checker compares both the destination and the byte count.

`RWS_ELEMENTS_BELOW(n)` on a pointer field is about the elements that
were set in the array, not about all that `RWS_HAS()` gives it: new
memory has none yet. Where `n` names other fields of the struct, the
bound is what they give at each access. So a store to one of them has
to leave the bound no lower, unless the pointer is `NULL`: what was set
under the bound of before is then under the one of now. A local pointer
read from the field has the bound for as long as the field still holds
that array. Through it a read uses the bound of now, and a store is
checked against it.

What is put in such a field is `NULL`, or the result of `malloc()`,
`calloc()`, `realloc()` or a function with `RWS_RETURNS_NEW` that went
nowhere but to one such field, to a local pointer that is only compared
and put there, and to `free()`. `calloc()` needs a bound that is not
zero, and `realloc()` has to be of what the field held. It can also be a
local array, or a local pointer to new memory, that was filled under
`RWS_EACH_BELOW()` with a bound that is no more. The local's note ends
there. Anything else is reported, and so is any other use of the array:
given to a function that could write it and has no `RWS_TAKES_BELOW()`,
returned, stored elsewhere, written as bytes. A copy of the struct, zeros over part of
it, and the address of the pointer or of a field that bounds it are
reported as well. A helper that is given the array takes the bound as
it is at the call, and the bound has to be the same when it returns.

`memcpy()` and `memmove()` into an array with an element bound need a
source whose bound is no more, and a count of whole elements. Copying
out of such an array needs nothing.

An array read from a file may hold any values until the reader has
validated them. Use `RWS_CHECKS_RANGE` with `RWS_TAKES` on a read-only
integer parameter. The checker interprets the elements as unsigned.
The base is zero or one and the count is a constant or a parameter.
For instance, `partition()` checks one-based group numbers. It keeps
a running flag so that it can reject a whole batch at once.

```c
valid &= (uint32_t) group[i] - 1 < n;
RWS_CHECKED_AT(group, i, valid);
```

The checker tracks the length of the prefix and the previous flag.
It verifies that `i` is the next index and is within the array. A
true flag requires both a true previous flag and an element in range.
An invalid batch must therefore leave before the next batch resets
the flag. Neither the marker nor the tracking code runs in the package.

Both `count_rows()` and `place_rows()` take `RWS_TAKES(group, end)`
and `RWS_TAKES_RANGE(group, 1, n)`. At each call the checker requires
the original pointer, a successful check through at least `end`
elements, and a range no wider than the callee accepts. It reports
stores through the pointer and uses that could let the array change.
The [aliasing assumptions](#what-it-takes-for-granted) for arrays
with element bounds apply here too.

A helper with `RWS_TAKES_RANGE` can pass on the same pointer for as
many elements as it received, or fewer. The base and element width
must match. A zero-based range can also come from an upper bound on
every element, such as `RWS_ELEMENTS_BELOW(source_rows)` on a saved
row map. In both cases the upper bound must be no larger than the
one the next helper accepts. This lets `rws_gather()` pass a checked
index on to `gather_width()` without another test in the copy loop.

A Boolean or a pointer can select when a requirement applies. For
example, `RWS_REQUIRES(trial == 0 || n == RWS_BLOCK_SIZE)` says that
only a full block can have a trial. A caller passing `NULL` can supply
a shorter block.

A note of a function can name a field through more than one struct:
`RWS_REQUIRES(w->regions.capacity > 0)`, `RWS_TAKES(p, m->plan->rows)`. A
field on the way that is a struct is that struct. One that is a pointer to a
struct is read, and the note says by it that the pointer is not `NULL`, as it
says of a parameter whose field it names. The fields are read again each
time the note is looked at, so a caller that has changed one of them since
is reported. A note of a field names fields of its own struct only.

Do not write a note through a pointer on a function that tests that pointer
for `NULL`, or that can be called with it `NULL`. The note would tell clang
that the pointer is never `NULL` there, and the checks on the path where it
is could go as if they were proved. `--reach` reports such a check as one
that looks unreachable, so compare its report after adding a note of this
kind.

Where a note of a function reads a field, the field has what its own
`RWS_AT_MOST()` and `RWS_WHERE()` say, as it has where the code reads it.
So `RWS_REQUIRES(i < s->k)` is enough to read `s->stored[i]` where `k` has
`RWS_AT_MOST(n)` and `stored` has `RWS_HAS(n)`. This is not done for a
local struct, whose notes hold only once the fields that they name are set.

A field carrying `RWS_WHERE()` is set after the fields it depends on.
In a struct initializer, several tags can follow the same length. The
checker defers the length check until each tag is set, provided no call
or read of a member intervenes. Adjacent assignments may reload the
same struct pointer from a local that is set once and whose address
does not escape. An assignment on a different struct cannot complete
the pair. A subsequent change to the length must also satisfy the
notes on those tags.

For `RWS_PRESERVES()` the checker first follows the struct pointer in
the unoptimized IR. It can follow local pointer slots, a pointer in a
local helper struct and direct calls in the same source. Calls into
other sources need a matching field contract or a pointer to `const`.
If no use can change the field, that settles the check. Otherwise the
checker compares its value on entry and at every normal return. This
also covers a function that changes the field and restores it.

A field of a struct further away is kept across a call that cannot change
it: one read through a pointer in another struct (`w->model->count`), one of
a struct inside another (`w->regions.capacity`), or one read through a local
pointer that is set in more than one place. The function has to have read
or set the field on every way to the call. Nothing that the call can reach
may write that member of that struct type: by name, by a copy over a struct
that holds it, or through the member's address, which must not have been
stored anywhere. A call through a pointer can reach every function of the
library that is named other than to call it and takes as many arguments. A
function outside the library can write only what it is handed in that call.
What a function does on the way to an error, from where it does not return,
does not count. This goes by the type of a struct and not by which struct it
is, so a call that inserts into one table loses what was known of another.

After a call, the fields that it cannot have changed are stored back. What
the call set through a field that it was lent, as `grow(h->out,
&h->out_room, n)` sets `out_room`, is the same after those stores.

Clang can leave two reads of a field after a call, one through the
original pointer and one through a reloaded pointer. Where the IR
establishes that the pointers are equal, the prover can reuse the
first ordinary integer load for a second of the same width in the
same basic block. An intervening store or a call other than
`llvm.assume` discards the first load.

The checker follows the same uses to find which buffer dimensions
stay fixed during a call. For example, a helper can update
a cursor and copy elements out of an array without changing the row
count. The checker can then use the row count at entry even after a
conditional copy. It gives that up if the field can be written or
the struct pointer escapes to code it cannot follow.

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

A trusted prefix gives room behind a pointer. The count is a constant in
bytes, even for a pointer to larger elements. It leaves the room ahead of
the pointer unchanged. For example, `rws_own_copy()` allocates a header
followed by the payload and returns the payload pointer. The four helpers
that go back to the header use one shared prefix note. The checker verifies
each access within the header and trusts that callers supply such a copy.

## Whether a proof means anything

Notes that contradict each other would prove everything. `--reach` puts a
test that can fail in the place of each one, and reports those that are
"proved" even so. The cases are checked that way on every run. Look at
what it says after adding notes. Some of it is harmless: code that is dead in
this build, and what comes after a line that is reported. Use
`--reach --quick` to check what clang alone discards. Running the
prover on deliberately fallible checks can take considerably more
memory than the ordinary audit.

## What it takes for granted

- No object exceeds 2^60 bytes. The largest possible element count is
  that many bytes divided by the size of one element.
- A pointer to anything but bytes that has no note is to one object.
- A function that is not given a struct does not change it, and one that is
  given a pointer to `const` does not write through it. A local struct
  counts as given where the pointer passed may be to it: one set to its
  address on some path, or one that comes through a `?:`. This holds for the
  struct parameters of a function, its local structs, and a struct that a
  local pointer is to, where the pointer is set once, at the start of the
  function, from a call or a load.
- For a field of a struct further away, kept across a call: a member is
  written as a member of its struct type, by a copy over a struct that holds
  it through a pointer that the function can see is to that type, or
  through the member's address where that is taken. What is written through
  a pointer to bytes or to a number that was not made from the member's
  address is not a struct. A pointer to a function is kept in a variable, a
  parameter or a field declared as one. A function outside the library, R
  and the C library included, changes a struct of the library only through
  what it is handed in that call: a finalizer or a callback that R runs
  leaves alone the structs that are in use.
- A note that reads a field through a pointer says that the pointer is not
  `NULL`. Nothing checks that, so a function that tests the pointer for
  `NULL` must have no such note.
- Where a pointer is `NULL`, the size in its note is not checked, and so
  neither is whether the arithmetic of that size wraps.
- A struct that a function is given lies in no buffer that it writes to.
  Typed accesses to a nested struct stay within that member. A pointer
  loaded from an unrelated member does not alias the enclosing struct.
- R's vectors are as long as `XLENGTH()` says and of the type that
  `TYPEOF()` says each time. `DATAPTR_RO()` returns for a vector only, which
  has at least a byte for each element. `LENGTH()`
  returns only for one with no more elements than an `int` holds. A string
  from `CHAR()` has its `LENGTH()` bytes and a zero byte. For ordinary
  vector types `Rf_allocVector()` returns the requested length. The
  condition on the type stays in the IR so a function such as
  `allocate_atomic()` can establish it for a type passed by its caller.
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
- A local struct is different: the checker follows which of its fields have
  been set, and looks at a note once every field that it names is set, in
  whatever order an initializer or a run of assignments sets them. Until
  then a pointer read from the struct has no room. A struct that is copied
  as a whole, or given to a function through a pointer to `const`, has to
  have the fields that its notes name. Once a function is given the struct
  through another pointer, or the struct is copied over, its fields count
  as set.
- A note that divides by a variable, or takes a remainder by one, divides
  by 1 where the variable is 0.
- `malloc()`, `calloc()` and `realloc()` return what was asked for or `NULL`,
  and `NULL` for more than an object can have. `calloc()` returns `NULL`
  where the product of what it is given does not fit.
- A call through a pointer is to a function that some source takes the
  address of, and that has the type of the call as LLVM has it, in which
  pointers are all alike. The call has to give each such function what it
  takes and requires, and nothing that one of them ensures is relied on.
  A function that R calls through a pointer, such as one that reads or
  writes for R's serializer, is given what its notes say.
- The runtime table `rws_r` is filled by offset, where no store names a
  field. What a note says of one of its pointers is taken as given.
- Each element with a bound is set before it is read. Writes go through
  the annotated field or local variable and the pointers derived from
  it. Unrelated aliases, including byte views of an enclosing object,
  do not change those elements.
- An array that a pointer field with an element bound holds is reached
  through that field alone. What `RWS_RETURNS_NEW` says of a function is
  taken as given. Zeros or a copy over an object that such a struct is
  only a member of are not looked at.

It does not look at null pointers, memory that was never set, or whether
what a function of R's or of the C library is given is large enough. The
exceptions are `memcpy()`, `memmove()`, `memset()` and `memcmp()`: what they
read and write is checked, for `memcmp()` the whole of both, wherever they
first differ.

## Where it stands

In January 2027, with `--jobs 1 --seconds 10 --stats`, Apple clang 21
settles 18,932 of the library's 21,232 checks. The prover settles another
1,772, leaving 528 open. Of those, 39 concern memory of unknown size.
With `--audit`, 212 more checks remain conditional, bringing the
total to 740 open checks (96.51% proved).

The reader and decoders account for **7,320 checks**. Apple clang 21
leaves 810 of them to the prover and Homebrew clang 23.1.8 leaves 795.
Both runs finish with **zero open checks and zero conditional checks**
under the assumptions below. To repeat the audit from `tools/bounds-proof`,
start at all four reader entry points.

```sh
cargo run --release --locked -- --jobs 1 --seconds 10 --audit --stats --from rws_load,rws_read,rws_unserialize,rws_info
```

With the same entry points, `--reach --jobs 1 --seconds 2 --limits`
flags nine checks as potentially unreachable on both compilers. These
are the same sites as before the reductions in trusted bounds.

- In `add_digits()`, the encoder returns from the fast path when
  `SHIFTS_AT_ONCE` is defined. The four checks in the scalar encoder
  are unreachable in that build. The decoder can still use its loop.
- In `rws_decode_derived()`, both arguments to `isfinite()` are
  doubles. The macOS macro also has branches for `float` and
  `long double`. Those four reads are dead in the original IR,
  before adding any notes.
- In `grow_array()`, the existing allocation is at most 2^60 bytes
  under the checker's object size assumption. Doubling it cannot
  reach the multiplication overflow error on a 64-bit target.
  The check for a failed `realloc()` is still reachable.

Some reachability attempts hit solver limits, so the comparison can
miss other unreachable checks.

The earlier audit covered 6,634 checks and left 164 open on Apple
clang and 176 on Homebrew clang. The new checks include obligations
at the calls to the decoders. For example, the caller of the matrix
decoder must supply enough bytes for the declared element count and
width. The decoder in turn checks its offsets within that buffer.

The library has 93 uses of `RWS_TRUSTED_BOUND()` in 14 C sources.
Of these, 28 describe the space available through a pointer and 65
describe values. There are 18 in `rws-read.c`. These counts include each
macro definition once. The copy header also has the shared
`RWS_TRUSTED_PREFIX()` note. The audit takes these claims as given.

The first reader audit with no open checks used 215 trusted bounds.
Of the 109 added or changed in that work, three were redundant. The
table tracks the other 106 by the main fact each needs. Another 24
assumptions predate that audit and have also been removed.

| What needs proving | Initially | Removed | Remaining |
|---|---:|---:|---:|
| Function contracts and state across calls | 39 | 39 | 0 |
| Pointer extents | 18 | 18 | 0 |
| Loop invariants, indices and arithmetic | 26 | 26 | 0 |
| Context model and trees | 23 | 12 | 11 |
| Total | 106 | 95 | 11 |

In `read_atomic()` each layout now reads its dimensions, allocates its
vector and calls its decoder in the same branch. For example,
`rws_matrix_shape()` checks that the length it returns is the product
of the two dimensions. The caller gives `rws_read_matrix()` those same
dimensions and a buffer large enough for that many elements. A retained
column key carries the number of rows available even while a dictionary
is being filled in pieces.

A saved row map has one bound on its length and another on the values
of its indices. The reader checks each index before storing it. Both
the string lookup and its prefetch use that bound. For a partition,
the reader counts rows by group, allocates the groups, then checks the
space left in each one as it fills it. A run of rows can use one check
for the whole run.

The annotations in `rws-bounds.h` compile away in a package build.
The audit also uses ordinary C checks. These include the space in a
partition, the key lengths for a prediction band and the capacity of
the context tree. In particular, `tree_node()` checks the backing
allocation before forming the pointer. Omitting a check like this
would require a separate proof for the build that omits it.

The first page of the string table can be short. Once a second page
is needed, every page has 4,096 entries and the table records how
many pages the directory can hold. A persistent name is valid only
if `strtoull()` consumes at least one character and stops at the
known end of the string. The reader never dereferences the end pointer.

The QR reader checks each column's share of the lookup values and
scalars against the space left in their vectors. When expanding a
missingness mask backwards, the reader stops copying dense values
as soon as it has used them all and fills any leading gaps.

All 11 remaining assumptions in the table concern the context model.
They include the counts that determine which symbols a search can
return and the space reserved for each context's entries.

The following table covers the whole library with Apple clang 21. The last
column includes conditional checks. All remaining open checks are
outside the reader paths. For instance, the checker verifies the loops
in `rws_polynomial_contrasts()` against the level count and the sizes
of its output and workspace. It still needs to verify all three at the
call in `find_polynomial()` on the writer side.

| Source | Checks | Open | Open with `--audit` |
|---|---:|---:|---:|
| `rws-api.c` | 315 | 0 | 0 |
| `rws-columns.c` | 488 | 9 | 9 |
| `rws-compat.c` | 304 | 5 | 6 |
| `rws-compress.c` | 2,019 | 43 | 50 |
| `rws-contexts.c` | 1,923 | 68 | 87 |
| `rws-decompress.c` | 446 | 0 | 0 |
| `rws-derived.c` | 952 | 37 | 40 |
| `rws-digits.c` | 64 | 3 | 3 |
| `rws-errors.c` | 58 | 0 | 0 |
| `rws-exp.c` | 25 | 0 | 0 |
| `rws-filter.c` | 1,219 | 29 | 46 |
| `rws-format.c` | 322 | 1 | 1 |
| `rws-glm.c` | 309 | 6 | 6 |
| `rws-history.c` | 202 | 0 | 0 |
| `rws-io.c` | 1,037 | 2 | 2 |
| `rws-log.c` | 94 | 0 | 0 |
| `rws-masks.c` | 187 | 3 | 3 |
| `rws-matrix.c` | 616 | 34 | 39 |
| `rws-policy.c` | 82 | 0 | 0 |
| `rws-predict.c` | 713 | 12 | 21 |
| `rws-predictions.c` | 531 | 10 | 12 |
| `rws-product.c` | 311 | 14 | 16 |
| `rws-qr.c` | 2,465 | 58 | 124 |
| `rws-read.c` | 1,967 | 0 | 0 |
| `rws-rows.c` | 610 | 40 | 46 |
| `rws-table.c` | 45 | 0 | 0 |
| `rws-text.c` | 102 | 1 | 1 |
| `rws-timestamps.c` | 73 | 0 | 0 |
| `rws-wrappers.c` | 192 | 0 | 0 |
| `rws-write.c` | 3,561 | 153 | 228 |

The pointer and context tables use `rws_slot_capacity()` to derive
the allocation from the hash shift and check that its byte count
fits in `size_t`. The context table starts with ten hash bits for
1,024 slots and takes one more bit on each doubling. The checker
verifies the initial probe and the wrap to the start of the table.
It also checks that resetting a pointer table clears its count and
that resizing preserves the count.
Some callers of `probe()` and `rws_table_find()` still have to show
that the table has slots.

The context model tracks the space for its symbols, entries, trees
and coded bytes. The column planner also gives the lengths of the
samples used to score a model. The tally records the bounds on its
chosen levels, context numbers and pair numbers. A new pair takes
the next number and an existing pair reuses its number relative to
the current base. For the decoder, the prover can use the fact that
shifting two unsigned indices right by the same amount preserves their
order. For a selection bitmap it relates the number of bytes to the
rounded bit count, including when clang masks off known zero bits.

The QR plan and workspace give the size of each slice in rows,
columns or samples. The layout measures the scratch space first and
checks each slice against the allocation on the second pass. The
workspace groups the saved diagonal elements with their counts and
the polynomial contrasts with their scratch space.

The matrix planner gives the sizes of the row order, index and scratch
arrays. The prediction and column codecs give the space each takes in
the shared work buffers. The reader tracks the capacities of its object
and reachability stacks. The writer tracks the lengths of digit columns,
repeated vectors and fit lists. The digit writer bounds the number of
distinct strings by the row count and sizes the number buffer at four
or eight bytes per row.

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
sparse encodings and the sizes of split blocks. The checks on the
packing and sampling helpers expose four calls in `encode_streams()`
and `rws_records_cost()` where the checker sees the array of pointers
but cannot associate each stream with its length. In `rws-write.c`,
`trial_flush()` still has to show that the length passed to
`rws_string_planes()` fits in a block.

Apple clang 21 leaves one open check in `rws-format.c`.
`rws_account_method()` passes the first byte of a chosen prediction to
`rws_prediction_stat()`, which requires one of the prediction methods. The checker verifies that every filter's version
fits in the feature bitmap and that every packed entry has an element
width of at least four bytes. With at most 32 bits per code, even rounding
the packed length up to a whole byte leaves it within the decoded size.
The block header uses the count returned by `rws_write_varint()` to
locate the next field. The checker verifies the count at the return
and the remaining space at each call.

The codec and filter fields of `rws_encoding` now say how many bytes
must be present for `rws_account_method()` and `rws_block_version()`.
The checker verifies these lengths when choosing a candidate. A trial
can return zero to decline, and a constant packed block can still be
chosen with zero bytes.

Apple clang 21 and Homebrew clang 23.1.8 each settle, with the prover,
all 446 checks in `rws-decompress.c`. This relies on 15 claims with
`RWS_TRUSTED_BOUND()` and the notes of functions in other files.
The checker verifies those notes where the functions are defined.
