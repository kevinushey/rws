# How rws saves and restores a workspace

Suppose two data frames share a column of 65,536 integers. The integers
occupy 256 KiB. How much does it cost to save the column a second time?

We can isolate the cost by putting the column in a list twice. We’ll
keep a copy of the values in long runs for a compression experiment
later.

``` r

library(rws)

set.seed(1)
runs <- rep(c(100L, 101L, 102L, NA_integer_), each = 16384)
x <- sample(runs)

once <- rws_serialize(list(x), compress = FALSE)
shared <- rws_serialize(list(x, x), compress = FALSE)
separate <- rws_serialize(list(x, x + 0L), compress = FALSE)

c(once = length(once), shared = length(shared), separate = length(separate))
```

    ##     once   shared separate 
    ##   262191   262193   524339

The second reference to `x` costs **two bytes** here. Adding zero
produces a separate vector with the same values, so the third call
writes another 256 KiB of integers. Compression is off in all three
calls. The difference comes from how rws follows references between R
objects.

## Inside the byte stream

The six R functions in `R/rws.R` share a C writer and reader through
`src/rws-api.c`. Both files and raw vectors start with a header that
records the format version, whether compression is on and, when
available, the writer’s native character encoding. A single byte in the
header tells the reader what to expect next. A workspace (`w`) contains
a set of bindings. A single object (`o`) contains one item, which can
itself contain other items. An end marker follows the content, and a
checksum of all the bytes before it ends the stream.

Format 2 starts with eight magic bytes, the content byte, the version
byte and a one-byte count of the bytes in the required feature bitmap.
Bit zero is the low bit of the first byte. The writer reserves the bytes
that hold every feature it has, eight at present, and sets bits only for
features the stream uses. This lets it finish the header after the last
block without moving the payload. The versions of rws and R that wrote
the stream follow the bitmap: a count of bytes, normally six, then the
major, minor and patch numbers of rws and of R in one byte each. They
help someone work out where a file came from. The reader does not act on
them, and skips any bytes after the six, so a later release can record
more without a new format version. The native encoding name, when
present, comes next.

The reader accepts only version 2. It treats omitted high bytes of the
bitmap as zero and rejects any unknown set bit before restoring
bindings.

The checksum is an XXH64 digest, which Zstandard already bundles. It
covers the bytes after the bitmap first and the header through the end
of the bitmap last, because a file writer rewrites the bitmap after
everything else. A reader checks a raw vector before decoding it. It
hashes a file as it reads it, and checks the digest after the end
marker. It checks the digest earlier, by hashing the rest of the file,
before it calls an unwrap method, R’s own `R_Unserialize()`, or the
functions of R that find a namespace or an attached package, which can
load the package. It also does so before it allocates a vector several
times larger than the file, since a damaged length can ask for more
memory than there is.

Here is the complete layout of `shared` after the header. The bytes in
the left column are hexadecimal.

| Bytes           | Meaning                                           |
|:----------------|:--------------------------------------------------|
| `91 02`         | A list of length two. The list gets object ID 0.  |
| `8c 80 80 04`   | An integer vector of length 65,536. It gets ID 1. |
| *262,144 bytes* | The elements of `x`, four bytes each.             |
| `01 01`         | The reference tag (`RWS_REF`) and object ID 1.    |
| `1f`            | End of stream.                                    |
| *8 bytes*       | The checksum.                                     |

``` r

tail(shared, 11)
```

    ##  [1] 01 01 1f 52 04 36 08 ad 5d b4 6d

The first byte of an item is its *tag*. The low five bits identify the
kind of item. The other three indicate attributes, an S4 object and an
object that gets an ID. For example, `8c` combines the integer tag
(`0c`) and the shared flag (`80`). Both writer and reader assign IDs in
order, starting at zero, so the first occurrence needs only the flag. A
later occurrence carries the ID explicitly.

