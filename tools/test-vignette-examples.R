# Checks that the C examples in vignettes/embedding.Rmd compile against
# inst/include/rws.h, so that a change to the header cannot leave one of
# them behind. Run from the repository root:
#
#   Rscript tools/test-vignette-examples.R
#
# Nothing is linked or run: the compiler only checks each example. The
# CMake and Rust examples are not checked.

# The lines of each ```c block, without its fences.
c_examples <- function(path) {
  lines <- readLines(path)
  fences <- grep("^```", lines)
  stopifnot(length(fences) %% 2L == 0L)

  opening <- fences[c(TRUE, FALSE)]
  closing <- fences[c(FALSE, TRUE)]
  keep <- lines[opening] == "```c"

  examples <- Map(function(from, to) lines[seq_len(to - from - 1L) + from], opening[keep], closing[keep])
  names(examples) <- sprintf("%s:%d", path, opening[keep] + 1L)
  examples
}

# An example with an #include is a whole file. Any other is an excerpt:
# its function definitions stay at file scope, and its statements become
# the body of a function that has the `target` environment they refer to.
# A definition is told by the vignette's style, which gives it a brace on
# a line of its own, and ends it with one.
translation_unit <- function(example) {
  if (any(grepl("^#include", example)))
    return(example)

  opens <- which(example == "{") - 1L
  closes <- which(example == "}")
  stopifnot(length(opens) == length(closes), opens < closes)
  defined <- unlist(Map(seq, opens, closes))

  statements <- setdiff(which(nzchar(example)), defined)
  c(
    "#include <rws.h>",
    example[defined],
    "void example(SEXP target)",
    "{",
    example[statements],
    "}"
  )
}

# What the compiler said, if it rejected the example. A function that is
# called with too many or too few arguments is an error to every compiler;
# one that is not declared is only a warning to older ones.
compile <- function(example) {
  source <- tempfile(fileext = ".c")
  on.exit(unlink(source))
  writeLines(translation_unit(example), source)

  # as the vignette says such a program is built
  r_headers <- if (!any(grepl("RWS_NO_R_HEADERS", example)))
    paste0("-I", shQuote(R.home("include")))

  r <- file.path(R.home("bin"), "R")
  compiler <- system2(r, c("CMD", "config", "CC"), stdout = TRUE)
  command <- paste(
    compiler,
    "-fsyntax-only",
    "-Werror=implicit-function-declaration",
    "-Iinst/include",
    r_headers,
    shQuote(source)
  )
  # CC can include flags. On Windows system() passes redirection to the
  # compiler as an argument, so run the command through the shell there.
  output <- suppressWarnings(if (.Platform$OS.type == "windows") {
    system2("cmd.exe", c("/d", "/s", "/c", paste0('"', command, '"')), stdout = TRUE, stderr = TRUE)
  } else {
    system(paste(command, "2>&1"), intern = TRUE)
  })

  if (is.null(attr(output, "status")))
    character()
  else
    c(command, output)
}

path <- "vignettes/embedding.Rmd"
examples <- c_examples(path)
stopifnot(length(examples) > 0L)

failures <- lapply(examples, compile)
failed <- lengths(failures) > 0L

# R cuts an error message short at 1000 bytes.
if (any(failed)) {
  for (name in names(examples)[failed])
    message(name, "\n", paste(failures[[name]], collapse = "\n"), "\n")
  stop("the examples above do not compile against inst/include/rws.h")
}

cat(sprintf("%d C examples in %s compile against inst/include/rws.h\n", length(examples), path))
