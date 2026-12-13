# XPath omits references, even from node(). Inspect the contents of
# their owners, including markup within an entity declaration.
xml_reference_nodes <- function(x) {
  path <- "descendant-or-self::* | descendant-or-self::*/@*"
  owners <- xml2::xml_find_all(x, path, ns = character())
  if (xml2::xml_type(x) == "entity_decl")
    owners <- structure(c(list(x), owners), class = "xml_nodeset")
  nodes <- xml2::xml_contents(owners)
  nodes[xml2::xml_type(nodes) == "entity_ref"]
}

xml_entity_refs <- function(x) {
  if (xml2::xml_type(x) == "entity_ref")
    return(xml2::xml_name(x))
  xml2::xml_name(xml_reference_nodes(x))
}

xml_declarations <- function(x) {
  top <- xml2::xml_contents(xml2::xml_find_first(x, "/", ns = character()))
  dtd <- match("dtd", xml2::xml_type(top))
  if (is.na(dtd))
    return(NULL)

  nodes <- xml2::xml_contents(top[[dtd]])
  nodes[xml2::xml_type(nodes) == "entity_decl"]
}

# Only carry the internal entities used by this node. Replaying the
# whole DTD can change edited attributes through its type declarations.
xml_entities <- function(x, nodes = FALSE) {
  entities <- xml_declarations(x)
  if (!length(entities))
    return(NULL)

  # A parameter entity can have the same name as a general entity.
  declarations <- as.character(entities, options = character())
  general <- !startsWith(declarations, "<!ENTITY % ")
  names <- xml2::xml_name(entities)
  needed <- xml_entity_refs(x)
  used <- rep(FALSE, length(entities))
  while (length(needed)) {
    add <- which(general & !used & names %in% needed)
    if (!length(add))
      break
    used[add] <- TRUE
    needed <- unlist(lapply(entities[add], xml_entity_refs), use.names = FALSE)
  }
  if (nodes) entities[used] else declarations[used]
}

# xml2 serializes an element as the root of a new document. Other node
# types need an element to hold them, and attributes in a node set would
# otherwise be lost. Write the nodes individually so a node also held
# outside the set keeps its identity.
wrap_xml <- function(x, tree = NULL) {
  if (inherits(x, "xml_nodeset"))
    return(list(nodes = unclass(x)))

  if (!inherits(x, "xml_document") && xml2::xml_type(x) != "element") {
    # XPath / returns the document itself as an xml_node. Putting it
    # inside another element would nest its XML declaration there.
    if (xml2::xml_type(x) %in% c("document", "html_document"))
      return(list(document_node = wrap_xml(xml2::xml_root(x))))

    if (xml2::xml_type(x) == "entity_ref") {
      # References to the same entity share a declaration chain, even
      # when their positions and owners within the document differ.
      name <- xml2::xml_name(x)
      value <- tree$references[[name]]
      if (is.null(value)) {
        element <- paste0("<root>", as.character(x), "</root>")
        value <- list(entities = xml_entities(x), name = "root", element = element, reference = TRUE)
        if (!is.null(tree))
          tree$references[[name]] <- value
      }
      return(value)
    }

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

  if (!inherits(x, "xml_document")) {
    entities <- xml_entities(x)
    if (length(entities)) {
      doc <- xml2::as_xml_document(x)
      name <- xml2::xml_find_chr(doc, "name()", ns = character())
      element <- as.character(doc, options = "no_declaration")
      return(list(entities = entities, name = name, element = element))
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

  if (!is.null(x$document_node))
    return(xml2::xml_find_first(unwrap_xml(x$document_node), "/"))

  if (!is.null(x$nodes))
    return(structure(x$nodes, class = "xml_nodeset"))

  if (!is.null(x$entities)) {
    subset <- paste(x$entities, collapse = "")
    text <- paste0("<!DOCTYPE ", x$name, " [", subset, "]>", x$element)
    doc <- xml2::read_xml(charToRaw(enc2utf8(text)), options = character())
    if (isTRUE(x$reference))
      return(xml2::xml_contents(doc)[[1L]])
    return(xml2::xml_find_first(doc, "/*"))
  }

  if (!is.raw(x$container))
    stop("rws: invalid XML node representation")

  root <- xml2::xml_unserialize(x$container)
  xml2::xml_find_first(root, "@*|node()")
}

# Use the order of nodes of the same kind, independent of namespace
# prefixes and of text nodes that can coalesce when XML is parsed.
xml_nodes <- function(doc, type) {
  if (type == "entity_ref") {
    # Removing the last use of an entity can leave its parsed children
    # in the DTD until reload. Index only declarations still in use.
    roots <- c(list(doc), xml_entities(doc, nodes = TRUE))
    return(unlist(lapply(roots, xml_reference_nodes), recursive = FALSE))
  }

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
  trees <- list(vector("list", 16L), 0)
  function(x) {
    if (inherits(x, "xml_nodeset"))
      return(wrap_xml(x))

    tree <- .Call(r_rws_xml_lookup, trees, x$doc, NULL)
    if (is.null(tree)) {
      tree <- new.env(parent = emptyenv())
      tree$id <- new.env(hash = FALSE, parent = emptyenv())
      .Call(r_rws_xml_lookup, trees, x$doc, tree)
    }
    value <- wrap_xml(x, tree)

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
        index <- list(vector("list", 2 * length(nodes)), 0)
        for (i in seq_along(nodes))
          .Call(r_rws_xml_lookup, index, nodes[[i]]$node, i)
        tree[[type]] <- index
      }
      pos <- .Call(r_rws_xml_lookup, index, x$node, NULL)
      if (is.null(pos))
        return(value) # detached
      attr(value, "xml_position") <- list(type, pos, index[[2L]])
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
