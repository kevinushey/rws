# The owner in the file is rws. This keeps our representation distinct
# from one the other package could register itself.
default_wrappers <- list(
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
