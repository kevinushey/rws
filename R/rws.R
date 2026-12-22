#' Save and load a workspace
#'
#' `rws_save()` writes every binding in an environment to a file, including
#' hidden names. `rws_load()` restores the bindings, replacing existing
#' bindings of the same names and leaving other names alone.
#'
#' Both functions default to the global environment, even inside a function.
#' To inspect a workspace separately, load it into a new environment.
#' References to the saved environment, such as the enclosing environments
#' of functions defined in it, then refer to the new environment.
#'
#' Objects that are reachable in more than one way -- a vector bound to two
#' names, a column common to two data frames, a function body used by many
#' closures -- are written once, and are shared again after loading.
#' As with [serialize()] and [unserialize()], rws keeps compiled code,
#' attribute order and the layout of environments, with the exceptions below.
#'
#' @section Promises and active bindings:
#' Like [save()], `rws_save()` evaluates promises before saving them.
#' For example, `data(x, package = "pkg")` leaves a promise to read `x`
#' from the installed package. If only the promise were saved, using `x`
#' after loading could fail once the package is updated or removed. The
#' values can make the file larger.
#'
#' This applies to promises bound in `envir` itself, including unevaluated
#' arguments if `envir` is the environment of a call. Promises in nested
#' environments, function closures and `...` are saved unevaluated.
#' [rws_write()] and [rws_serialize()] never evaluate promises.
#'
#' All of this happens before writing starts. A promise can run any code,
#' so the file holds `envir` as the promises leave it. Promises that they
#' add under new names are saved unevaluated. If one fails, `rws_save()`
#' saves it unevaluated and warns with its name once the file is in place,
#' whereas [save()] stops. An interrupt ends the save and leaves an
#' existing file untouched.
#'
#' With `force = FALSE`, promises are saved unevaluated. Those that refer
#' to `envir` are evaluated in the environment they are loaded into.
#'
#' rws records the functions of active bindings without calling them.
#'
#' When R serializes compiled code or the private state of an ALTREP
#' object, it checks whether each environment it encounters is a
#' namespace before calling the rws serialization hook. This check can
#' call an active binding named `.__NAMESPACE__.` or an active `spec`
#' binding in the environment that `.__NAMESPACE__.` refers to.
#'
#' @section Locked bindings:
#' Locked bindings stay locked.
#' To allow a second load, `rws_load()` can replace a locked binding in
#' an unlocked environment if the saved binding is also locked and both
#' bindings are active or both are ordinary. This includes a lock set by
#' the caller. The replacement is locked again immediately. An unlocked
#' binding in the file cannot replace a locked binding in `envir`.
#'
#' @section Binding cells and duplicate names:
#' As an object, a plain evaluation frame keeps its binding cells,
#' including unnamed cells and attributes on the cells. As the source
#' of a workspace, `envir` supplies named bindings only. A cell without
#' a name causes an error and cell attributes are omitted.
#' If a name to load is already bound more than once in `envir`,
#' `rws_load()` stops without assigning anything.
#'
#' @section Class-specific serialization:
#' rws automatically wraps terra rasters, vectors, extents, raster
#' datasets and collections. Save raster layer units and custom R
#' attributes separately if you need them, as terra can omit them
#' when packing the raster. Without a wrapper, external pointers are
#' restored as null pointers.
#' See [rws_register_wrapper()] for details and how to supply methods
#' for other classes. Reading a wrapped object can load a package and
#' run its method. Only read files and raw vectors you trust.
#'
#' One object that a wrapper fails for does not cost a workspace the rest.
#' If its `wrap` method fails, `rws_save()` saves the object as it is. If
#' its `unwrap` method fails or its package is not installed, `rws_load()`
#' loads what `wrap` made of the object, which can still be unwrapped by
#' hand, for example with `terra::unwrap()`. Both warn with the name of the
#' variable once the file or the variables are in place. [rws_write()],
#' [rws_read()] and the functions for raw vectors stop with an error.
#'
#' An object is also loaded as what `wrap` made of it if that holds another
#' one that could not be unwrapped, since `unwrap` expects the original.
#'
#' What `wrap` made of an object cannot stand in for it where R needs the
#' object itself: as the environment of a function or a promise, the parent
#' of another environment, the function of an active binding, the formal
#' arguments of a function, or something that compiled code or an ALTREP
#' vector, attributes included, refers to. If
#' such an object cannot be unwrapped, `rws_load()` stops with an error that
#' names the variable and the class, and assigns nothing. Install or repair
#' the package and load the file again.
#'
#' @section What is not kept:
#' Compiled code is written by R's own serialization. A vector inside it is
#' not shared with the rest of the file, and one that it has in it in many
#' places is written for each of them, as [serialize()] writes it.
#'
#' A pairlist with dimensions or a time span must be read at its full
#' length so R can check those attributes. If its tail is also saved
#' separately, the two copies of the tail need not be shared after loading.
#'
#' A list and a copy of it with other attributes share their elements, in R
#' and in a file. Where one of the two is reached from inside the other, an
#' element that nothing else refers to can be written for each of them, and
#' the two lists that are read then have equal elements that they do not
#' share. When the list holds an environment that holds the copy, that is so
#' for the elements before the environment only; when the copy holds an
#' environment that holds the list, for all of them. Environments and
#' elements that something else refers to as well stay shared.
#'
#' R's serialization also writes the global environment, and any other
#' that R knows by name, by that name.
#' Where `envir` is such an environment and compiled code has a function of
#' `envir` in it, rather than the name of one, the code would refer to the
#' environment of that name wherever it is loaded. If it is the body of a
#' function or the code of a promise, the expression it was compiled from
#' is written in its place, and R compiles that again when it is used.
#' Compiled code that is a value, such as the result of
#' `compiler::compile()`, stays compiled and keeps referring to the
#' environment of that name.
#'
#' An environment whose hash table has a single chain, or is larger than
#' its share of a per-stream allowance, is given a table sized for its
#' bindings. The allowance is at least a million chains, or the file's
#' size if larger, shared across all hashed environments in the stream.
#'
#' @section If loading fails:
#' `rws_load()` reads the whole file before it assigns anything to
#' `envir`, and then checks that it can assign every binding. If reading
#' or a check fails, `envir` is left as it was. Reading can still load
#' packages and run the methods of wrappers, and what they do is not undone.
#' Those methods see `envir` as it was before the load. One that fails
#' seldom makes the load fail: see Class-specific serialization.
#' Past the checks, two things can still stop the assignments partway,
#' leaving the bindings assigned before the error: running out of
#' memory, and, in R 3.6, R code run by the `rm()` call that removes a
#' binding to make way for one of the other kind (active or ordinary),
#' if it changes `envir` so that a later binding can no longer be
#' assigned.
#'
#' @section Replacing files:
#' `rws_save()` and `rws_write()` create a temporary file in the
#' destination directory and rename it into place. The directory must
#' be writable and, on POSIX, readable for the durability sync. If the file
#' has other hard links, those names still refer to the old file.
#' A save that fails or is interrupted before replacement leaves the
#' existing file untouched. While it writes, a compressed save looks for
#' an interrupt, such as Ctrl-C, without running R's event handlers, and
#' an uncompressed save does not look. So an interrupt that a front end
#' notes only through those handlers, as Rgui does for its Stop button, a
#' limit set with [setTimeLimit()], and an interrupt during an
#' uncompressed save usually take effect only once the new file is in
#' place.
#' On POSIX, rws syncs the temporary file before replacement, then syncs
#' the directory. If that last sync fails, it warns that the new file is
#' in place but its survival after a crash is uncertain.
#'
#' On Unix, both functions follow symbolic links, refuse to replace a
#' read-only file and keep an existing file's read, write and execute
#' permissions. The new file can have a different owner, group or
#' access control list. Linux links to open file descriptors, such as
#' `/proc/self/fd/1`, cannot be replaced this way.
#'
#' @section Running out of memory:
#' Compression needs some memory of its own. If rws fails to allocate
#' it, `rws_save()` and `rws_write()` start again without compression,
#' with the same file as their destination, and warn once the file is in
#' place. Methods registered with [rws_register_wrapper()] can then run
#' twice. Zstandard can also lack memory for a block, which is then
#' stored as it is, without a warning.
#'
#' An error from R's own allocations, such as reaching [mem.maxVSize()],
#' ends the save, and `rws_serialize()` does not start again. All modes
#' need memory for each distinct string and shared object, so a
#' workspace with millions of them can still fail to save. The existing
#' file is then left untouched.
#'
#' @section Format compatibility:
#' The file format is stable from rws 0.3.0 on.
#' This build reads and writes only format 1, even with compression off.
#' It rejects other format versions, and does not support files or raw
#' vectors from earlier development builds, even if their version is 1.
#' The reader checks the header before restoring any workspace bindings.
#'
#' A file or raw vector must contain exactly one stream. Each stream ends
#' with a 64-bit checksum (XXH64) of all of its bytes. Readers reject
#' trailing bytes, including a second stream, and a stream whose
#' checksum does not match. A raw vector is checked before anything in
#' it is decoded. A file is hashed as it is read and checked at the end,
#' before `rws_load()` assigns any bindings. The checksum detects
#' accidental damage, such as an interrupted copy, not deliberate changes.
#'
#' Files and raw vectors written by rws 0.3.0 or a later release, in
#' any compression mode, will be readable by every release after the
#' one that wrote them. This covers restored values and documented
#' sharing and binding behavior on supported platforms. It excludes
#' development builds, and a build older than 0.3.0 wrote a format
#' that this one may not read. Objects that rely on R's own
#' serialization, packages or registered wrappers still require
#' compatible versions of those dependencies.
#'
#' rws runs only on little-endian platforms. Some compressed numeric
#' vectors require IEEE 754 double-precision arithmetic with rounding
#' to nearest: a build that evaluates expressions in extended precision
#' does not write them and cannot read them. Use `compress = FALSE` to
#' exchange files with such a build.
#'
#' An older reader can reject a newer format or an unknown required
#' feature. Writers may change compression choices and produce different
#' bytes for the same object.
#'
#' @section Compression:
#' All modes are lossless. Choose how much work to spend reducing the
#' size of a file or raw vector.
#'
#' * `"none"` (`FALSE`) writes uncompressed data.
#' * `"fast"` uses Zstandard, numeric packing and byte shuffling. It
#'   reuses successful choices on similar blocks and samples vectors
#'   to find repeated data and transposed matrices. It skips extra
#'   passes to handle outliers or split blocks.
#' * `"balanced"` (`TRUE`, the default) also checks whether setting aside outliers or
#'   splitting a block into smaller ranges can save space. It samples
#'   numeric blocks to decide when to try storing differences between
#'   successive integers or aligning packed values to whole bytes.
#'   It looks for doubles produced by multiplying integers by a common
#'   factor or dividing by a small integer, and for doubles that are all
#'   single-precision floats, as read from netCDF files and rasters,
#'   which it can store as 32-bit floats. For an array of such floats, it
#'   samples whether a later dimension changes less than the first, and
#'   stores the differences along it if so. It also tries grouping short
#'   numeric vectors in lists of records. It looks for columns derived
#'   from earlier columns, rows shared by data frames and selections
#'   of rows or columns from an earlier matrix. On long columns it
#'   samples values to decide when to try predictions from nearby
#'   values or earlier columns.
#' * `"compact"` compares encodings on each numeric block and tries
#'   additional methods, including linear prediction from earlier columns,
#'   larger string dictionaries and a more thorough search for repeated data.
#'   It can take much longer to write and use more memory when writing
#'   and reading.
#'
#' The extra searches can cost time even when they save no space.
#' With the balanced defaults, numeric prediction can use up to 4 MiB
#' of column history when writing and 20 MiB when reading.
#' In compact mode, the limit of 40 MiB for writing or reading
#' already includes this history. In both modes, derived columns
#' and selections can use another 72 MiB, or up to 152 MiB when
#' loading a file that refers beyond the first 24 MiB of a vector.
#' A save copies this extra history only for columns written before it runs
#' other code, such as a method registered with
#' [rws_register_wrapper()] or R's own serialization of a compiled
#' function. A load copies it only from where it first gives
#' something it has read to other code, such as an unwrap method or R's own
#' unserialization of an object that refers to others, as a compiled
#' function can.
#'
#' Compact mode can also code a column of a data frame from the columns
#' before it. For that it copies recent vectors as it writes them, up to
#' another 48 MiB. Reading a file that uses this takes as much.
#'
#' All three compressed modes can store the data of two independent
#' vectors once if their types and bytes match. The vectors remain
#' independent after loading, each with its own attributes. This search
#' and the transpose search share up to 16 MiB of history. Both searches
#' skip the contents of a `data.table`, whose columns can change by
#' reference. Repeated references to the same object still share it.
#'
#' For tall integer and double matrices, balanced and compact modes can
#' store sorted rows and an index that restores the original order. This can save
#' space in fitted models. Comparing the two layouts takes extra time
#' even when the ordinary layout wins. Balanced mode skips sorting if
#' the ordinary blocks use less than two bits per value.
#' For the QR matrix of a linear model, they can instead store the
#' predictors it was computed from and repeat the computation when reading.
#' Finding out how can take several times as long as the computation did.
#'
#' Savings depend on the data. The modes use Zstandard level 1.
#' For eligible text and metadata, `"compact"` can also try level 6
#' with or without a text prefix. It keeps the smaller result.
#'
#' Readers detect compression automatically. Using `"none"` avoids
#' features such as packed ratios and matrix row dictionaries. Repeated
#' names, unnamed cells, attributes on binding cells and interrupted
#' promises can still require features of a newer reader.
#'
#' @param file The path of the file to write or read.
#' @param envir The environment to save or load into. Both default to
#'   `globalenv()`. Inside a function, pass `envir = environment()` to
#'   save or load the current call's bindings. This is where base R's
#'   [load()] puts them by default. To avoid replacing existing
#'   variables, load into a new environment.
#' @param compress One of `"none"` (`FALSE`), `"fast"`, `"balanced"` (`TRUE`)
#'   or `"compact"`. See Compression for the trade-offs.
#' @param force Whether to evaluate the promises bound in `envir` before
#'   saving them. See Promises and active bindings.
#'
#' @return `rws_save()` returns `NULL`, invisibly. `rws_load()` returns the
#'   names of the bindings it loaded, invisibly.
#'
#' @examples
#' workspace <- new.env()
#' workspace$x <- runif(10)
#' workspace$y <- workspace$x
#'
#' file <- tempfile(fileext = ".rws")
#' rws_save(file, workspace)
#'
#' ws <- new.env()
#' loaded <- rws_load(file, envir = ws)
#' loaded
#' identical(ws$x, workspace$x)
#' unlink(file)
#'
#' @export
rws_save <- function(file = "workspace.rws", envir = globalenv(), compress = TRUE, force = TRUE) {
  invisible(.Call(r_rws_save, envir, rws_path(file), compress, force))
}

