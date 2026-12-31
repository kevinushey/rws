#ifndef RWS_BORROWS_H
#define RWS_BORROWS_H

/*
 * What tools/borrows.py is told about the pointers of the library. It
 * checks that none is used once what it points into was freed or moved,
 * and that a writer runs no R code while it still has pointers into R's
 * vectors. See tools/borrows.md.
 *
 * All of these are empty in a build. Only the checker defines
 * RWS_CHECK_BORROWS, and it only works with clang.
 */
#ifdef RWS_CHECK_BORROWS

# define RWS_BORROW_NOTE(text) __attribute__((annotate("rws-borrows:" text)))

/* Of a field: it holds memory of its own, which something frees or grows.
   No other field may be passed to free() or realloc(). */
# define RWS_OWNED RWS_BORROW_NOTE("owned")

/* Of a field: it points into the memory that 'field' of the same struct
   owns, and is of no use once that has moved. One that can point into the
   memory of several says so for each. */
# define RWS_POINTS_INTO(field) RWS_BORROW_NOTE("into:" #field)

/* Of a field: it points into the memory that its struct is itself in, as
   where one allocation has a struct and then the arrays of it. */
# define RWS_POINTS_INSIDE RWS_BORROW_NOTE("inside")

/* Of a field: an address that is kept to be compared with others. Nothing
   follows it, so what it is of may be gone. */
# define RWS_ADDRESS_ONLY RWS_BORROW_NOTE("address")

/* Of a function: what it returns is the caller's from then on, whatever
   else has it as well. */
# define RWS_GIVES RWS_BORROW_NOTE("gives")

/* Of a function: it can put something else where pointers into 'place'
   point, though it frees nothing. 'place' starts at a parameter, as in
   r->buffer. What is freed or grown needs no such note. */
# define RWS_MOVES(place) RWS_BORROW_NOTE("moves:" #place)

/* Of a function: the memory of the two places changes hands, and pointers
   into it stay good. */
# define RWS_SWAPS(a, b) RWS_BORROW_NOTE("swaps:" #a "," #b)

/* Of a function: it leaves 'holder', a parameter, with an address that is
   R's to change or to use again: in a vector, or of an object. */
# define RWS_LENDS_TO(holder) RWS_BORROW_NOTE("lends:" #holder)

/* Of a function: once it returns, R code can do no harm to anything that
   was lent to 'holder' before. */
# define RWS_SETTLES(holder) RWS_BORROW_NOTE("settles:" #holder)

/* Ahead of a statement, for what the checker cannot see: it is safe for the
   reason given. One that nothing needs is an error. */
void rws_trusted(const char* why);
# define RWS_TRUSTED(why) rws_trusted(why)

#else

# define RWS_OWNED
# define RWS_POINTS_INTO(field)
# define RWS_POINTS_INSIDE
# define RWS_ADDRESS_ONLY
# define RWS_GIVES
# define RWS_MOVES(place)
# define RWS_SWAPS(a, b)
# define RWS_LENDS_TO(holder)
# define RWS_SETTLES(holder)
# define RWS_TRUSTED(why) ((void) 0)

#endif

#endif /* RWS_BORROWS_H */
