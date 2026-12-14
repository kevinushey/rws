# What it costs to drop compiled closure bodies

For [#209](https://github.com/kevinushey/rws/issues/209), keep bytecode
by default. Replacing it with expressions cut compact output for two
collections of package functions by almost 80%. It also changed what R
got back and made the first calls much slower in a workspace of small
functions. These measurements leave the API and file format unchanged.

## Size

Run `Rscript --vanilla tools/bytecode.R` with rws and bench installed.
The script measures lists of the closures in each namespace. It replaces
each compiled closure in the list with a copy built from its expression,
formals and environment, restoring its attributes including source
references. Assigning `body(f) <- body(f)` alone dropped those attributes
on this version of R. The script checks each round trip by comparing
R's serialization with that of the corresponding input.

| Namespace | Closures | Mode | Original bytes | Expression bytes |
|---|---:|---|---:|---:|
| tools | 850 | none | 13,534,501 | 1,657,963 |
| tools | 850 | compact | 2,196,775 | 476,440 |
| stats | 984 | none | 9,860,158 | 1,383,964 |
| stats | 984 | compact | 1,838,152 | 380,824 |

All these closures were compiled. Copies only replace entries in the
list. Closures reached through other objects can still carry bytecode.
The savings in a workspace that also holds data will depend on how much
of it is compiled code.

## Loading and first calls

The script saves 256 functions in a compact workspace. Half sum their
input in a loop and half use `sum()`. Each adds a different constant so
that one compilation cannot serve every function. Each pass calls all
256 functions once on `1:20` and checks their results outside the timer.
The workspace shrank from 2,436 to 1,276 bytes.

Times are medians in milliseconds across seven fresh R processes on
macOS arm64, R 4.6.1, rws at `e1c4fac`. Run the script in a fresh process
each time to avoid reusing code from R's JIT cache. Loading measures
`rws_load()` with a warm filesystem cache. The last column counts
compiled functions on load and after each pass.

| Bodies | JIT level | Load | First | Second | Third | Compiled |
|---|---:|---:|---:|---:|---:|---|
| Original | 3 | 0.49 | 0.14 | 0.14 | 0.14 | 256/256/256/256 |
| Expressions | 3 | 0.30 | 66.80 | 43.56 | 0.16 | 0/128/256/256 |
| Original | 0 | 0.51 | 0.14 | 0.13 | 0.14 | 256/256/256/256 |
| Expressions | 0 | 0.31 | 0.25 | 0.24 | 0.25 | 0/0/0/0 |

With JIT enabled, recompiling all the functions cost far more than the
fraction of a millisecond saved on load. With JIT off, the expressions
stayed uncompiled and each pass cost more. In practice a session may
call only a few functions, and R can leave some functions uncompiled.

## Round-trip behavior

Rebuilding at R level models the space and call costs. It cannot preserve
all the private JIT flags, and matching results on this workload does
not establish equivalence for arbitrary code. If an explicit option is
ever added, restrict it to closure bodies in `write_closure()`. Keep
writing the no-JIT and maybe-JIT flags from the original closure there.
The reader already restores those flags independently of the body.

Leave promises and standalone bytecode alone. `write_code()` serves
promises as well as closures. Its existing expression fallback protects
references to a named environment when a workspace is loaded into a
different one. Changing that fallback globally would also affect promises.
