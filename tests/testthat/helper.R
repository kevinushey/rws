roundtrip <- function(x) {
  rws_unserialize(rws_serialize(x))
}

expect_roundtrip <- function(x) {
  expect_identical(roundtrip(x), x)
}

same_object <- function(x, y) {
  .Call(rws:::r_rws_same_object, x, y)
}

is_altrep <- function(x) {
  .Call(rws:::r_rws_is_altrep, x)
}

altrep_data1 <- function(x) {
  .Call(rws:::r_rws_altrep_data1, x)
}

# A function whose environment is the global environment rather than the
# environment of the test defining it, which would otherwise be serialized.
global_fn <- function(fn) {
  environment(fn) <- globalenv()
  fn
}

# A pairlist cell built directly, for shapes R code cannot otherwise produce.
cons <- function(car, cdr, call = FALSE) {
  .Call(rws:::r_rws_cons, car, cdr, call)
}

# A closure whose environment holds 'value' as a forced promise.
capture <- function(value) {
  force(value)
  function() value
}
environment(capture) <- globalenv()

# A function without source references. Those hold the text of the whole
# file a function was defined in, which makes its serialization large.
sourceless_fn <- function() {
  as.function(alist(x = , x + 1), envir = globalenv())
}
