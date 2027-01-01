# Checking borrowed pointers

A writer leaves the data of large vectors where they are, and both a
writer and a reader hand out pointers into buffers that they later grow
or fill again. `tools/borrows.py` checks two rules over the whole
library:

1. No pointer is used once the memory that it points into was freed,
   moved or filled with something else.
2. A writer runs no R code while it has pointers into R's vectors that
   the code could change or drop: `rws_writer_before_callback()` comes
   first.

The second is the rule that 7bb50b96, 421f5b18, cfdc003a and 8f3751e8
restored where it had been broken. On the sources before 7bb50b96 the
checker reports the seven calls that the commit replaced, and on those
after it none of them.

## Running it

From the repository root, with clang on the path:

```sh
python tools/borrows.py
python tools/test-borrows.py
```

It takes a few seconds and needs nothing but Python and clang. It prints
what it finds and exits with 1, or says that there is nothing to report.
`--stats` adds how much was looked at. It has only been run with clang
20 on Windows so far.

It reads the LLVM IR that clang makes of each source without optimizing
it. `RWS_CHECK_BORROWS` is defined for that, and for nothing else: the
notes below are empty in every build.

## The notes

They are in `src/rws-borrows.h`. Most are on fields. What each function
frees, moves, returns or keeps is worked out from them, so few functions
need any.

| Note | Says |
|---|---|
| `RWS_OWNED` | the field has memory of its own, which something frees or grows |
| `RWS_POINTS_INTO(field)` | it points into what `field` of the same struct owns |
| `RWS_POINTS_INSIDE` | it points into the memory that its struct is in |
| `RWS_ADDRESS_ONLY` | it is only compared, and never followed |
| `RWS_LENDS_TO(holder)` | the function leaves the holder with an address that is R's |
| `RWS_SETTLES(holder)` | R code can do no harm to what was lent before it |
| `RWS_MOVES(place)` | the function fills the place again without freeing it |
| `RWS_SWAPS(a, b)` | the memory of the two changes hands |
| `RWS_GIVES` | what the function returns is the caller's |
| `RWS_TRUSTED(why)` | the next statement is safe, for a reason the checker cannot see |

A field that is freed without `RWS_OWNED` is reported, and so is one
that has it and is never freed, a field that keeps a pointer into what
another owns without saying so, and an `RWS_TRUSTED()` that nothing
needs. The notes cannot fall behind the code without a report.

`tools/borrows-r.txt` says what each of R's entry points can do. One that
is called and is not listed is reported.

## Reading a report

```
rws-qr.c:3589: passes to put_doubles() a pointer into rws_writer.scratch,
taken on line 3537, after rws_plan_matrix() on line 3555
```

Take the pointer again after the call, or keep an index in its place. For
R code, the lines below a report are how it is reached with something
lent. Call `rws_writer_before_callback()` first.

`RWS_TRUSTED()` is for what depends on a value, as where a flag says
whether the writer has settled. Give the reason that makes it safe. A
reviewer has to be able to check it, as the checker does not.

## What it does not check

A clean run is no proof. It leaves out:

- **ALTREP methods.** Asking an ALTREP vector for its length or elements
  can run the code of a package, which is what 421f5b18 and cfdc003a were
  about. `--stats` counts the calls that could.
- **Garbage collection**, and so whether an object is protected.
- **Bounds**, null pointers, and memory that was never set.
- **What a reader hands over**: that `before_handover()` comes before
  other code gets something that was read.
- **Interrupts.** R's allocations count as running no code, which holds
  while a writer holds interrupts: see `rws_hold_interrupts()`.
- **Pointers to local variables** that a struct keeps for longer.
- **Two parameters that are the same.** They are taken to differ. Structs
  of one type that are reached through other pointers are taken to be the
  same one.
- **Code that clang does not compile**, for another system or processor,
  and `src/init.c`.

The effects in `tools/borrows-r.txt` were read from R's sources by hand,
and the stand-ins in `rws-compat.c` are taken to do no more than what
they stand in for.
