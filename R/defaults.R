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

# Paths by position work even when a namespace prefix is rebound deeper
# in the tree. Detached nodes have no path from the document.
xml_location <- function(x) {
  path <- ""
  while (!(xml2::xml_type(x) %in% c("document", "html_document"))) {
    parent <- xml2::xml_find_first(x, "..", ns = character())
    if (inherits(parent, "xml_missing"))
      return(NULL)

    type <- xml2::xml_type(x)
    if (type == "attribute") {
      attrs <- xml2::xml_find_all(parent, "@*", ns = character())
      pos <- which(vapply(attrs, function(a) identical(a$node, x$node), logical(1)))
      if (length(pos) != 1L)
        return(NULL)
      path <- paste0("/@*[", pos, "]", path)
    } else {
      # Adjacent text can become one node on read. Count elements
      # independently, and use the standalone text if the count changes.
      step <- switch(type,
        element = "*",
        text = , cdata = "text()",
        comment = "comment()",
        pi = "processing-instruction()",
        return(NULL)
      )
      count <- paste0("count(preceding-sibling::", step, ")")
      index <- xml2::xml_find_num(x, count, ns = character())
      if (step == "text()") {
        total <- xml2::xml_find_num(x, "count(../text())", ns = character())
        path <- paste0("[count(../text())=", total, "]", path)
      }
      path <- paste0("/", step, "[", index + 1, "]", path)
    }
    x <- parent
  }
  if (nzchar(path)) path else "/"
}

# The document pointer is shared by all xml2 nodes in a tree. rws gives
# it an id and reads it back as a fresh null external pointer. Use that
# identity alone, never an address or the text of the document.
wrap_xml_tree <- function(x) {
  value <- wrap_xml(x)
  if (inherits(x, "xml_nodeset"))
    return(value)

  if (!inherits(x, "xml_document")) {
    path <- xml_location(x)
    if (is.null(path))
      return(value)
    root <- xml2::xml_root(x)
    if (inherits(root, "xml_missing"))
      return(value)
    found <- xml2::xml_find_first(root, path, ns = character())
    if (!identical(found$node, x$node))
      return(value)
    attr(value, "xml_path") <- path
  }
  attr(value, "xml_owner") <- x$doc
  value
}

# The owner is a distinct R object even though its restored external
# address is NULL. Index it only within this read and keep it alive.
xml_tree_reader <- function() {
  trees <- new.env(parent = emptyenv())
  function(value) {
    owner <- attr(value, "xml_owner", exact = TRUE)
    if (is.null(owner))
      return(unwrap_xml(value))

    key <- .Call(r_rws_xml_key, owner)
    tree <- trees[[key]]
    if (is.null(tree)) {
      tree <- new.env(parent = emptyenv())
      tree$owner <- owner
      trees[[key]] <- tree
    }
    unwrap_xml_tree(value, tree)
  }
}

unwrap_xml_tree <- function(value, tree) {
  path <- attr(value, "xml_path", exact = TRUE)
  if (!is.null(path)) {
    if (!is.null(tree$doc)) {
      node <- xml2::xml_find_first(tree$doc, path, ns = character())
      if (!inherits(node, "xml_missing"))
        return(node)
    }
    node <- unwrap_xml(value)
    original <- as.character(node, options = character())
    tree$pending <- list(node = node, path = path, original = original, next_node = tree$pending)
    return(node)
  }

  if (is.null(tree$doc)) {
    tree$doc <- unwrap_xml(value)
    # An enclosing unwrap method can edit a standalone node before
    # its document arrives. Apply those edits before linking handles.
    pending <- tree$pending
    while (!is.null(pending)) {
      if (!identical(pending$original, as.character(pending$node, options = character()))) {
        node <- xml2::xml_find_first(tree$doc, pending$path, ns = character())
        if (!inherits(node, "xml_missing")) {
          if (xml2::xml_type(node) == "element")
            xml2::xml_replace(node, pending$node)
          else
            xml2::xml_set_text(node, xml2::xml_text(pending$node))
        }
      }
      pending <- pending$next_node
    }

    # Update the handle already returned to all references to the node.
    while (!is.null(tree$pending)) {
      pending <- tree$pending
      node <- xml2::xml_find_first(tree$doc, pending$path, ns = character())
      if (!inherits(node, "xml_missing"))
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
    wrap = wrap_xml_tree,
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
