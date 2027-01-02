#ifndef RWS_BOUNDS_H
#define RWS_BOUNDS_H

/*
 * What the checker in tools/bounds-proof is told about how much memory
 * there is. It checks that no read or write goes past what a pointer was
 * given. See tools/bounds.md.
 *
 * All of these are empty in a build. Only the checker defines
 * RWS_CHECK_BOUNDS, and it only works with clang. A number in a note is
 * made of whole numbers, of fields of the same struct or of parameters and
 * their fields, with + - * / % << >> & and ?:, and a claim of comparisons
 * of those with && || and !. NULL is zero, and sizeof takes the name of a
 * type. XLENGTH(x) or LENGTH(x) is the length of the vector 'x' of R's,
 * and TYPEOF(x) its type.
 * A number is taken not to overflow.
 */
#ifdef RWS_CHECK_BOUNDS

# define RWS_BOUNDS_NOTE(text) __attribute__((annotate("rws-bounds:" text)))
# define RWS_BOUNDS_TEXT(x) #x

/* Have clang evaluate a constant that a note cannot spell, such as a size
   made from an enum. Declare it in the header with the note. */
# define RWS_CONSTANT(name) static const uint64_t rws_constant_##name __attribute__((used)) = (name);
# define RWS_VALUE(name) rws_constant_##name

/* Of a field that is a pointer: it is to this many of what it points to, or
   is NULL. Set the number first, except in a { pointer, count }
   initializer where the count immediately follows the pointer. */
# define RWS_HAS(n) RWS_BOUNDS_NOTE("has:" RWS_BOUNDS_TEXT(n))

/* Of a field that is a pointer: what it is to ends where 'field' of the same
   struct points. Whoever sets both sets that one last. */
# define RWS_UNTIL(field) RWS_BOUNDS_NOTE("until:" #field)

/* Of a field that is a number: it is never more than this. */
# define RWS_AT_MOST(n) RWS_BOUNDS_NOTE("most:" RWS_BOUNDS_TEXT(n))

/* A relation between unsigned fields of one struct. Set the other fields
   before the one carrying the note. Changing any of them must keep it true. */
# define RWS_WHERE(claim) RWS_BOUNDS_NOTE("where:" RWS_BOUNDS_TEXT(claim))

/* Of a field: whoever makes the struct sets it, and nothing that is given the
   struct changes it after that. */
# define RWS_FIXED RWS_BOUNDS_NOTE("fixed")

/* Of a function: 'p' is to this many of what it points to, or to bytes if it
   does not say, or is NULL. Whoever calls it sees to that. */
# define RWS_TAKES(p, n) RWS_BOUNDS_NOTE("takes:" #p "=" RWS_BOUNDS_TEXT(n))

/* The argument points just past a header of n bytes. Only the code
   that made the allocation can know this. */
# define RWS_TRUSTED_PREFIX(p, n, why) RWS_BOUNDS_NOTE("prefix:" #p "=" RWS_BOUNDS_TEXT(n))

/* Of a function: this is so when it is called. Whoever calls it sees to that.
   A note of a function can name a field of a parameter, and a field further
   on through a struct or a pointer to one: w->regions.capacity,
   m->plan->rows. It says by that that the pointers it goes through are not
   NULL. A field that it names has what the field's own RWS_AT_MOST() and
   RWS_WHERE() say. */
# define RWS_REQUIRES(claim) RWS_BOUNDS_NOTE("requires:" RWS_BOUNDS_TEXT(claim))

/* Of a function that can set a fixed number, directly or through a call.
   Zero means it has not been set yet. */
# define RWS_INITIALIZES(p, field) RWS_REQUIRES(p->field == 0) RWS_BOUNDS_NOTE("initializes:" #p "." #field)

/* The given field has its incoming value on every normal return. The field
   can be one of a struct further on: RWS_PRESERVES(w, plan->rows). A note
   through a pointer says that the pointer is not NULL, and nothing checks
   that: do not write one on a function that tests the pointer for NULL. */
# define RWS_PRESERVES(p, field) RWS_BOUNDS_NOTE("preserves:" #p "." #field)

/* Of a function: nothing changes the struct that 'p', a parameter, is to while
   the function runs. It may not change it itself. */
# define RWS_STEADY(p) RWS_BOUNDS_NOTE("steady:" #p)

/* Of a function: what it returns is to this many, or is NULL. */
# define RWS_RETURNS(n) RWS_BOUNDS_NOTE("returns:" RWS_BOUNDS_TEXT(n))

/* Of a function: nothing that is in the memory it returns is read, as
   with an allocator's, or with scratch space that is set again before it
   is read. Nothing checks this. */
# define RWS_RETURNS_NEW RWS_BOUNDS_NOTE("new")

/* Of a function returning an unsigned count, including a byte length. */
# define RWS_RETURNS_AT_MOST(n) RWS_BOUNDS_NOTE("limit:" RWS_BOUNDS_TEXT(n))

/* The result address is at most n bytes ahead of p. This says
   nothing about how much memory remains at that address. */
# define RWS_ADVANCES_AT_MOST(p, n) RWS_BOUNDS_NOTE("advance:" #p "=" RWS_BOUNDS_TEXT(n))

/* Of a function: what it returns is 'p', the pointer that it was given, and
   so has what that has. */
# define RWS_RETURNS_GIVEN(p) RWS_BOUNDS_NOTE("given:" #p)

