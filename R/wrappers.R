# Programs embedding rws 0.3.0 or earlier look up these three names in
# the R package. Give them a view of the same wrappers the C library
# finds today, without keeping a second copy of the declarations.
wrapper_registry <- new.env(parent = emptyenv())

wrapper_registry$extend <- function(previous) {
  current <- wrapper_registry$methods
  added <- !names(current) %in% names(previous)
  if (any(added))
    c(previous, current[added])
  else
    previous
}

.onLoad <- function(libname, pkgname) {
  # not when the package is installed, which would save the value
  makeActiveBinding("methods", function() .Call(r_rws_wrappers), wrapper_registry)
}

find_unwrap <- function(class, package) {
  .Call(r_rws_find_unwrap, class, package)
}

#' Serialization wrappers for R objects
#'
#' A wrapper is a pair of functions. `wrap` converts an object to data
#' that rws can save. `unwrap` rebuilds the object from the saved data.
#' For example, a wrapper can save the data behind an external pointer
#' and create a new pointer in the session that reads the file.
#'
#' Packages declare wrappers in a private list named `.rws`. Users can
#' supply wrappers for a session with `options(rws = ...)`. Both lists
#' have a `wrappers` entry named by class. Each class has two functions
#' named `wrap` and `unwrap`. Other entries in the outer list are reserved
#' for future use.
#'
#' @section Declaring wrappers in a package:
#' Define `.rws` in an R source file in your package. For example, if a
#' `squared` object caches the squares of its values, save just the values
#' and recompute the squares on read.
#'
#' ```r
#' squared <- function(x) {
#'   structure(list(x = x, square = x^2), class = "squared")
#' }
#'
#' .rws <- list(
#'   wrappers = list(
#'     squared = list(wrap = function(obj) obj$x, unwrap = squared)
#'   )
#' )
#' ```
#'
#' Use a plain list. There is no need to export it, call a function in
#' `.onLoad()` or add rws to `DESCRIPTION`. Programs that embed the rws
#' C library can use both kinds of wrappers without the rws R package.
#'
#' Declare wrappers only for classes your package defines. If two loaded
#' packages declare the same class, rws may use either declaration.
#'
#' @section Setting a wrapper for your session:
#' Use the same list as the value of the `rws` option. For example,
#' with the constructor above you can set a wrapper at the console.
#'
#' ```r
#' old <- options(rws = list(
#'   wrappers = list(
#'     squared = list(wrap = function(obj) obj$x, unwrap = squared)
#'   )
#' ))
#' ```
#'
#' This replaces the whole option. Call `options(old)` to restore it.
#' The example below shows how to add a wrapper while preserving other
#' settings. To remove just that wrapper, set
#' `config$wrappers$squared <- NULL` and call `options(rws = config)` again.
#'
#' To read an object saved with a session wrapper in another R session,
#' set the option there first. A wrapper has no effect on objects saved
#' without one.
#'
#' @section What rws expects of a wrapper:
#' * Define `wrap` and `unwrap` as functions of one argument. Treat their
#'   inputs as read-only, including shared environments and external
#'   pointers. You can create and modify new objects in either function.
#' * Leave the environment being saved or loaded into unchanged. Never
#'   modify an object being saved, even through another reference.
#'   For example, updating a `data.table` by reference can change a
#'   column that rws has already written.
#' * Return serializable data from `wrap`, such as a vector, a list or
#'   `NULL`. The result can contain other wrapped objects. It must neither
#'   refer back to the original object nor select the same wrapper itself.
#' * Have `unwrap` rebuild the complete object from the value returned by
#'   `wrap`. Make sure `unwrap(wrap(x))` gives an object equivalent to
#'   `x`, including its class and attributes, even in a fresh R session.
#'
#' @section How rws chooses a wrapper:
#' When writing, rws checks the names in the object's explicit `class`
#' attribute in order. It uses the first class with a wrapper. For each
#' class it checks the `rws` option, then the declarations in loaded
#' namespaces, then the built-in wrappers. For example, with
#' `class(x) <- c("child", "parent")`, a package wrapper for `"child"`
#' takes precedence over a session wrapper for `"parent"`.
#'
#' When reading, rws uses only the source recorded in the file. For a
#' package wrapper, it loads that namespace if needed and looks in
#' `.rws$wrappers`. For a session wrapper, it looks in the `rws` option.
#' Objects saved with a built-in wrapper always use that wrapper on read.
#'
#' rws checks list elements, attributes and workspace bindings. Multiple
#' references to one object share one call to each method. If a save
#' restarts without compression after running out of memory, `wrap` runs
#' again. Objects written entirely by R's own serializer, such as
#' constants inside bytecode, bypass wrappers.
#'
#' Single-object operations stop with an error if a method fails or is
#' missing. See [rws_save()] for how workspace saves and loads handle
#' these failures.
#'
#' @section Built-in wrappers:
#' Once the terra namespace is loaded, rws uses terra's `wrap()` and
#' `unwrap()` methods for `SpatRaster`, `SpatVector`, `SpatExtent`,
#' `SpatRasterDataset` and `SpatRasterCollection`. If your version of
#' terra lacks a method for one of these classes, rws treats this as
#' a wrapper failure.
#'
#' A packed raster can still depend on its source files. Depending on
#' the version of terra, packing a `SpatRaster` can drop the units of all
#' layers if any layer has no unit. It can also omit custom R attributes.
#' Save any that you need alongside the raster, for example in a list
#' with `terra::units(x)` and `attr(x, "provenance")`.
#'
#' @name rws_wrappers
#' @seealso [rws_write()], [rws_save()]
#' @examples
#' squared <- function(x) structure(list(x = x, square = x^2), class = "squared")
#' config <- getOption("rws", list())
#' config$wrappers$squared <- list(wrap = function(obj) obj$x, unwrap = squared)
#' old <- options(rws = config)
#'
#' x <- squared(1:10)
#' identical(rws_unserialize(rws_serialize(x)), x)
#' options(old)
NULL
