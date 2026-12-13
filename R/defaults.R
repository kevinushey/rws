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

  if (!is.raw(x$container))
    stop("rws: invalid XML node representation")

  root <- xml2::xml_unserialize(x$container)
  xml2::xml_find_first(root, "@*|node()")
}

# Use the order of nodes of the same kind, independent of namespace
# prefixes and of text nodes that can coalesce when XML is parsed.
xml_nodes <- function(doc, type) {
  path <- switch(type,
    element = "//*",
    attribute = "//@*",
    text = , cdata = "//text()",
    comment = "//comment()",
    pi = "//processing-instruction()",
    document = , html_document = "/",
    return(list())
  )
  unclass(xml2::xml_find_all(doc, path, ns = character()))
}

# Keep a private position index for each writer. Only the empty environment
# identifying a tree is shared in the file, never pointers or unrelated XML.
xml_tree_writer <- function() {
  trees <- new.env(parent = emptyenv())
  function(x) {
    value <- wrap_xml(x)
    if (inherits(x, "xml_nodeset"))
      return(value)

    key <- .Call(r_rws_xml_key, x$doc)
    tree <- trees[[key]]
    if (is.null(tree)) {
      tree <- new.env(parent = emptyenv())
      tree$id <- new.env(hash = FALSE, parent = emptyenv())
      trees[[key]] <- tree
    }

    if (!inherits(x, "xml_document")) {
      type <- xml2::xml_type(x)
      index <- tree[[type]]
      if (is.null(index)) {
        doc <- xml2::xml_root(x)
        if (inherits(doc, "xml_missing"))
          return(value)
        nodes <- xml_nodes(doc, type)
        if (!length(nodes))
          return(value)
        keys <- vapply(nodes, function(node) .Call(r_rws_xml_key, node$node), "")
        ids <- as.list(seq_along(keys))
        names(ids) <- keys
        index <- list(ids = list2env(ids, hash = TRUE, parent = emptyenv()), n = length(ids))
        tree[[type]] <- index
      }
      pos <- index$ids[[.Call(r_rws_xml_key, x$node)]]
      if (is.null(pos))
        return(value) # detached
      attr(value, "xml_position") <- list(type, pos, index$n)
    }

    attr(value, "xml_tree") <- tree$id
    value
  }
}

xml_lookup <- function(tree, position) {
  type <- position[[1L]]
  nodes <- tree[[type]]
  if (is.null(nodes)) {
    nodes <- xml_nodes(tree$doc, type)
    tree[[type]] <- nodes
  }
  # In particular, keep the standalone text if adjacent runs were joined.
  if (length(nodes) == position[[3L]])
    nodes[[position[[2L]]]]
}

unwrap_xml_tree <- function(value) {
  tree <- attr(value, "xml_tree", exact = TRUE)
  if (is.null(tree))
    return(unwrap_xml(value))

  pos <- attr(value, "xml_position", exact = TRUE)
  if (!is.null(pos)) {
    if (!is.null(tree$doc)) {
      node <- xml_lookup(tree, pos)
      if (!is.null(node))
        return(node)
      return(unwrap_xml(value))
    }

    node <- unwrap_xml(value)
    tree$pending <- list(node = node, pos = pos, next_node = tree$pending)
    return(node)
  }

  if (is.null(tree$doc)) {
    tree$doc <- unwrap_xml(value)
    # Update the handle already returned to all references to the node.
    while (!is.null(tree$pending)) {
      pending <- tree$pending
      node <- xml_lookup(tree, pending$pos)
      if (!is.null(node))
        .Call(r_rws_link_xml_node, pending$node, node)
      tree$pending <- pending$next_node
    }
  }
  tree$doc
}

# The owner in the file is rws. This keeps our representation distinct
# from one the other package could register itself.
default_wrappers <- list(
  xml2 = list(
    package = "rws",
    wrap = wrap_xml,
    unwrap = unwrap_xml_tree,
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
