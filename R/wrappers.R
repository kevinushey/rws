# The registrations of rws_register_wrapper(). The C library finds them
# here, whichever copy of it is saving: this package's, or that of a
# program that embeds R. See src/rws-wrappers.c for where else it looks.
wrapper_registry <- new.env(parent = emptyenv())
wrapper_registry$registered <- list()

# Indexing by name with [[ can translate distinct classes to the same
# native spelling, e.g. "\u00e9" and "<U+00E9>" in the C locale.
wrapper_index <- function(class) {
  match(class, names(wrapper_registry$registered))
}

# Programs that embed rws 0.3.0 or earlier find every wrapper through
# 'methods' and extend() here, and find_unwrap() below. Theirs are the
# wrappers that this version finds, with those that packages declare.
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

#' Register or declare a serialization wrapper for a class
#'
#' A wrapper is a pair of functions. `wrap` converts an object to data
#' that rws can save. `unwrap` rebuilds the object from the saved data.
#' For example, a wrapper can save the data behind an external pointer
#' and create a new pointer in the session that reads the file.
#'
#' Use `rws_register_wrapper()` to add or override a wrapper in your
#' session. If you maintain the package that defines the class, you can
#' declare the wrapper in your package without depending on rws.
#'
#' @param class A single non-empty class name.
#' @param wrap A function of one argument, the object to write. It returns
#'   the representation to save, which can be any serializable R value,
#'   including `NULL`.
#' @param unwrap A function of one argument, the representation read back.
#'   It returns the complete object, including its class and attributes.
#'
#' @details
#' Only one wrapper can be registered per class. To replace a registration,
#' call `rws_unregister_wrapper()` first. Removing a registration makes any
#' package declaration or built-in wrapper for that class available again.
#' If the class has no registration, `rws_unregister_wrapper()` does nothing.
#'
#' If you register a wrapper outside a package, register it again before
#' reading the data in another session. Registering a wrapper has no effect
#' on objects saved without one.
#'
#' @section Declaring wrappers in a package:
#' Define `.rws_wrappers` in an R source file in your package. Use a
#' plain named list with one entry per class. Each entry is a list of
#' two functions named `wrap` and `unwrap`. For example, if a `squared`
#' object caches the squares of its values, save just the values and
#' recompute the squares on read.
#'
#' ```r
#' squared <- function(x) {
#'   structure(list(x = x, square = x^2), class = "squared")
#' }
#'
#' .rws_wrappers <- list(
#'   squared = list(wrap = function(obj) obj$x, unwrap = squared)
#' )
#' ```
#'
#' You don't need to export the list, call `rws_register_wrapper()` or
#' add rws to `DESCRIPTION`. Programs that embed the rws C library can
#' use the declaration even if the rws R package isn't installed.
#'
#' Declare wrappers only for classes your package defines. If two loaded
#' packages declare the same class, rws may use either declaration.
#'
#' @section What rws expects of a wrapper:
#' * Define `wrap` and `unwrap` as functions of one argument. Treat their
#'   inputs as read-only, including shared environments and external
#'   pointers. You can create and modify new objects in either function.
#' * Leave the environment being saved or loaded into unchanged. Never
#'   modify an object being saved, even through another reference.
#'   For example, updating a `data.table` by reference can change a
#'   column that rws has already written.
#' * Return serializable data from `wrap`, such as a vector or a list.
#'   The result can contain other wrapped objects. It must neither refer
#'   back to the original object nor select the same wrapper itself.
#' * Make sure `unwrap(wrap(x))` gives an object equivalent to `x`, even
#'   when `unwrap` runs in a fresh R session.
#' * If your package both declares and registers a wrapper for a class,
#'   use the same pair of functions in both places. The file records the
#'   class and package names, so the reader cannot tell which pair wrote it.
#'
#' @section How rws chooses a wrapper:
#' When writing, rws checks the names in the object's explicit `class`
#' attribute in order. It uses the first class with a wrapper. For each
#' class, rws looks first for a registration, then for a declaration in
#' a loaded namespace, then for a built-in wrapper. For example, with
#' `class(x) <- c("child", "parent")`, a declaration for `"child"` takes
#' precedence over a registration for `"parent"`.
#'
#' When reading an object saved with a package's wrapper, rws loads
#' that namespace if needed and looks for the package's registration,
#' then its declaration. A registration from another package or the
#' global environment cannot override it. Objects saved with a built-in
#' wrapper always use that wrapper on read.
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
#' @return Both functions return `NULL` invisibly.
#' @seealso [rws_write()], [rws_save()]
#' @examples
#' # Save the value and rebuild a derived field on read.
#' squared <- function(x) structure(list(x = x, square = x^2), class = "squared")
#' rws_register_wrapper("squared", wrap = function(obj) obj$x, unwrap = squared)
#' x <- squared(1:10)
#' identical(rws_unserialize(rws_serialize(x)), x)
#' rws_unregister_wrapper("squared")
#' @export
rws_register_wrapper <- function(class, wrap, unwrap) {
  class <- check_wrapper_class(class)
  if (!is.function(wrap) || !is.function(unwrap))
    stop("'wrap' and 'unwrap' must be functions")

  if (!is.na(wrapper_index(class)))
    stop("a wrapper is already registered for class '", class, "'")

  owner <- topenv(parent.frame())
  package <- if (isNamespace(owner)) unname(getNamespaceName(owner)) else ""

  if (identical(package, "rws") && .Call(r_rws_provides_wrapper, class))
    stop("the rws registration for class '", class, "' is reserved for its default wrapper")

  entry <- list(list(package = package, wrap = wrap, unwrap = unwrap))
  names(entry) <- class
  wrapper_registry$registered <- c(wrapper_registry$registered, entry)
  invisible(NULL)
}

#' @rdname rws_register_wrapper
#' @export
rws_unregister_wrapper <- function(class) {
  class <- check_wrapper_class(class)
  index <- wrapper_index(class)
  if (!is.na(index))
    wrapper_registry$registered[[index]] <- NULL
  invisible(NULL)
}

check_wrapper_class <- function(class) {
  if (!is.character(class) || length(class) != 1L || is.na(class) || !nzchar(class))
    stop("'class' must be a single non-empty string")

  # Keep match() and names<- from calling methods on a classed string.
  .subset2(class, 1L)
}

# For programs that embed rws 0.3.0 or earlier: see 'methods' above.
find_unwrap <- function(class, package) {
  .Call(r_rws_find_unwrap, class, package)
}
