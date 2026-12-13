wrapper_registry <- new.env(parent = emptyenv())
wrapper_registry$registered <- list()

# A wrap method can load a package whose objects are in its result.
# Add the new classes to the writer's snapshot, keeping the methods and
# indices it already uses even if a registration has been replaced.
wrapper_registry$extend <- function(previous) {
  current <- wrapper_registry$methods
  added <- setdiff(names(current), names(previous))
  if (!length(added))
    return(previous)

  methods <- current[added]
  wrap <- NULL
  for (class in intersect(default_wrappers$xml2$classes, names(current))) {
    if (!is.null(previous[[class]]) && identical(previous[[class]]$package, "rws"))
      wrap <- previous[[class]]$wrap
  }
  for (class in intersect(default_wrappers$xml2$classes, added)) {
    if (identical(methods[[class]]$wrap, wrap_xml)) {
      if (is.null(wrap))
        wrap <- xml_tree_writer()
      methods[[class]]$wrap <- wrap
    }
  }
  c(previous, methods)
}

wrapper_registry$start <- function() wrapper_registry$extend(list())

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
#' call to each method. Only one explicit pair can be registered per
#' class. Unregister the old pair before replacing it.
#'
#' rws writes the result of `wrap` as an ordinary item. It can contain
#' other objects with wrappers, but it must not lead back to the original
#' object or itself select the same wrapper. Objects written entirely by
#' R's own serializer, such as constants inside bytecode, bypass these
#' methods.
#'
#' Treat the input to each method as read-only. In particular, avoid
#' changing shared environments, external pointers or XML trees in place.
#' Other objects that refer to them may still be loading. A method can
#' build and modify a new object of its own.
#'
#' An `unwrap` method can keep an XML node it receives. If you need a
#' related node to stay linked to the same document, include it in the
#' value returned by `wrap`, or look it up after loading finishes. A node
#' selected during `unwrap` may belong to a temporary tree.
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
#' rws uses xml2's serialization methods for `xml_document`, `xml_node`
#' and `xml_nodeset`. It uses terra's `wrap()` and `unwrap()` methods for
#' `SpatRaster`, `SpatVector`, `SpatExtent`, `SpatRasterDataset` and
#' `SpatRasterCollection` where available. A packed raster can still
#' depend on its source files.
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
  check_wrapper_class(class)
  if (!is.function(wrap) || !is.function(unwrap))
    stop("'wrap' and 'unwrap' must be functions")

  if (!is.null(wrapper_registry$registered[[class]]))
    stop("a wrapper is already registered for class '", class, "'")

  owner <- topenv(parent.frame())
  package <- if (isNamespace(owner)) unname(getNamespaceName(owner)) else ""

  if (identical(package, "rws") && !is.null(default_wrapper_package(class)))
    stop("the rws registration for class '", class, "' is reserved for its default wrapper")

  wrapper_registry$registered[[class]] <- list(package = package, wrap = wrap, unwrap = unwrap)
  update_wrappers()
  invisible(NULL)
}

#' @rdname rws_register_wrapper
#' @export
rws_unregister_wrapper <- function(class) {
  check_wrapper_class(class)
  wrapper_registry$registered[[class]] <- NULL
  update_wrappers()
  invisible(NULL)
}

check_wrapper_class <- function(class) {
  if (!is.character(class) || length(class) != 1L || is.na(class) || !nzchar(class))
    stop("'class' must be a single non-empty string")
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

  methods <- wrapper_registry$registered[[class]]
  if (is.null(methods) || !identical(methods$package, package)) {
    where <- if (nzchar(package)) paste0(" from package '", package, "'") else ""
    stop("rws: no wrapper registered for class '", class, "'", where, call. = FALSE)
  }

  methods$unwrap
}
