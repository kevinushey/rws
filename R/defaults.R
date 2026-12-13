# xml2 serializes an element as the root of a new document. Other node
# types need an element to hold them, and attributes in a node set would
# otherwise be lost. Write the nodes individually so a node also held
# outside the set keeps its identity.
wrap_xml <- function(x) {
  if (inherits(x, "xml_nodeset"))
    return(list(nodes = unclass(x)))

  if (!inherits(x, "xml_document") && xml2::xml_type(x) != "element") {
    root <- xml2::xml_new_root("root")
    if (xml2::xml_type(x) == "attribute") {
      # Copying an attribute with xml_add_child() loses its namespace.
      ns <- c(xml = "http://www.w3.org/XML/1998/namespace", xml2::xml_ns(x))
      name <- xml2::xml_name(x, ns)
      prefix <- sub(":.*", "", name)
      if (prefix != name && prefix != "xml")
        xml2::xml_set_attr(root, paste0("xmlns:", prefix), ns[[prefix]])
      xml2::xml_set_attr(root, name, xml2::xml_text(x), ns = ns)
    } else {
      xml2::xml_add_child(root, x, .copy = TRUE)
    }
    return(list(container = xml2::xml_serialize(root, NULL)))
  }

  # A standalone element can still refer to entities declared in the
  # internal subset of its document. Keep the declarations with just
  # that element, including any namespaces it inherits.
  if (!inherits(x, "xml_document")) {
    top <- xml2::xml_contents(xml2::xml_find_first(x, "/", ns = character()))
    dtd <- match("dtd", xml2::xml_type(top))
    if (!is.na(dtd)) {
      declaration <- as.character(top[[dtd]], options = character())
      if (grepl("<!ENTITY", declaration, fixed = TRUE)) {
        element <- as.character(xml2::as_xml_document(x), options = "no_declaration")
        return(list(element_xml = paste0(declaration, element)))
      }
    }
  }

  # Keep blank text nodes on read. Mark the bytes written without
  # formatting so we can still discard indentation added by older writers.
  bytes <- xml2::xml_serialize(x, NULL, options = character())
  attr(bytes, "unformatted") <- TRUE
  bytes
}

unwrap_xml <- function(x) {
  if (is.raw(x)) {
    if (isTRUE(attr(x, "unformatted", exact = TRUE)))
      return(xml2::xml_unserialize(x, options = character()))
    return(xml2::xml_unserialize(x))
  }

  if (!is.null(x$nodes))
    return(structure(x$nodes, class = "xml_nodeset"))

  if (!is.null(x$element_xml)) {
    doc <- xml2::read_xml(charToRaw(enc2utf8(x$element_xml)), options = character())
    return(xml2::xml_find_first(doc, "/*"))
  }

  if (!is.raw(x$container))
    stop("rws: invalid XML node representation")

  root <- xml2::xml_unserialize(x$container)
  xml2::xml_find_first(root, "@*|node()")
}

# The owner in the file is rws. This keeps our representation distinct
# from one the other package could register itself.
default_wrappers <- list(
  xml2 = list(
    package = "rws",
    wrap = wrap_xml,
    unwrap = unwrap_xml,
    classes = c("xml_document", "xml_node", "xml_nodeset")
  ),
  terra = list(
    package = "rws",
    wrap = function(x) terra::wrap(x),
    unwrap = function(x) terra::unwrap(x),
    classes = c("SpatRaster", "SpatVector", "SpatExtent", "SpatRasterDataset", "SpatRasterCollection")
  )
)

# The class and owner in a stream identify a format even when its
# package is unloaded or a caller has overridden the default.
default_wrapper_package <- function(class) {
  for (package in names(default_wrappers)) {
    if (class %in% default_wrappers[[package]]$classes)
      return(package)
  }
  NULL
}

# Rebuild the writer's list only when a registration or namespace changes.
# R runs an unload hook while the namespace is still registered.
update_wrappers <- function(unloading = "") {
  methods <- wrapper_registry$registered
  for (package in names(default_wrappers)) {
    if (package == unloading || !isNamespaceLoaded(package))
      next

    defaults <- default_wrappers[[package]]
    classes <- setdiff(defaults$classes, names(methods))

    # Older versions of terra have fewer wrap methods.
    if (package == "terra") {
      ns <- asNamespace(package)
      classes <- Filter(function(class) methods::hasMethod("wrap", class, where = ns), classes)
    }
    methods[classes] <- list(defaults)
  }

  wrapper_registry$methods <- methods
}

wrapper_package_loaded <- function(pkgname, pkgpath) {
  update_wrappers()
}

wrapper_package_unloaded <- function(pkgname, pkgpath) {
  update_wrappers(unloading = pkgname)
}

.onLoad <- function(libname, pkgname) {
  for (package in names(default_wrappers)) {
    setHook(packageEvent(package, "onLoad"), wrapper_package_loaded)
    setHook(packageEvent(package, "onUnload"), wrapper_package_unloaded)
  }

  update_wrappers()
}

.onUnload <- function(libpath) {
  remove_hook <- function(event, callback) {
    others <- Filter(function(f) !identical(f, callback), getHook(event))
    setHook(event, others, action = "replace")
  }

  for (package in names(default_wrappers)) {
    remove_hook(packageEvent(package, "onLoad"), wrapper_package_loaded)
    remove_hook(packageEvent(package, "onUnload"), wrapper_package_unloaded)
  }
}
