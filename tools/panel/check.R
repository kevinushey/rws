# Compare restored data and model components to an RWS input directly.
# Nothing about the analysis that created either file is required here.
# Rscript --vanilla tools/panel/check.R original.rws restored.rws
local({
  args <- commandArgs(TRUE)
  stopifnot(length(args) == 2L)
  old <- new.env()
  new <- new.env()
  names <- rws::rws_load(args[1L], envir = old)
  restored <- rws::rws_load(args[2L], envir = new)
  stopifnot(setequal(names, restored))
  same <- function(a, b) {
    identical(a, b, num.eq = FALSE, single.NA = FALSE, attrib.as.set = FALSE)
  }
  for (k in names) {
    a <- old[[k]]
    b <- new[[k]]
    stopifnot(identical(class(a), class(b)))
    if (inherits(a, "ggplot")) {
      stopifnot(
        same(a$data, b$data),
        identical(a$plot_env, old) == identical(b$plot_env, new),
        same(ggplot2::ggplot_build(a)$data, ggplot2::ggplot_build(b)$data)
      )
      for (j in names)
        stopifnot(rlang::is_reference(a$data, old[[j]]) == rlang::is_reference(b$data, new[[j]]))
    } else if (identical(class(a), "lm")) {
      stopifnot(
        identical(names(a), names(b)),
        identical(environment(formula(a)), old) == identical(environment(formula(b)), new)
      )
      for (item in setdiff(names(a), c("model", "terms")))
        stopifnot(same(a[[item]], b[[item]]))
      for (item in names(a$model))
        stopifnot(same(a$model[[item]], b$model[[item]]))
    } else {
      stopifnot(same(a, b))
    }
  }
  message("Checked ", length(names), " bindings.")
})
