# Install the packages a tool needs with renv::install(), which takes them
# from renv's cache when it has them. There is no renv project: they go
# into the first library of .libPaths(), as install.packages() would put
# them.

# renv::install() finds a package on CRAN by its name. One from elsewhere
# needs a specification, named here by its package.
package_specs <- c(
  airway = "bioc::airway",
  ALL = "bioc::ALL",
  Biobase = "bioc::Biobase",
  DESeq2 = "bioc::DESeq2",
  limma = "bioc::limma",
  SummarizedExperiment = "bioc::SummarizedExperiment"
)

missing_packages <- function(packages) {
  packages[!vapply(packages, requireNamespace, TRUE, quietly = TRUE)]
}

install_specs <- function(packages) {
  ifelse(packages %in% names(package_specs), package_specs[packages], packages)
}

install_missing <- function(packages) {
  missing <- missing_packages(packages)
  if (length(missing) == 0)
    return(invisible())

  # A mirror of its own, as R started with --vanilla has none; renv falls
  # back to one by itself.
  if (!requireNamespace("renv", quietly = TRUE))
    install.packages("renv", repos = "https://cloud.r-project.org")
  renv::install(install_specs(missing))
  invisible()
}