Each element of an integer or logical vector takes four bytes: a 32-bit
two’s complement integer, with the smallest value standing for `NA`. The
format sets that width, not R. If R’s integers ever grow wider, a reader
widens these as it restores them, and a vector with a value outside the
32-bit range needs [an item kind of its
own](https://kevinushey.github.io/rws/articles/development.html#adding-an-item-kind).

An attribute list ends with a NULL tag (`00`). Its high bits can record
two details even if the list is empty.

- Before R 4.6, R’s serializer kept a bit indicating that a vector had
  room to grow. On those versions rws records it with bit `20`. Like R,
  rws saves only the elements in use, so the restored vector has no
  spare capacity.
- R sets the object bit when it assigns a nonempty class. Replacing part
  of a classed vector with a list can drop the class but retain the
  object bit, which affects method dispatch. Bit `40` tells the reader
  to invert the object bit after setting the attributes, preserving
  either kind of disagreement.

The writer visits attributes in their stored order. Like R’s serializer,
the reader builds a pairlist and attaches it once with `SET_ATTRIB`. It
restores the object bit separately with `SET_OBJECT`. Both are R
internals resolved at run time. Assigning each attribute again with
`Rf_setAttrib()` could coerce a slot, pad a list of axis labels, copy
shared row names or replace the tags of a pairlist. Under an R without
`SET_ATTRIB`, the reader assigns each attribute with
`R_do_slot_assign()`, which stores any value but `NULL` as it is. The
exception is an attribute named `.Data`, which that function takes for
the data part, so `Rf_setAttrib()` stores it. Under an R without
`SET_OBJECT`, the reader sets the object bit by giving the object a
class (see “Relying on R’s internals”).

The reader checks the encoding of each name and value. It leaves the
interpretation of the attributes to the code that uses the object. For
example, appending to a pairlist can leave its original dimensions in
place. A slot named `tsp` can survive
[`asS3()`](https://rdrr.io/r/base/isS4.html) even when it holds a
factor. In both cases the stored values and their sharing survive a
round trip. As with base R, successful loading does not guarantee that
every operation on the object will work. An operation that trusts a
`dim` or `names` that the object cannot hold can crash R, whether the
object came from a file or from
[`asS3()`](https://rdrr.io/r/base/isS4.html).

The format preserves attribute order even when `dimnames` precedes `dim`
or a name occurs more than once. The reader rejects bits `20` and `40`
on a symbol or reference naming an attribute. Both bits keep their
meanings on the NULL tag that ends the list.

C code can make an environment without a parent, or a function or an
unevaluated promise without an environment: `Rf_allocSExp()` leaves
`NULL` there. R’s serializer writes that `NULL`, and
[`unserialize()`](https://rdrr.io/r/base/serialize.html) reads it as the
base environment, or from R 4.5.0 as the empty environment when it is
the parent of an environment. rws writes the environment that the
running R would read, and the reader refuses a `NULL` in these places.

Lengths and IDs use a variable number of bytes. Each byte contributes
seven bits, least significant group first, and its high bit says whether
another byte follows. That puts IDs 0 through 127 in one byte each and
explains the three bytes `80 80 04` for the length (`4 * 128^2`). The
format is laid out in `src/rws-format.h`.

## Restoring a workspace

To save a workspace,
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
lists all the names in the environment, including hidden ones, in sorted
order. It moves data frames with 2 to 256 columns and at least 1,024
rows to the front, longer before shorter. A smaller table can then refer
to the rows of the larger one it was selected from, even when a model or
plot holding its columns sorts first.
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
returns the names in sorted order. The writer uses one table of object
IDs across all the bindings, so two data frames under different names
can share a column just as in our list.

First, though,
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
visits each distinct name once to evaluate visible promises, such as
those [`data()`](https://rdrr.io/r/utils/data.html) leaves. A promise to
read a dataset from a package would otherwise break if the package
changed before the workspace was loaded. Evaluation can run any R code.
It can add or remove bindings, so the names are listed again before
anything is written, and promises under new names are saved unevaluated.
It can change the working directory, so it comes after the temporary
file is open, which settles where a relative path leads. If a promise
fails, rws continues and warns once the file is in place. The promise
itself may have removed or replaced its binding. With `force = FALSE`,
no promise is evaluated.

After that, looking up a name to get its value could still run code, for
example by calling an active binding. Instead, `write_bindings()` in
`src/rws-write.c` inspects the binding itself. It saves the expression
and evaluation environment of an unforced promise, the function behind
an active binding, and whether the binding is locked. When two bindings
share a promise, rws can give the promise itself an ID. That way,
forcing either binding after loading computes the value just once for
both.

R also records whether it was evaluating a promise when the frame was
saved or a previous evaluation was interrupted. In either case rws
writes the promise as an object, with that state in its flags. Trying to
force it after loading gives R’s usual error in the first case and a
warning before restarting in the second. Feature bit 8 announces these
flags. A promise that C code has given attributes is written as an
object too, since a binding has no place for them.

An evaluation frame such as `with(list(x = 1, x = 2), environment())`
has two bindings for `x`. Removing the first reveals the second. An
environment made by evaluating an expression in a pairlist can even have
a cell without a name, or an attribute on a cell. Looking up names alone
loses this information.

For a plain frame with any of these properties, the writer walks its
cells in order. Each record holds a tag (possibly `NULL`), a value, the
binding flags and any attributes. A promise is written as an object. The
reader creates the environment with its first cell and registers it
before reading any value, then adds each later cell once the one before
it is read. A binding can therefore refer back to the environment, and a
truncated frame makes no more cells than its input holds. Removing a
binding can leave dimensions on an earlier cell that no longer match the
length of the frame. The reader keeps those dimensions just as it would
on a standalone pairlist.

Hashed environments still need their hash chains. A workspace must
restore named variables into an existing environment. In these cases the
writer marks shadowed bindings and records their count. The reader makes
each one in a temporary environment and inserts its cell in order. A
workspace cannot assign an unnamed cell and does not carry attributes on
the binding list itself. Save the environment as an object to keep the
whole frame.

Feature bit 7 announces direct frame cells. Feature bit 6 announces
shadowed bindings in a block of named variables.

[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
leaves the destination alone until it has read the end marker. Until
then it keeps each visible binding as its parts: a value, an active
function, or a promise’s code and environment, together with the
binding’s flags. It collects the names in a new environment and rejects
a name that occurs twice without being marked as shadowed. Each shadowed
binding gets a temporary environment of its own, as above. Once the
stream has ended, the reader checks that every binding can replace what
the destination has. Only then does it create them all in the
destination and insert the shadowed cells. A damaged value, trailing
data or a locked binding that cannot be replaced leaves the destination
as it was. Wrapper methods run during the read and see the destination
as it was before the load.

After the checks, the assignments can stop partway only if memory runs
out, or in R 3.6. R 3.6 has no `R_removeVarFromFrame()`, so to make way
for a binding of the other kind, active or ordinary, rws removes the old
one by calling [`rm()`](https://rdrr.io/r/base/rm.html). R code run
there (a trace, for instance) can change the destination. After such a
removal rws checks each later binding again and stops at the first that
can no longer be assigned.

An active binding normally stays unevaluated. There is an exception when
R serializes compiled code or the private state of an ALTREP object. To
check whether an environment is a namespace, R can call an active
`.__NAMESPACE__.` binding or an active `spec` binding in the environment
it names.

``` r

ws <- new.env(parent = baseenv())
ws$x <- x
ws$self <- ws
delayedAssign("n", length(x), eval.env = ws, assign.env = ws)

path <- tempfile()
rws_save(path, envir = ws, force = FALSE)
loaded <- new.env(parent = baseenv())
rws_load(path, envir = loaded)
unlink(path)

identical(loaded$self, loaded)
```

    ## [1] TRUE

``` r

loaded$x <- 1:3
loaded$n
```

    ## [1] 3

With `force = FALSE`, `n` is saved as a promise. That promise and the
name `self` both refer to the environment being saved. The writer uses a
special tag, `RWS_ROOT_ENV`, for each such reference. The reader
resolves it to the environment passed to
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md).
By the time R evaluates `length(x)`, the new `x` has three elements. A
function defined in `ws` gets its enclosing environment back the same
way.

rws records package namespaces by name. If R can’t load a namespace when
reading the file, it warns and substitutes the global environment.

Other environments can also refer to themselves. The reader first reads
the parent, creates the environment and registers its ID. Only then does
it fill in the bindings. A reference back to the environment now has
somewhere to go.

The order matters for functions too. To build a closure, the reader
needs its formal arguments, body and enclosing environment. What if the
environment contains the function itself? For a shared closure, a marker
after these three items tells the reader whether the recursive visit
already created the closure. If so, the marker supplies its ID and the
two paths lead to the same function.

### When a wrapper fails

Suppose a workspace contains a model and a terra raster. If terra is
missing when you load the file, you can still use the model. The reader
leaves the raster in its packed form, so you can unpack it later. If
terra failed to pack the raster in the first place, the writer saved it
without a wrapper and the file may lack the cell values. In either case,
rws warns about the raster after writing the file or assigning the
bindings. The single-object functions stop on wrapper errors.

For each wrapped object, the writer records the class, a package name
and the value returned by `wrap`. The package name tells the reader
where to find `unwrap`.

- An empty name selects the `rws` option in the current session.
- For a built-in terra wrapper, the writer records `"rws"` and the
  reader calls
  [`terra::unwrap()`](https://rspatial.github.io/terra/reference/wrap.html)
  directly.
- For a package declaration, the reader loads the named namespace if
  needed and looks up the class in its `.rws$wrappers` list.

The reader never tries a different source if the method is missing. Two
wrappers for the same class may store different data.

The reader normally calls `unwrap` and gives the result an ID. If it
can’t find or run the method, it gives that ID to the saved value and
records the failure against the ID. All references to the object then
share the same value. Two wrappers can both return `NULL`, so the value
alone can’t identify which object failed.

With `unwrap = FALSE`, the reader skips method lookup altogether. It
gives the ID to the packed value and records the class against that ID
without issuing a warning. With `wrap = FALSE`, the writer skips wrapper
discovery and writes ordinary objects, so the reader has no methods to
look up.

By default, the reader tries each `unwrap` independently. Suppose the
outer object’s saved data includes a list and one of its elements fails
to unwrap. The outer method receives the list with that element still
packed. It gets the same input if another variable shares the list and
the reader has already restored that variable. If the outer method also
fails, the reader records both failures.

A variable or list element can hold a packed value. A function needs its
original enclosing environment. Even if the wrapper saved the
environment as another environment, using it could make the function
find different variables and silently change its result. If the reader
encounters a still-packed object’s ID in this position,
[`rws_load()`](https://kevinushey.github.io/rws/reference/rws_save.md)
stops before assigning any bindings. The error names the variable, the
class and the role the object plays.

The same check applies to a promise’s environment, an environment’s
parent, the function of an active binding, a function’s formal arguments
and references from R’s own serialization of compiled code or an ALTREP
vector. When R’s serializer writes the attributes of an ALTREP vector,
the file doesn’t distinguish references in those attributes from
references in the vector’s private state. Both get the same check.

## Relying on R’s internals

rws finds each of R’s functions by name in the running R, instead of
linking against it. Most of them are in R’s C API. Where R has added an
API function since R 3.6, rws uses it when the running R has it and
falls back on the older function otherwise. Some fallbacks use R’s
internals, which an older R must then have. `src/rws-compat.c` makes
these choices.

Some of what R’s own serialization keeps is out of the API’s reach: the
promise behind a delayed assignment, whether an argument was missing,
the layout of an environment. For these rws uses R’s internals, which R
doesn’t promise to keep exporting. From R 4.6 on, rws needs none of them
to start. If a later R drops one, rws fails only for the objects that
need it, with an error that names the internal and the kind of object:

    rws: R 4.8.0 does not have SETLEVELS, which rws needs for missing arguments

Data frames, factors, matrices, lists and S4 objects of plain data need
no internal, and neither does a workspace of them. ALTREP wrappers, code
and environments do:

| Internal | What needs it |
|----|----|
| `SET_ATTRIB` | Reading an attribute whose name the object has already, or whose value is `NULL`. Writing a repeated attribute on a temporary ALTREP vector passed to R’s serializer. Before R 4.5, R must have it. |
| `SET_OBJECT` | Reading an object whose object bit is set without a class attribute, under an R that lacks `SET_ATTRIB` too. Before R 4.5, R must have it. |
| `LEVELS` | Writing calls, pairlists, closures, promises, missing arguments and environments saved cell by cell. Reading what R noted on calls, pairlists, closures and missing arguments. Writing ALTREP wrappers from R 4.6.2. Writing any vector before R 4.6, where R must have it. |
| `SETLEVELS` | Reading what R noted on calls, pairlists, closures, promises and missing arguments. Reading environments saved cell by cell. Before R 4.6, reading a vector that had room to grow. |
| `HASHTAB` | Writing environments. Reading a hashed environment with more bindings than chains in use. Writing shadowed bindings, and reading them anywhere but into a workspace. |
| `FRAME` | Writing an environment without a hash table. Reading environments saved cell by cell. |
| `Rf_NewEnvironment` | Reading environments saved cell by cell. Before R 4.1, R must have it. |
| `PRCODE`, `PRENV`, `PRVALUE` | Writing promises, and bindings to them. |
| `SET_PRCODE`, `SET_PRENV`, `SET_PRVALUE` | Reading promises. From R 4.6, most variables bound to promises need none of them. Before R 4.6, R must have them. |
| `Rf_allocSExp` | Reading promises, as the three above, and `...` lists. Before R 4.6, R must have it. |
| `R_findVarLocInFrame` | Writing bindings to promises or missing arguments. Reading missing arguments, and forced bindings whose promise kept its environment, which need `SET_PRENV` as well. Shadowed bindings. Before R 4.2, R must have it. |

More have stand-ins. Without `R_tryWrap`, the reader copies the data of
an ALTREP wrapper instead of sharing it, as it does for a list before R
4.4.0, which has the first wrappers for lists. A wrapper can be reached
from inside the list it wraps, and a copy of that list would miss the
elements not yet read. So the writer puts such a wrapper around a twin
of the list. Without `utf8locale`, rws asks R for the name of the native
encoding. Without `R_interrupts_pending` and `R_interrupts_suspended`,
and `UserBreak` on Windows, the writer can neither hold interrupts nor
see them (see “Temporary storage” below). It then calls
`R_CheckUserInterrupt()` between two vectors, once 16 MiB have gone
through it since the last call. That runs R’s event handlers, and R code
that handles an interrupt can resume the write, so each call is a
callback. Without `R_withCallingErrorHandler`, which R has from 4.0 on,
R code that handles an error of R’s own during a write, such as a failed
allocation, cannot be interrupted until it is done.

## Saving memory

### Deciding what to track

The writer’s table maps an object’s address in R (its `SEXP` pointer) to
its ID. Looking up `x` never involves scanning its elements, whether it
holds ten integers or ten million. A reference in the stream uses the ID
to look up an object the reader has already created.

The reader starts with room for 64 objects and 64 strings. Each table
doubles until it holds 4,096 entries. From then on the reader adds pages
of 4,096 entries, so only a small directory of pages needs copying when
it grows. Dividing an ID by 4,096 gives the page number and the
remainder gives the position on that page.

The table itself costs space. Consider a list of a million small
vectors, each reachable only from its own slot. On R 4.0 and later,
`write_item()` uses R’s reference counts to write such vectors inline,
skipping both the lookup and the table entry. That also saves a first
pass over the list to count references. On R 3.6, rws conservatively
tracks objects that might be shared because R’s bookkeeping can miss
references from other objects. When the package calls `rws_init()`,
`choose_references()` in `src/rws-compat.c` selects the reference checks
for the running version of R.

Some objects always need an ID. An ordinary environment has an identity
that must survive a cycle. The outer list in our example also gets an
ID, since a C caller can hold a reference that R doesn’t count.

Keying the table by address assumes that an address keeps naming the
same object. R code can run during a write: a wrapper method, for
example, or an ALTREP method. If that code drops an object that already
has an ID, R can give its address to a new object, which the table would
then take for the old one. So before each callback the writer holds a
reference to the objects and strings that have been given IDs since the
previous one, which keeps R from collecting them. R’s serializer
likewise holds every object in its reference table. An object whose ID
comes after its contents, such as an environment after its enclosure, is
held from when the writer reaches it. The writer also holds what it is
in the middle of writing, whether or not it has an ID, or R code could
drop a vector whose data the writer is still reading. When the write
ends, it releases them and lowers their reference counts again, so that
the next write sees the same owners as this one.

The writer keeps a list of what it has to hold at the next callback. For
strings, which can number in the millions, the list stops growing at
4,096 entries or a sixteenth of the table’s slots, whichever is larger.
Past that, the writer drops the list and finds the new strings at the
callback by looking through the table for IDs it has given out since the
last one.

### Sharing after a read

On builds of R with memory profiling,
[`tracemem()`](https://rdrr.io/r/base/tracemem.html) lets us check
whether both list slots point to the same vector. Comparing the values
with [`identical()`](https://rdrr.io/r/base/identical.html) alone would
also succeed for two copies.

``` r

pair <- rws_unserialize(shared)
if (capabilities("profmem")) {
  print(identical(tracemem(pair[[1]]), tracemem(pair[[2]])))
  untracemem(pair[[1]])
}
```

    ## [1] TRUE

``` r

pair[[1]][1] <- 0L
identical(pair[[2]], x)
```

    ## [1] TRUE

The restored pair needs one 256 KiB payload until the assignment. R then
makes a private copy for the first slot. The reader takes care to avoid
triggering a copy for a vector with only one owner. When it replaces a
small object table, it clears the old entries. At the end of the read it
clears every object page. Otherwise its own temporary references could
make a vector look shared on its first modification.

A second list in `src/rws-read.c` keeps unfinished objects alive across
recursive calls. The reader clears these slots as it finishes each
object. This list grows with nesting depth and avoids using an entry on
R’s fixed-size protection stack for every enclosing list.

### Different attributes on the same data

When you change just the attributes of a shared vector, R can put a
wrapper around the original vector using ALTREP, R’s mechanism for
alternative vector representations. For example, applying
[`unname()`](https://rdrr.io/r/base/unname.html) to a named vector can
hide a long vector of names while keeping the elements.

For a simple wrapper around an ordinary vector, rws reads the elements
from the underlying vector. Asking the wrapper for a data pointer can
itself cause a copy. If rws encounters both versions, it can write the
elements with the first and use `RWS_SAME_DATA` with the second. Each
has its own attributes. If only the unnamed version is saved, the hidden
names stay out of the file.

The reader asks R for a new wrapper and falls back to a shallow copy if
R can’t make one. There are also limits to what rws can track. For
instance, rws delegates bytecode, builtins and ALTREP classes other than
base wrappers to R’s serializer. R can call back into rws to save an
embedded environment as a regular item, recording its position in the
serialized code. Vectors inside compiled code have no such callback and
can appear again elsewhere in the file.

A list and a copy with different attributes usually share their
elements. Suppose the list contains an environment that in turn holds
the copy. In this cycle, rws writes elements that nothing else refers to
once for each list if they come before the environment, and those after
it stay shared. Where the copy holds the list instead, it writes all
such elements once for each. The environment itself stays shared, as do
elements that other objects refer to. See
[`?rws_save`](https://kevinushey.github.io/rws/reference/rws_save.md)
for the full list of exceptions.

### Temporary storage

For a file, rws writes the stream as it goes. It writes to a temporary
file beside the destination and replaces the destination only after the
file closes successfully. `R_UnwindProtect()` arranges for cleanup of
open files and C buffers even on an R error or interrupt.

For
[`rws_serialize()`](https://kevinushey.github.io/rws/reference/rws_write.md),
the entire result has to fit in a raw vector. For ordinary logical,
integer, double, complex and raw vectors, the uncompressed writer
*borrows* payloads of at least 4 KiB. It records each address, length
and position in the output and keeps the data alive. Once it knows the
final size, it allocates the raw vector and copies each borrowed span
directly into place. Before any callback into R, it copies pending
borrowed spans into intermediate storage so a callback cannot change or
release their data. Spans still borrowed at commit are copied directly
into the result.

R takes an interrupt when a garbage collection ends, which any
allocation can bring about, and the R code that handles it can change
what the writer has borrowed. So the writer holds interrupts from the
header to the end of the write: R records one, and leaves it at that.
When it compresses, the writer checks for a recorded interrupt at every
block, and more often in searches that can take long. If it finds one,
it closes itself first, which deletes the temporary file, and then has R
handle the interrupt. The handler finds no write to resume, and gets an
error if it tries. An uncompressed write checks only before it runs
other code. The writer lets go of interrupts while it runs a wrapper
method, or R’s serializer where that can run R code. R handles one that
comes then, as in any R code, and a handler can resume it: the writer is
ready for a callback there. It also lets go before an error reaches the
handlers of the code that asked for the write, as they can run for as
long as they like.

R’s serializer writes compiled code, and a workspace can hold hundreds
of functions. It runs no R code for most of them, so the writer keeps
its hold, with which R’s own look for an interrupt returns at once, and
has nothing to copy. `runs_code()` in `src/rws-write.c` first looks
through what R is about to write for what does run R code: an ALTREP
vector of a package’s class, whose methods R calls; an environment that
R writes by name, where it warns of a package’s and can call the
function of an active binding to tell a namespace; and a function that
is not compiled, which R compiles while a package that asks for that is
being built. It gives up after 65,536 objects. Any of these is a
callback.

Nothing tells whether R compiles such functions but
[`compiler::compilePKGS()`](https://rdrr.io/r/compiler/compile.html),
which sets that and returns what it was. The writer calls it as a write
begins, puts back what it found, and trusts the answer until the first
callback, as only R code can change it.

A check only reads the flags in which R records an interrupt, whereas
`R_CheckUserInterrupt()` runs R’s event handlers first. Ctrl-C in a
terminal sets those flags, and so do RStudio and Positron, from outside
R’s event loop. A check misses an interrupt that only an event handler
records, as Rgui does for its Stop button, and the time limits of
[`setTimeLimit()`](https://rdrr.io/r/base/setTimeLimit.html). The reader
still calls `R_CheckUserInterrupt()`.

In our example, the writer holds a few bytes of metadata and a
description of where to find the 256 KiB of integers. This saves a 256
KiB intermediate copy. The returned raw vector still owns its bytes
independently of `x`. With compression, the writer can borrow blocks it
decides to store unchanged, but it must keep the compressed bytes it
produces until it assembles the result.

## Performance optimizations

### Moving large vectors

Without compression, rws stores the bytes of an ordinary integer vector
exactly as they sit in memory. The same applies to logical, double,
complex and raw vectors. This is why rws requires a little-endian
machine. A single call to `rws_put_payload()` handles all the elements
of `x`.

The file writer gathers small writes in a 256 KiB buffer. The payload of
`x` would fill that buffer by itself, so the writer flushes the
preceding tags and writes directly from R’s vector. On input,
`read_atomic()` allocates the destination vector at its final length.
After using any bytes it has already buffered, the reader can read a
remaining span of at least 256 KiB straight into that vector.

### Looking up strings and list elements

A character column presents a different problem. Each element points to
a string that may occur in many rows or even in other columns. Strings
have their own sequence of IDs. The writer records a new string’s
encoding, length and bytes once. A repeat takes a single variable-length
integer, with the low bit set to distinguish it from a new string. Zero
stands for `NA_character_`.

The writer looks up strings and objects in the same hash table. A
collision sends the lookup to the next slot, and the table doubles
before it would become more than five-eighths full. The spare slots keep
these searches short. Once the table outgrows the processor cache,
waiting for the first slot can cost more than the search.

On compilers that support prefetching, `write_strings()` asks for the
string and its likely table slot eight elements ahead. The processor can
fetch them while the writer handles the intervening strings. For lists,
the writer prefetches a table slot only when the previous element needed
a lookup. On input, the reader caches a pointer to each page of strings
so it can look up a string without calling into R.
`read_repeated_strings()` handles runs of known IDs and missing values
directly from the current buffer, returning to the general reader for a
new string or more input.

## How compression trades time for space

With `compress = TRUE` (also called `"balanced"`), rws leaves the header
and the checksum uncompressed and divides what lies between them into
blocks. Each decodes to at most 256 KiB. Logical, integer, double and
complex payloads of at least 4 KiB start a fresh block so rws can
exploit the element type. Small payloads travel with the surrounding
tags and lengths.

[Encodings and what they
save](https://kevinushey.github.io/rws/articles/encodings.html) lists
every encoding described below, the modes that try it and what it saved
on a suitable input.

Our two vectors contain exactly the same values in different orders.
Each fills one block. We can now measure what the order costs.

``` r

mixed <- rws_serialize(list(x, x), compress = TRUE)
ordered <- rws_serialize(list(runs, runs), compress = TRUE)

c(plain = length(shared), mixed = length(mixed), ordered = length(ordered))
```

    ##   plain   mixed ordered 
    ##  262193   16444     112

``` r

identical(rws_unserialize(mixed), list(x, x))
```

    ## [1] TRUE

### Packing a narrow range

For `x`, the smallest nonmissing value is 100. Subtracting it gives
codes 0, 1 and 2, leaving code 3 for `NA`. The block needs only two bits
per integer. That gives `65536 * 2 / 8` = 16,384 bytes before headers
and other items. A block of just one repeated integer needs zero bits
per element. The block header describes the entire block.

For doubles, the writer tries to express the values as whole numbers
divided by a common power of ten, from 1 through `10^9`. For example, it
can encode 12.34 as 1234 divided by 100. It checks that the division
recovers the original bits. Builds without IEEE 754 double-precision
division can only use a divisor of 1 and can’t read blocks that require
another divisor.

The header can store exact bits for up to three distinct exceptions,
such as negative zero or a particular NaN. If the codes need more than
32 bits or a fourth exception turns up, the writer abandons packing for
that block.

### Giving each character column its own indices

Suppose a column contains just four airport codes. If thousands of other
strings came first, the ID of each airport could take several bytes.
With compression, rws can write the four labels through the usual string
table, then give each row a local index from 0 to 3. Those indices fit
in two bits apiece, wherever the column appears. The order of the
columns stays the same.

The writer considers a local dictionary for character vectors of at
least 1,024 elements. It first looks for long runs or short cycles in
two samples. Ordinary references already compress well in those cases.
Otherwise it collects labels in order of first use, counting `NA` as a
label. Short vectors and vectors with few repeats can still use a
dictionary if the writer estimates it will save space. See [Strings and
text](https://kevinushey.github.io/rws/articles/encodings.html#strings-and-text)
for the label limits and when the writer estimates the cost.

In compact mode, a data frame column can exceed the usual label limit if
the writer codes its indices from their contexts. The writer checks that
the estimated cost beats ordinary references and a trial of regional
dictionaries.

Compact mode can also try a larger dictionary for each region of the
column. It compresses a quarter of the first region’s rows, or 4,096 if
that is more, with and without that dictionary. The dictionary has to
come out smaller, or not much larger where most labels are new to the
file. A column whose equal strings are next to each other, such as the
players of a table by player and season, mostly has its dictionary
without this trial, since the index then takes about a bit for each row.
The next eligible region that repeats some of the first, or of the one
before it, gets a second trial, which decides whether the rest of the
column goes on with dictionaries. That trial compresses the references
without a dictionary against those of the region that it repeats, to
model what one region written that way gives the next.

When the dictionary fits, a second pass writes the indices one block at
a time, using the same compression as for integers. This extra pass can
cost time on save. The reader looks up each index directly in the
dictionary. Feature bit 2 announces dictionaries.

### Storing differences between string IDs

If a second vector contains a sorted subset of the first, consecutive
string IDs often differ by only one or two. When the writer skips a
local dictionary, all compressed modes sample adjacent pairs at varying
offsets throughout the vector. If most of the sampled steps are small,
the writer stores differences from the previous ID, starting from zero.
A missing value leaves that ID unchanged. New strings still enter the
global table in order, so later vectors can refer to them as usual.

### Packing hexadecimal keys

A vector can mix 32-digit hexadecimal keys with UUIDs or references to
earlier strings. That makes it difficult to group the digits at the same
position across keys. Balanced and compact modes sample text blocks for
these keys and try storing the digits as 16 bytes. They compress the
punctuation and case choices together with all intervening bytes. A key
with mixed case stays in that intervening stream. The reader
reconstructs the whole block before processing any strings, so the order
of string IDs stays the same.

### Shuffling bytes

For `runs`, the order gives the compressor more to work with. Shuffling
groups the first byte of every integer together, then the second byte,
and so on. Each group is called a *plane*. Here each plane contains long
runs of identical bytes. Even for doubles whose low bytes vary widely,
the high bytes can repeat often.

`src/rws-filter.c` shuffles groups of 16 elements using NEON on AArch64
and SSE2 on x86-64, with scalar loops for leftover elements and other
targets. The writer can give each plane its own Zstandard frame so the
compressor can adapt to each byte position separately. It uses
compression level 1. After shuffling or packing, searching longer for
matches usually saves little.

### Deciding how much to try

The block encoder in `src/rws-compress.c` starts with the cost of
storing the original bytes. It compares candidate sizes **including the
block header**. Candidates for a numeric block include shuffled bytes
compressed with Zstandard, packed bits, and packed bits compressed with
Zstandard. If none saves space, the block stays unfiltered and
uncompressed. Block headers can therefore make incompressible input
slightly larger.

In `"fast"` and `"balanced"` modes, the writer looks for repeated values
in the first 4 KiB of doubles that don’t pack. If many values repeat or
a few account for at least half of the sample, it also tries Zstandard
without shuffling. This lets the compressor match all eight bytes of a
value at once. A column with mostly missing values and a few
measurements can benefit even when the measurements themselves are all
different.

Trying every method on every block of a long column would repeat a lot
of work. When packing wins, the writer can try just the packed forms on
subsequent full blocks. It checks the bit width, compresses a 4 KiB
sample of shuffled bytes and checks the packed result against the
earlier block. When Zstandard wins without shuffling repeated doubles,
the writer checks that the next block still has repeats and cannot be
packed. It can skip shuffling the whole block if the compressed size
stays small and a shuffled 4 KiB sample drawn from all four quarters
compresses to a similar size. The samples move within each quarter on
successive blocks. The writer revisits either choice after at most seven
such blocks, or sooner if those checks detect a change. Skipping a trial
can lead to a larger block. Every method is lossless.

Both `"fast"` and `"balanced"` use these shortcuts. Balanced mode also
samples blocks for outliers and local changes of range. It can pack a
narrower range by setting aside a few outliers, or split a block into
smaller blocks with their own ranges. When the whole block has no
ordinary packing plan, balanced mode requires two of four samples to
pack more tightly than the winning encoding. Compact needs one.

Balanced mode also samples adjacent integers. If their differences span
a narrow range, the writer tries packing the differences. For packed
doubles, it can try padding each code to a whole number of bytes so
Zstandard can match repeated values. It compresses a short prefix first
to see whether a full trial is worthwhile. Both methods must beat the
current best size for the whole block, including its header. Fast mode
skips these extra searches.

With `"compact"`, the writer tries both methods on all eligible blocks,
including differences between exact decimals. It considers each numeric
block independently of the preceding block’s choice of encoding, except
in the index of a row dictionary.

For double blocks of at least 64 KiB, compact mode samples the first and
last 4 KiB and short runs spread over the interior. It looks for repeats
of the low four bytes of a double. Model residuals, for example, can
share these bytes even when the values differ. Matches can trigger a
trial without shuffling, even for values that pack.

The writer also checks whether to compress all eight shuffled planes
together. It tries a single frame if the separate frames total less than
8 KiB, save at most one plane’s worth of bytes, or have matching runs at
sampled positions. Integers and shorter double blocks always get this
trial.

A block of integers or doubles over 64 KiB is compressed without
shuffling only if a sample of it doesn’t rule that out. The writer
compresses 8 KiB from the middle of each quarter, and leaves the trial
out if that comes to over a fifth more, for its size, than the best
encoding so far. A sample can miss sequences that repeat over longer
distances, so the writer also looks up 1,024 pairs of neighbours from
all over the block. If over a third of those that come back have the
same element after them, it tries the block all the same. It always
tries blocks with runs and those that already take less than a 32nd of
their size. All these checks can miss savings between samples.

Balanced mode samples long numeric columns for patterns such as a common
stride, small changes between neighbours or a value predictable from
earlier columns. For example, a flight delay may be close to the
difference between two time columns. The writer skips blocks shorter
than 8,192 values and blocks already below four bits per value. It keeps
up to 4 MiB of keys from recent columns for this search. Readers of
files using numeric prediction keep up to 20 MiB of keys. A column of
more than 524,288 rows is a key past those too, while the newest such
keys fit in 64 MiB more.

Compact mode also tries local palettes, sparse patches and predictions
based on earlier columns. For example, if one column is twice another, a
linear predictor can reduce the second column to a run of zeros. The
writer also checks for slopes shared by nearby rows, even when the
offset changes between groups.

When rows with the same key have matching values, compact mode can
predict a number or string dictionary index from its last occurrence
under that key. For example, a plane’s registration may predict its
model across many flights. The writer keeps the original row order and
records the exact differences for any exceptions.

Both balanced and compact modes look for doubles produced by multiplying
integers by a common factor such as `0.01` or dividing by a small
integer such as `3`. A sample suggests a scale. The writer checks the
original bits of each value before using that scale.

For lists of small records, both modes can gather short numeric fields
into separate streams within a block. A map puts the fields back into
their original positions on read. When the fields to gather are all
doubles or all nonscalar integer vectors, balanced mode first checks
that the first 32 values pack into at most 24 bits each. Compact mode
tries the layout without that check.

For ordered doubles such as fractional timestamps, nearby bit patterns
often differ only in their low bits. Compact mode can treat the patterns
as ordered integers and store the differences, or the changes in those
differences. A sample of each block says which of the two to try, if
either. Each block starts afresh. The reader reverses the integer
operations exactly, even for missing values and signed zero.

Arrays read from netCDF files and rasters often hold doubles that are
single-precision floats. When every double in a block is such a float,
except at most one other value such as `NA`, balanced and compact modes
can store each as the 32-bit pattern of the float, turned into a key
that follows the order of the values. Balanced mode stores the
differences between successive keys, and compact mode also tries the
keys themselves. The writer narrows each value with integer operations,
not a conversion by the processor, so the reader restores every bit,
including NaN payloads and subnormal floats.

In an array, the neighbour along the first dimension is not always the
closest value. When time comes first, the same place one step later can
be further off than the next place at the same time. For each block,
both modes sample whether the differences from the key one stride back,
along a later dimension, take fewer bits, and if so store those instead.
The block records the stride, so the reader needs no dimensions, and
elements within a stride of the start of the block differ from the
previous key.

For a conversion such as `fahrenheit = 1.8 * celsius + 32`, balanced and
compact modes can store the slope and offset along with the bits that
differ between the prediction and the original values. Those corrections
preserve the exact result even when the fitted coefficients differ
slightly from the ones used to make the column. The writer can fit
separate lines to consecutive groups of rows, or predict a quotient or
remainder from a column of whole numbers.

Both modes keep a separate history of earlier columns for derived values
and selections, which can increase memory use on both write and read.
Fast mode keeps it only for selections from a matrix, and starts it at
the first matrix that could be a source. Compact mode can also try
Zstandard level 6 on text and metadata.

For the level 6 trials, a block must contain at least 4 KiB of text or
metadata. Atomic vector data can occupy at most a quarter of the block.
Compact mode can use up to 2 MiB of preceding eligible blocks as a
dictionary. It also tries level 6 on the block alone unless the prefix,
string planes or hexadecimal keys already saved enough space to [skip
that
trial](https://kevinushey.github.io/rws/articles/encodings.html#strings-and-text).
An ineligible block without a filter clears the writer’s history. One
with a filter, such as packed numbers or the index of a string
dictionary, is left out of the history, which continues after it. The
writer uses the dictionary only if it saves space after counting the
four bytes for the prefix length. After a block where it does not, as
with random keys, the writer passes over the next few blocks that
compress about as well and repeat none of the text before them. After a
block where it does, the writer leaves out the frames without a
dictionary for the next few that compress about as well. The reader
keeps this history only for streams that use it.

A vector can have several possible layouts. The writer measures their
sizes one block at a time and writes the chosen layout once. Measuring
leaves the stream’s version flags, text prefix, block totals and count
of bytes alone. Often every other layout loses to the ordinary blocks,
which were compressed in full to measure them. The writer keeps those
blocks, up to 64 MiB for one vector, and writes them instead of
compressing the vector again. Blocks that are stored unchanged stay in
the vector until then. No callback comes between the two, so the vector
cannot have changed. The rows of a wide matrix are kept the same way
when they win, with every block copied: a row is gathered into a buffer
that the next row reuses. They have 64 MiB of their own, beside what is
kept of the matrix as one vector, and are compressed again if they take
more. For a proposed split of one block, the writer keeps the original
candidate and stops once the smaller blocks would cost at least as much.
It can still borrow unchanged parts of the input.

The trials take their working space from a buffer that the writer keeps
from one to the next, and that grows to what the largest of them asks
for. Once an object is written, the writer frees the buffer if it has
grown past 1 MiB: a later vector would otherwise take its own memory
beside the space of a trial that is long over.

The reader gets the chosen method from each block header. It can decode
a whole block that fits in the requested span into the final vector,
using reusable scratch space to undo any filter. This keeps the space
for decompression independent of the length of the column.

### Equal data in separate vectors

In all three compressed modes, the two vectors in `list(x, x + 0L)` from
the opening example can cost almost as little to save as `list(x, x)`.
The writer keeps up to 256 recent literal payloads, including vectors
reconstructed from shared masks. They can occupy at most 16 MiB
together. Logical, integer, double, complex and raw vectors qualify when
their element data occupies at least 16 KiB and fits the budget. Each
new entry displaces the oldest entries until it fits.

Fast and balanced modes sample nine eight-byte words spread across each
vector. They compare every byte of the most recent vector with a
matching type, length and sample fingerprint. Compact mode hashes all
the bytes and checks every candidate until it finds a match.

A shorter vector has no such entry, as the reader would have to count it
too. Under 4 KiB it shares a compressed block with what surrounds it,
and a copy in the same block costs next to nothing. The writer puts
copies of a vector of 4 to 16 KiB there as well, once there have been
enough of them close together to make up for the filters that the first
one goes without. The reader finds the bytes either way.

Other code can change a vector by reference, as `data.table::set()`
does. Before inspecting ALTREP metadata such as a class or namespace
spec, calling a class wrapper or invoking R’s serializer where that can
run R code, the writer copies any candidates it still borrows. It can
then compare against their original bytes even if the callback changes a
vector. It also copies the keys of derived columns, of row maps and of
context coding at that point, having left them in their vectors until
then. A vector of 16 KiB or more that is a candidate and a key, or a key
of several kinds, is copied once: the histories share the copy, and it
is freed when the last of them lets go of it. So does the key that
linear prediction and mixed radix have of an integer vector of up to
524,288 elements, which is all of them. A shorter candidate is copied
into room that the writer set aside for those, whether or not it is a
key. A double vector is a context key by the two halves of each element
folded into one, which is a copy of its own: the writer folds them at
that point too, or earlier, once a column is coded with the key. For a
character vector that is a copy of its pointers, as both sides hold
every string of a stream to its end. All modes finish copying any blocks
still waiting on the original data.

The reader and writer use the same rules in `src/rws-history.c` to
remember a literal before its attributes. A matrix enters each eligible
history once, in its original column order. Temporary row indices and
object references add no entries. A whole-payload reference adds none
either, except to the two histories of keys that later columns are coded
from. Each keeps and evicts its keys by its own rules, and the bytes a
reference repeats have often left both by then. A referenced integer or
double vector of at least 1,024 elements, transposed or not, becomes the
next key of the column history, from which linear and mixed-radix blocks
take their keys. A referenced logical, integer or double vector of 1,024
to 67,108,864 elements, transposed or not, becomes the next key of the
context history, from which columns coded from their contexts take their
keys. The writer adds the key whenever it tries context coding, and the
reader for every file that sets bit 43. Ordinary string dictionary
indices supply lookup, column and context keys one block at a time. The
context history copies them, and the other two share its copy.

On a match, the writer records the slot number in one byte. The reader
holds the earlier vector in a list while the history refers to it.
Before an unwrap method or a method of a package’s ALTREP class can
change it, the reader copies the history, once for each vector as the
writer does, and starts copying each new entry. It always copies the
referenced bytes into a new vector and reads its own attributes. The two
vectors still occupy separate memory after loading. A reference to the
same object, as in `list(x, x)`, still uses an object ID and restores a
single vector.

An integer or double matrix can also supply its transpose. The writer
checks the dimensions, samples nine positions and verifies every byte of
the first candidate that passes. It records the slot and the new row
count. The reader transposes the stored data in tiles directly into the
new vector. If a stream uses only transposed references, the reader
needs to retain only integer and double payloads with attributes. Set
`RWS_TRANSPOSE=0` to skip this search.

An integer or double matrix can also be a selection of the rows of an
earlier matrix with the same number of columns, or of the columns of one
with the same number of rows. The writer looks for such a matrix among
the keys of row maps, newest first. It hashes the first element of every
row, or the first eight of every column. Only where the candidate has
each of those does it hash and match whole lines, for at most four
candidates. It verifies every byte, and writes the slot and a bitmap or
the number of each line only if they take less space than the matrix’s
ordinary blocks. The reader copies the lines into a new vector, which
enters the histories as a literal on both sides. Set
`RWS_MATRIX_SELECTIONS=0` to skip this search.

In compact mode, a double matrix of at least 1,024 rows can be the
product of an earlier matrix with as many rows, among the same keys, and
a factor: another key, or a vector that the list of the matrix wrote
before it, as a [`prcomp()`](https://rdrr.io/r/stats/prcomp.html) fit
has its rotation before its scores. Up to four such vectors are tried as
a center and a scale for the columns of the earlier matrix. The writer
computes 16 rows of each candidate in the order of the reference BLAS,
with fused steps and with steps that round twice, two columns first. For
one that matches, it measures the ordinary blocks, and then computes and
compares every row. A row dictionary can still take less. Otherwise the
writer writes the slot of the source, the factor or its slot, the
center, the scale and a hash of the result. The reader computes the
product in bands and checks the hash. A workspace writes a list that may
hold such a product right behind the matrix it would be a product of.
Set `RWS_PRODUCTS=0` to skip the search and keep the order of the names,
and `RWS_PRODUCTS=1` to search in balanced mode, which leaves the time
of the product out of its loads otherwise.

## Choosing what to measure

In the example, compression shrinks the stream but the restored integers
still occupy 256 KiB. Sharing saves space both in the stream and in the
restored workspace. To keep that benefit, save related objects together.
Each call starts a fresh table of IDs.

For a large workspace, measure save time, load time and file size
separately, with and without compression. Use the file interface if the
result belongs on disk, so the measurement excludes the cost of building
a complete raw vector in memory. The
[benchmark](https://kevinushey.github.io/rws/articles/benchmark.html)
makes these comparisons for several kinds of data.
