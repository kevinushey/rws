.rws <- list(
  wrappers = list(
    rws_declared = list(
      wrap = function(x) x$value,
      unwrap = function(value) structure(list(value = value, doubled = 2 * value), class = "rws_declared")
    )
  )
)
