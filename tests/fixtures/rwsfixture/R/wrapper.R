.onLoad <- function(libname, pkgname) {
  rws_register_wrapper(
    "rws_fixture",
    wrap = function(x) x$value,
    unwrap = function(value) structure(list(value = value, doubled = 2 * value), class = "rws_fixture")
  )
}

.onUnload <- function(libpath) {
  rws_unregister_wrapper("rws_fixture")
}
