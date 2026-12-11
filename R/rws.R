#' Save and load a workspace
#'
#' `rws_save()` writes every binding in an environment to a file, and
#' `rws_load()` reads them back into an environment.
#'
#' Objects that are reachable in more than one way -- a vector bound to two
#' names, a column common to two data frames, a function body used by many
#' closures -- are written once, and are shared again after loading.
#'
#' Unlike [save()], promises are not forced and active bindings are not
#' evaluated: both are saved as they are, as are locked bindings.
#'
#' References to `envir` itself, such as the environments of functions
#' defined in it, are stored symbolically. After `rws_load()` they refer to
#' the environment that was loaded into.
#'
#' A failed save leaves any existing file at `file` untouched.
#'
#' @param file The path of the file to write or read.
#' @param envir The environment to save, or to load into.
#'
#' @return `rws_save()` returns `NULL`, invisibly. `rws_load()` returns the
#'   names of the bindings it created, invisibly.
#'
#' @examples
#' workspace <- new.env()
#' workspace$x <- runif(10)
#' workspace$y <- workspace$x
#'
#' file <- tempfile(fileext = ".rws")
#' rws_save(file, workspace)
#'
#' loaded <- new.env()
#' rws_load(file, loaded)
#' identical(loaded$x, workspace$x)
#'
#' @export
rws_save <- function(file, envir = globalenv()) {
  invisible(.Call(r_rws_save, envir, rws_path(file)))
}

#' @rdname rws_save
#' @export
rws_load <- function(file, envir = globalenv()) {
  invisible(.Call(r_rws_load, rws_path(file), envir))
}

#' Write and read a single object
#'
#' `rws_write()` and `rws_read()` store one object in a file, and
#' `rws_serialize()` and `rws_unserialize()` convert between an object and a
#' raw vector. Sharing within the object is preserved, as it is for
#' [rws_save()].
#'
#' @param x An R object.
#' @param file The path of the file to write or read.
#' @param bytes A raw vector produced by `rws_serialize()`.
#'
#' @return `rws_write()` returns `NULL`, invisibly. `rws_serialize()` returns a
#'   raw vector. `rws_read()` and `rws_unserialize()` return the object.
#'
#' @examples
#' x <- list(a = 1:10, b = letters)
#' identical(rws_unserialize(rws_serialize(x)), x)
#'
#' @export
rws_write <- function(x, file) {
  invisible(.Call(r_rws_write, x, rws_path(file)))
}

#' @rdname rws_write
#' @export
rws_read <- function(file) {
  .Call(r_rws_read, rws_path(file))
}

#' @rdname rws_write
#' @export
rws_serialize <- function(x) {
  .Call(r_rws_serialize, x)
}

#' @rdname rws_write
#' @export
rws_unserialize <- function(bytes) {
  .Call(r_rws_unserialize, bytes)
}

rws_path <- function(file) {
  if (!is.character(file) || length(file) != 1L || is.na(file))
    stop("'file' must be a single string")

  path.expand(file)
}

#' @useDynLib rws, .registration = TRUE
NULL
