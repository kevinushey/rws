#' Save and load a workspace
#'
#' `rws_save()` writes every binding in an environment to a file, and
#' `rws_load()` reads them back into an environment.
#'
#' Objects that are reachable in more than one way -- a vector bound to two
#' names, a column common to two data frames, a function body used by many
#' closures -- are written once, and are shared again after loading.
#' Apart from that, an object that is read back is what R's own
#' [serialize()] and [unserialize()] would have given: compiled code, the
#' order of attributes and the layout of environments are all kept, with
#' the exceptions below.
#'
#' rws saves promises without forcing them and records the functions of
#' active bindings without calling them. Locked bindings stay locked.
#'
#' When R serializes compiled code or the private state of an ALTREP
#' object, it checks whether each environment it encounters is a
#' namespace before calling the rws serialization hook. This check can
#' call an active binding named `.__NAMESPACE__.` or an active `spec`
#' binding in the environment that `.__NAMESPACE__.` refers to.
#'
#' References to `envir` itself, such as the environments of functions
#' defined in it, are stored symbolically. After `rws_load()` they refer to
#' the environment that was loaded into.
#'
#' @section Class-specific serialization:
#' rws automatically wraps xml2 documents, nodes and node sets, and
#' terra rasters, vectors, extents, raster datasets and collections.
#' See [rws_register_wrapper()] for details and how to supply methods
#' for other classes. Reading a wrapped object can load a package and
#' run its method. Only read files and raw vectors you trust.
#'
#' @section What is not kept:
#' Compiled code is written by R's own serialization. A vector inside it is
#' not shared with the rest of the file, and one that it has in it in many
#' places is written for each of them, as [serialize()] writes it.
#'
#' A list and a copy of it with other attributes share their elements, in R
#' and in a file. Where one of the two is reached from inside the other, as
#' when the list holds an environment that holds the copy, an element that
#' nothing else refers to is written for each of them, and the two lists
#' that are read have equal elements that they do not share. Environments
#' and elements that something else refers to as well stay shared.
#'
#' R's serialization also writes the global environment, and any other
#' that R knows by name, by that name.
#' Where `envir` is such an environment and compiled code has a function of
#' `envir` in it, rather than the name of one, the code would refer to the
#' environment of that name wherever it is loaded. If it is the body of a
#' function or the code of a promise, the expression it was compiled from
#' is written in its place, and R compiles that again when it is used.
#' Compiled code that is a value, such as the result of
#' `compiler::compile()`, stays compiled and keeps referring to the
#' environment of that name.
#'
#' An environment whose hash table has a single chain, or is larger than
#' both a million chains and the file, is given a table of the size R
#' would choose for its bindings.
#'
#' A failed save leaves any existing file at `file` untouched.
#'
#' @section Compression:
#' With `compress = TRUE` the output is compressed with Zstandard. Numeric
#' vectors are first packed into as few bits for each element as their range
#' of values needs, or have their bytes rearranged so that Zstandard finds more
#' to remove, whichever comes out smaller. A long vector is not tried both
#' ways all the way through: where one way has come out smaller, what follows
#' is written that way while it looks to be more of the same, which saves much
#' of the time and now and then costs a little space. How much smaller the
#' output gets depends entirely on the data: logical vectors, factors, small
#' integers, dates and numbers rounded to a few decimal places shrink several
#' times over, and doubles with no pattern to them by a tenth or so. Whatever
#' is done to a vector, it is read back bit for bit. Writing and reading both
#' take longer than without compression, where vectors move between memory
#' and the file untouched.
#'
#' For a long character vector with repeated labels, rws can write a
#' dictionary of labels followed by an integer for each element. Older
#' versions of rws cannot read files that use these dictionaries. Leave
#' compression off when writing files for those versions.
#'
#' With `compress = "compact"` the writer compares shuffled, plain and
#' packable representations by size including headers on each numeric block.
#' This can be slower and uses the same file format and Zstandard level.
#'
#' There is no level of compression to choose. After what is done to numeric
#' vectors, a higher level of Zstandard was found to take several times as
#' long and to leave them no smaller. Only text and code got smaller, by a
#' tenth to a fifth at a level that took up to four times as long to write.
#'
#' Compressed input is recognized when it is read, so `rws_load()`,
#' `rws_read()` and `rws_unserialize()` take no such argument.
#'
#' @param file The path of the file to write or read.
#' @param envir The environment to save, or to load into.
#' @param compress Use `TRUE` for fast compression, `"compact"` to
#'   spend more time comparing encodings, or `FALSE` for no compression.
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
rws_save <- function(file, envir = globalenv(), compress = FALSE) {
  invisible(.Call(r_rws_save, envir, rws_path(file), compress))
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
#' @inheritParams rws_save
#' @inheritSection rws_save Class-specific serialization
#' @inheritSection rws_save Compression
#'
#' @return `rws_write()` returns `NULL`, invisibly. `rws_serialize()` returns a
#'   raw vector. `rws_read()` and `rws_unserialize()` return the object.
#'
#' @examples
#' x <- list(a = 1:10, b = letters)
#' identical(rws_unserialize(rws_serialize(x)), x)
#'
#' @export
rws_write <- function(x, file, compress = FALSE) {
  invisible(.Call(r_rws_write, x, rws_path(file), compress))
}

#' @rdname rws_write
#' @export
rws_read <- function(file) {
  .Call(r_rws_read, rws_path(file))
}

#' @rdname rws_write
#' @export
rws_serialize <- function(x, compress = FALSE) {
  .Call(r_rws_serialize, x, compress)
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
