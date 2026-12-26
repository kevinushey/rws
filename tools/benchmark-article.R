# Render tools/benchmark.Rmd as an article of the website. From the repository
# root, with the rws of this checkout installed, run
#
#   Rscript --vanilla tools/benchmark-article.R [iterations] [workspaces]
#
# This writes vignettes/articles/benchmark.Rmd and the figures next to it, with
# the results in place of the code chunks, so that pkgdown can build the
# article without measuring anything. Commit both. The workflow never runs
# this: a run takes too long, and timings from a shared runner say little.
#
# The default is five iterations, as few as the report recommends for timing
# comparisons. `workspaces` is the parameter of the report, for trying out a
# change to it: commit an article that measures all of them.

# The report saves the global environment, so this has to stay out of it.
local({
  if (length(names(globalenv())))
    stop("Run this script in a fresh session with Rscript --vanilla.", call. = FALSE)

  # knitr would write the dashes of the tables as <U+2014>.
  if (!l10n_info()[["UTF-8"]])
    stop("Run this script in a UTF-8 locale, such as with LANG=en_US.UTF-8.", call. = FALSE)

  args <- commandArgs(trailingOnly = TRUE)
  iterations <- if (length(args) >= 1) suppressWarnings(as.integer(args[[1]])) else 5L
  workspaces <- if (length(args) >= 2) args[[2]] else ""
  if (is.na(iterations) || iterations < 1)
    stop("The number of iterations must be a positive integer.", call. = FALSE)

  sys.source("tools/packages.R", envir = environment())
  install_missing(c("ragg", "rmarkdown"))

  # The report finds its helpers by paths relative to tools/.
  scratch <- tempfile("rws-article-")
  dir.create(scratch)
  knitted <- rmarkdown::render(
    "tools/benchmark.Rmd",
    # Every refresh commits the figures again. As PNG they take three times
    # the space, most of it for the labels of the encoding plot.
    output_format = rmarkdown::html_document(dev = "ragg_webp"),
    output_dir = scratch,
    intermediates_dir = scratch,
    knit_root_dir = normalizePath("tools"),
    params = list(iterations = iterations, workspaces = workspaces),
    envir = globalenv(),
    run_pandoc = FALSE,
    clean = FALSE
  )

  lines <- readLines(knitted, encoding = "UTF-8")
  front <- rmarkdown::yaml_front_matter(knitted)
  body <- lines[-seq_len(which(lines == "---")[[2]])]

  # not benchmark_files, where pkgdown puts the figures of chunks it runs
  figures <- list.files(scratch, "[.]webp$", recursive = TRUE, full.names = TRUE)
  body <- gsub('(<img src=")[^"]*/', "\\1benchmark-figures/", body)
  linked <- regmatches(body, regexpr('(?<=<img src="benchmark-figures/)[^"]+', body, perl = TRUE))
  stopifnot(
    length(figures) > 0,
    setequal(linked, basename(figures)),
    !grepl("^\\s*```+\\s*\\{", body),
    !grepl("`r ", body, fixed = TRUE)
  )

  article <- c(
    "---",
    sprintf('title: "%s"', front$title),
    sprintf('date: "%s"', front$date),
    "---",
    "",
    "<!-- Written by tools/benchmark-article.R from tools/benchmark.Rmd. Edit that instead. -->",
    body
  )

  figure_dir <- "vignettes/articles/benchmark-figures"
  dir.create(figure_dir, recursive = TRUE, showWarnings = FALSE)
  unlink(list.files(figure_dir, full.names = TRUE))
  stopifnot(file.copy(figures, figure_dir))
  writeLines(enc2utf8(article), "vignettes/articles/benchmark.Rmd", useBytes = TRUE)
  message("Wrote vignettes/articles/benchmark.Rmd and ", length(figures), " figures.")
})
