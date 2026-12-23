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
#' supply the same list for one session with `options(rws = ...)`.
#' Its `wrappers` entry is a list of `wrap` and `unwrap` pairs named by
#' class. Other entries in the outer list are reserved for future use.
#'
#' @section Declaring wrappers in a package:
#' Suppose your package represents a scanned page as a logical matrix
#' of class `image_mask`. Each pixel is `TRUE` for ink or `FALSE` for paper.
#' Blank areas give long runs of `FALSE` pixels. Use [base::rle()] to
#' record the value and length of each run. Save the dimensions alongside
#' the runs so `unwrap` can reshape the result of [base::inverse.rle()].
#'
#' Define the methods and private `.rws` list in an R source file in
#' your package.
#'
#' ```r
#' mask_wrapper <- list(
#'   wrap = function(object) {
#'     list(
#'       dimensions = dim(object),
#'       pixels = rle(as.vector(object))
#'     )
#'   },
#'   unwrap = function(object) {
#'     structure(
#'       inverse.rle(object$pixels),
#'       dim = object$dimensions,
#'       class = "image_mask"
#'     )
#'   }
#' )
#'
#' .rws <- list(
#'   wrappers = list(image_mask = mask_wrapper)
#' )
#' ```
#'
#' This example assumes that the mask's only attributes are its dimensions
#' and class. If your masks also carry a resolution or other metadata,
#' save those fields in `wrap` and restore them in `unwrap`.
#'
#' There is no need to export `.rws` or add rws to `DESCRIPTION`. The
#' rws C library finds these declarations even when the rws R package
#' is not installed.
#'
#' Declare wrappers only for classes your package defines. If two loaded
#' packages declare the same class, rws may use either declaration.
#'
#' @section Setting a wrapper for your session:
#' To try the wrapper at the console, define `mask_wrapper` as above and
#' set the `rws` option.
#'
#' ```r
#' old <- options(rws = list(
#'   wrappers = list(image_mask = mask_wrapper)
#' ))
#' ```
#'
#' This replaces the whole option. Call `options(old)` to restore it.
#' The example at the end of this page adds a wrapper while keeping
#' the other settings. To remove just that wrapper later, use
#'
#' ```r
#' config <- getOption("rws", list())
#' config$wrappers$image_mask <- NULL
#' options(rws = config)
#' ```
#'
#' If you save an object with a session wrapper, set the option again
#' to restore the object in another session.
#'
#' @section Skipping wrappers for one call:
#' Use `wrap = FALSE` with [rws_save()], [rws_write()] or [rws_serialize()]
#' to skip session, package and built-in wrappers. This can lose data
#' behind external pointers.
#'
#' Use `unwrap = FALSE` with [rws_load()], [rws_read()] or [rws_unserialize()]
#' to inspect the packed values without looking up methods or loading
#' packages to find them. You can then call a method yourself or read
#' the original data again with unwrapping enabled. If R needs the
#' original object, for example as a function's enclosing environment,
#' the read fails. See [rws_save()] for details.
#'
#' @section Migrating existing wrappers:
#' If your package called `rws_register_wrapper()` in `.onLoad()`, move
#' the pair of functions into `.rws$wrappers` under the same class name.
#' Remove that call, the corresponding `rws_unregister_wrapper()` call in
#' `.onUnload()` and any imports of those functions. For wrappers you
#' registered at the console, use the `rws` option.
#'
#' Existing files record which package supplied a wrapper, so keep
#' package wrappers in the same package. In both cases, make sure
#' `unwrap` still understands the saved data.
#'
#' @section What rws expects of a wrapper:
#' * Define `wrap` and `unwrap` as functions of one argument. Treat their
#'   inputs as read-only, including shared environments and external
#'   pointers. You can create and modify new objects in either function.
#' * Leave the environment being saved or loaded into unchanged. Never
#'   modify an object being saved, even through another reference.
#'   For example, updating a `data.table` by reference can change a
#'   column that rws has already written.
#' * Return serializable data from `wrap`. The result can contain other
#'   wrapped objects, but must never refer back to the original object or
#'   select the same wrapper again. Returning the original object is an
#'   error. Returning `NULL` saves `NULL` and causes rws to call
#'   `unwrap(NULL)` on read.
#' * Have `unwrap` rebuild the complete object from the value returned by
#'   `wrap`. Make sure `unwrap(wrap(x))` gives an object equivalent to
#'   `x`, including its class and attributes, even in a fresh R session.
#' * During a workspace load, a nested object can still be packed if
#'   its own `unwrap` failed. If your method needs the original object,
#'   check its class and signal an error if you can't rebuild it.
#'
#' @section How rws chooses a wrapper:
#' When writing, rws checks the names in the object's explicit `class`
#' attribute in order. It uses the first class with a wrapper. For each
#' class it checks the `rws` option, then the declarations in loaded
#' namespaces, then the built-in wrappers. For example, with
#' `class(x) <- c("child", "parent")`, a package wrapper for `"child"`
#' takes precedence over a session wrapper for `"parent"`.
#'
#' The file records the class and the source of the wrapper. When reading,
#' rws looks up `unwrap` only at that source. For a package wrapper, it
#' loads the namespace if needed and looks in `.rws$wrappers`. For a
#' session wrapper, it looks in the `rws` option. A session override
#' cannot change how rws reads an object saved with a package or built-in
#' wrapper. Objects saved without a wrapper are read without one.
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
#' mask_wrapper <- list(
#'   wrap = function(object) {
#'     list(
#'       dimensions = dim(object),
#'       pixels = rle(as.vector(object))
#'     )
#'   },
#'   unwrap = function(object) {
#'     structure(
#'       inverse.rle(object$pixels),
#'       dim = object$dimensions,
#'       class = "image_mask"
#'     )
#'   }
#' )
#'
#' # A vertical stroke 20 pixels wide on an otherwise blank page.
#' pixels <- matrix(FALSE, nrow = 1000, ncol = 800)
#' pixels[201:800, 391:410] <- TRUE
#' mask <- structure(pixels, class = "image_mask")
#' packed <- mask_wrapper$wrap(mask)
#' length(packed$pixels$lengths)  # 41 runs for 800,000 pixels
#'
#' config <- getOption("rws", list())
#' config$wrappers$image_mask <- mask_wrapper
#' old <- options(rws = config)
#' bytes <- rws_serialize(mask)
#' identical(rws_unserialize(bytes, unwrap = FALSE), packed)
#' identical(rws_unserialize(bytes), mask)
#' options(old)
NULL
