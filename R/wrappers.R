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

#' Register a pair of serialization methods for a class
#'
#' Supply methods that save just what is needed to reconstruct an object.
#' For instance, a package that keeps data behind an external pointer can
#' write the data and create a new pointer on read. A package can declare
#' its methods without depending on rws: see Declaring wrappers in a
#' package. Register them to add methods for a class in your session, or to
#' replace those that a package declares.
#'
#' @param class A single non-empty class name. The first registered name
#'   in the object's explicit `class` attribute wins.
#' @param wrap A function of one argument, the object to write. It returns
#'   the representation to save, which can be any serializable R value,
#'   including `NULL`.
#' @param unwrap A function of one argument, the representation read back.
#'   It returns the complete object, including its class and attributes.
#'
#' @details
#' rws checks each object it writes, including list elements, attributes
#' and workspace bindings. Multiple references to one object share one
#' call to each method. A save that runs out of memory for compression
#' starts again without it, and then calls `wrap` again. Only one
#' explicit pair can be registered per class. Unregister the old pair
#' before replacing it.
#'
#' rws writes the result of `wrap` as an ordinary item. It can contain
#' other objects with wrappers, but it must not lead back to the original
#' object or itself select the same wrapper. Objects written entirely by
#' R's own serializer, such as constants inside bytecode, bypass these
#' methods.
#'
#' Treat each method's input as read-only. A `wrap` method must leave
#' all objects being saved unchanged, even those it can reach through
#' another reference. For example, updating a `data.table` by reference
#' can change a column that rws has already processed.
#'
#' Methods must not change shared environments or external pointers in
#' place, including the environment being saved or loaded into. Other
#' objects that refer to them may still be loading. A method can build
#' and modify a new object of its own.
#'
#' rws saves the class name and the name of the package that registered
#' the methods. On read, rws loads that namespace if necessary and looks
#' up the matching registration. Methods registered outside a package
#' need to be registered again before reading in another session.
#' Missing methods are an error, except in [rws_load()], which warns and
#' loads the representation. Registering a wrapper has no effect on
#' objects written without one.
#'
#' @section Declaring wrappers in a package:
#' A package can define a list named `.rws_wrappers` in its namespace, with
#' an element for each class that is a list of the functions `wrap` and
#' `unwrap`. These take the same arguments as the ones registered here.
#'
#' ```r
#' .rws_wrappers <- list(
#'   squared = list(
#'     wrap = function(obj) obj$x,
#'     unwrap = function(x) squared(x)
#'   )
#' )
#' ```
#'
#' There is nothing to export or to call, and the package does not need rws
#' in its `DESCRIPTION`. rws looks for the list in each loaded namespace
#' when it writes, and in the package that the file names when it reads.
#' This also works in programs that use rws as a C library, such as
#' RStudio, whether or not the rws package is installed.
#'
#' Declare wrappers only for classes that your package defines. If two
#' loaded packages declare the same class, either can be used.
#'
#' @section What rws expects of a wrapper:
#' rws supports wrappers that keep to the following. It does not try to
#' make something of one that does not: where it can tell, it stops with an
#' error or writes the object without the wrapper.
#'
#' * `.rws_wrappers` is an ordinary variable that holds a list, as in the
#'   example above. Each element has the name of a class and is a list of
#'   the functions `wrap` and `unwrap`. An active binding, and anything
#'   other than a named list, declares nothing, and neither does a list
#'   that cannot be evaluated. An element without both functions is an
#'   error when an object of its class is written or read.
#' * A package has one pair of methods for a class. If it both declares and
#'   registers a pair, for example to work with versions of rws that know
#'   no declarations, the two are the same. A file records the package and
#'   not which of the two wrote an object.
#' * `unwrap(wrap(x))` gives back an object that can take the place of `x`,
#'   in a new session and with the installed version of the package.
#'   Neither method changes its argument or anything else that is being
#'   saved or loaded, and `wrap` does not fail for an object that is in
#'   order.
#' * The result of `wrap` does not lead back to the object, and is not
#'   itself an object of the same class.
#' * Objects of the class are data. If one is an environment or a function
#'   that other objects need as such, a workspace that holds it cannot be
#'   loaded when `unwrap` fails: see Class-specific serialization in
#'   [rws_save()].
#'
#' To check a wrapper, see that an object of the class survives
#' `rws_unserialize(rws_serialize(x))`.
#'
#' @section Built-in wrappers:
#' rws uses terra's `wrap()` and `unwrap()` methods for
#' `SpatRaster`, `SpatVector`, `SpatExtent`, `SpatRasterDataset` and
#' `SpatRasterCollection`. None of them keeps its data without one, so if
#' the installed version of terra has no method for a class, that counts
#' as a wrapper that fails. A packed raster can still
#' depend on its source files. Depending on the version of terra,
#' packing a `SpatRaster` can drop the units of all layers if any layer
#' has no unit. It can also omit custom R attributes. Save any that
#' you need alongside the raster, for example in a list with
#' `terra::units(x)` and `attr(x, "provenance")`.
#'
#' Defaults become available when the corresponding namespace loads.
#' When writing, a registration takes precedence over a declaration for the
#' same class, and either of them over a default. Removing a registration
#' with `rws_unregister_wrapper()` brings back what it replaced. An object
#' is always read with a wrapper from the same package as the one that
#' wrote it: its registration, or else its declaration.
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
