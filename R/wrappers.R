wrapper_registry <- new.env(parent = emptyenv())
wrapper_registry$registered <- list()

# Indexing by name with [[ can translate distinct classes to the same
# native spelling, e.g. "\u00e9" and "<U+00E9>" in the C locale.
wrapper_index <- function(class) {
  match(class, names(wrapper_registry$registered))
}

# A wrap method can load a package whose objects are in its result.
# Add the new classes to the writer's snapshot, keeping the methods and
# indices it already uses even if a registration has been replaced.
wrapper_registry$extend <- function(previous) {
  current <- wrapper_registry$methods
  added <- !names(current) %in% names(previous)
  if (any(added))
    c(previous, current[added])
  else
    previous
}

#' Register a pair of serialization methods for a class
#'
#' A package can register methods in `.onLoad()` to save just what it needs
#' to reconstruct an object. For instance, a package that keeps data behind
#' an external pointer can write the data and create a new pointer on read.
#' Remove the registration in `.onUnload()`.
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
#' Missing methods are an error. Registering a wrapper has no effect on
#' objects written without one. Older readers reject files containing
#' wrapped objects.
#'
#' @section Built-in wrappers:
#' rws uses terra's `wrap()` and `unwrap()` methods for
#' `SpatRaster`, `SpatVector`, `SpatExtent`, `SpatRasterDataset` and
#' `SpatRasterCollection` where available. A packed raster can still
#' depend on its source files. Depending on the version of terra,
#' packing a `SpatRaster` can drop the units of all layers if any layer
#' has no unit. It can also omit custom R attributes. Save any that
#' you need alongside the raster, for example in a list with
#' `terra::units(x)` and `attr(x, "provenance")`.
#'
#' Defaults become available when the corresponding namespace loads.
#' An explicit registration for the same class takes precedence when
#' writing. Removing it with `rws_unregister_wrapper()` restores the
#' default. Files written with a default always use that default on read.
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

  if (identical(package, "rws") && !is.null(default_wrapper_package(class)))
    stop("the rws registration for class '", class, "' is reserved for its default wrapper")

  entry <- list(list(package = package, wrap = wrap, unwrap = unwrap))
  names(entry) <- class
  wrapper_registry$registered <- c(wrapper_registry$registered, entry)
  update_wrappers()
  invisible(NULL)
}

#' @rdname rws_register_wrapper
#' @export
rws_unregister_wrapper <- function(class) {
  class <- check_wrapper_class(class)
  index <- wrapper_index(class)
  if (!is.na(index))
    wrapper_registry$registered[[index]] <- NULL
  update_wrappers()
  invisible(NULL)
}

check_wrapper_class <- function(class) {
  if (!is.character(class) || length(class) != 1L || is.na(class) || !nzchar(class))
    stop("'class' must be a single non-empty string")

  # Keep match() and names<- from calling methods on a classed string.
  .subset2(class, 1L)
}

# Called only for items written by a wrapper. A class of the same name
# registered by a different package can have quite a different format.
find_unwrap <- function(class, package) {
  # A file written with a default still needs that default when a caller
  # has since supplied a different wrapper for the same class.
  if (identical(package, "rws")) {
    name <- default_wrapper_package(class)
    if (!is.null(name)) {
      if (!isNamespaceLoaded(name))
        loadNamespace(name)
      return(default_wrappers[[name]]$unwrap)
    }
  }

  if (nzchar(package) && !isNamespaceLoaded(package))
    loadNamespace(package)

  methods <- wrapper_registry$registered[[wrapper_index(class)]]
  if (is.null(methods) || !identical(methods$package, package)) {
    where <- if (nzchar(package)) paste0(" from package '", package, "'") else ""
    stop("rws: no wrapper registered for class '", class, "'", where, call. = FALSE)
  }

  methods$unwrap
}