/* A trial returns zero when declined. Any result it keeps has at least n. */
# define RWS_RETURNS_ZERO_OR_AT_LEAST(n) RWS_BOUNDS_NOTE("minimum:" RWS_BOUNDS_TEXT(n))

/* Of a function: this is so once it has returned, and for the second only
   if what it returned is neither zero nor NULL. A claim can name 'result',
   which is what it returned. Of one that returns a pointer to a struct, a
   claim can name result->field instead, and then also says that the result
   is not NULL. */
# define RWS_ENSURES(claim) RWS_BOUNDS_NOTE("ensures:" RWS_BOUNDS_TEXT(claim))
# define RWS_ENSURES_IF_TRUE(claim) RWS_BOUNDS_NOTE("iftrue:" RWS_BOUNDS_TEXT(claim))

/* A statement or a field that only the checker has, to keep a number that
   the code does not need. */
# define RWS_GHOST(...) __VA_ARGS__

/* An inline array field, possibly nested. Every unsigned element is below
   this constant. Check assignments wherever the field is used.
   Or a pointer field: every element that was set in the array it holds
   is below this, a constant or made of other fields of the struct. Those
   may only go up while it holds an array, and it is set to new memory or
   to what was filled under RWS_EACH_BELOW with no greater bound. */
# define RWS_ELEMENTS_BELOW(n) RWS_BOUNDS_NOTE("elements:" RWS_BOUNDS_TEXT(n))

/* An inline array of uint32_t IDs below the current uint32_t base
   plus a constant. Older IDs may be below the base itself. */
# define RWS_IDS_BELOW(base, n) RWS_BOUNDS_NOTE("ids:" #base "=" RWS_BOUNDS_TEXT(n))

/* A helper accepts an array with this element bound. A writable parameter
   must preserve the caller's bound. RWS_TAKES gives the length separately. */
# define RWS_TAKES_BELOW(p, n) RWS_BOUNDS_NOTE("below:" #p "=" RWS_BOUNDS_TEXT(n))

/* For a read-only integer parameter with RWS_TAKES(p, length).
   The caller checks one element at a time, starting at zero. When valid
   is true, this element and all earlier ones must be in [base, base+n).
   A helper may read and forward a prefix of the elements checked so far.
   For base zero a bound on all the elements suffices as well. */
# define RWS_CHECKS_RANGE(p, base, n) RWS_BOUNDS_NOTE("checking:" #p "=" #base ":" RWS_BOUNDS_TEXT(n))
# define RWS_TAKES_RANGE(p, base, n) RWS_BOUNDS_NOTE("range:" #p "=" #base ":" RWS_BOUNDS_TEXT(n))
void rws_checked_at(const void* p, size_t i, _Bool valid);
# define RWS_CHECKED_AT(p, i, valid) rws_checked_at(p, i, valid)

/* A local array or a pointer set once. Each element written through it
   is less than this, and so is each that is read. */
void rws_each_below(const void* p, size_t n, size_t width);
# define RWS_EACH_BELOW(p, n) rws_each_below(p, n, sizeof(*(p)))

/* Check a relation on the fields of every entry of a constant table
   and use it at the given index, which must also be in range. */
void rws_table_bound(const void* entry, const char* claim);
# define RWS_TABLE_BOUND(table, i, claim) rws_table_bound(&(table)[i], RWS_BOUNDS_TEXT(claim))

/* A statement: this is so. It is checked, and then used. In a loop, it is
   what to look for as holding each time. */
void rws_bound(_Bool claim);
# define RWS_BOUND(claim) rws_bound(claim)

/* In one of these two: how many bytes there are from where 'p' points on. */
size_t rws_room(const void* p);
# define RWS_ROOM(p) rws_room(p)

/* A statement: this is so, for a reason that the checker cannot see. */
void rws_trusted_bound(_Bool claim, const char* why);
# define RWS_TRUSTED_BOUND(claim, why) rws_trusted_bound(claim, why)

#else

# define RWS_CONSTANT(name)
# define RWS_HAS(n)
# define RWS_UNTIL(field)
# define RWS_AT_MOST(n)
# define RWS_WHERE(claim)
# define RWS_FIXED
# define RWS_INITIALIZES(p, field)
# define RWS_TAKES(p, n)
# define RWS_TRUSTED_PREFIX(p, n, why)
# define RWS_REQUIRES(claim)
# define RWS_PRESERVES(p, field)
# define RWS_STEADY(p)
# define RWS_RETURNS(n)
# define RWS_RETURNS_NEW
# define RWS_RETURNS_AT_MOST(n)
# define RWS_ADVANCES_AT_MOST(p, n)
# define RWS_RETURNS_GIVEN(p)
# define RWS_RETURNS_ZERO_OR_AT_LEAST(n)
# define RWS_ENSURES(claim)
# define RWS_ENSURES_IF_TRUE(claim)
# define RWS_GHOST(...)
# define RWS_ELEMENTS_BELOW(n)
# define RWS_IDS_BELOW(base, n)
# define RWS_TAKES_BELOW(p, n)
# define RWS_CHECKS_RANGE(p, base, n)
# define RWS_TAKES_RANGE(p, base, n)
# define RWS_CHECKED_AT(p, i, valid) ((void) 0)
# define RWS_EACH_BELOW(p, n) ((void) 0)
# define RWS_TABLE_BOUND(table, i, claim) ((void) 0)
# define RWS_BOUND(claim) ((void) 0)
# define RWS_TRUSTED_BOUND(claim, why) ((void) 0)

#endif

#endif