#' @rdname rws_save
#' @export
rws_load <- function(file = "workspace.rws", envir = globalenv()) {
  invisible(.Call(r_rws_load, rws_path(file), envir))
}

#' Write and read a single object
#'
#' `rws_write()` and `rws_read()` store one object in a file, and
#' `rws_serialize()` and `rws_unserialize()` convert between an object and a
#' raw vector. Sharing within the object is preserved, as it is for
#' [rws_save()].
#'
#' @param x An R object.
#' @param file The path of the file to write or read.
#' @param bytes A raw vector produced by `rws_serialize()`.
#' @inheritParams rws_save
#' @inheritSection rws_save Class-specific serialization
#' @inheritSection rws_save Replacing files
#' @inheritSection rws_save Running out of memory
#' @inheritSection rws_save Format compatibility
#' @inheritSection rws_save Compression
#'
#' @return `rws_write()` returns `NULL`, invisibly. `rws_serialize()` returns a
#'   raw vector. `rws_read()` and `rws_unserialize()` return the object.
#'
#' @examples
#' x <- list(a = 1:10, b = letters)
#' file <- tempfile(fileext = ".rws")
#' rws_write(x, file)
#' identical(rws_read(file), x)
#' unlink(file)
#'
#' identical(rws_unserialize(rws_serialize(x)), x)
#'
#' @export
rws_write <- function(x, file, compress = TRUE) {
  invisible(.Call(r_rws_write, x, rws_path(file), compress))
}

#' @rdname rws_write
#' @export
rws_read <- function(file) {
  .Call(r_rws_read, rws_path(file))
}

#' @rdname rws_write
#' @export
rws_serialize <- function(x, compress = TRUE) {
  .Call(r_rws_serialize, x, compress)
}

#' @rdname rws_write
#' @export
rws_unserialize <- function(bytes) {
  .Call(r_rws_unserialize, bytes)
}

rws_path <- function(file) {
  if (!is.character(file) || length(file) != 1L || is.na(file))
    stop("'file' must be a single string")

  # path.expand() can substitute an escape for a character that the
  # locale cannot represent. A file with that spelling may already exist.
  encoding <- Encoding(file)
  if (encoding %in% c("UTF-8", "latin1")) {
    # R reads strings marked latin1 as Windows-1252.
    if (encoding == "latin1")
      encoding <- "CP1252"
    native <- iconv(file, from = encoding, mark = FALSE)
    if (is.na(native) || !identical(charToRaw(iconv(native, to = encoding)), charToRaw(file)))
      stop("'file' cannot be represented in the native encoding")
    file <- native
  }

  path.expand(file)
}

#' @useDynLib rws, .registration = TRUE
NULL
