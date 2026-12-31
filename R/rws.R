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
#' An object that is reachable in more than one way is written once and is
#' shared again after loading: a vector bound to two names, a column common
#' to two data frames, a function body used by many closures.
#' As with [serialize()] and [unserialize()], rws keeps compiled code,
#' attribute order and the layout of environments, with the exceptions below.
#'
#' @section Promises and active bindings:
#' Like [save()], `rws_save()` evaluates promises before saving them.
#' For example, `data(x, package = "pkg")` leaves a promise to read `x`
#' from the installed package. If only the promise were saved, using `x`
#' after loading could fail once the package is updated or removed.
#' Saving the values can make the file larger.
#'
#' This applies to promises bound in `envir` itself, including unevaluated
#' arguments if `envir` is the environment of a call. Promises in nested
#' environments, function closures and `...` are saved unevaluated.
#' [rws_write()] and [rws_serialize()] never evaluate promises.
#'
#' Before writing, `rws_save()` visits each name once and evaluates only
#' the visible binding if it is a promise. A promise can run any code,
#' so the file holds `envir` as the promises leave it, and a promise that
#' they add under a new name is saved unevaluated. If a promise fails,
#' `rws_save()` continues and warns with its name once the file is in
#' place, whereas [save()] stops. A promise that remains unevaluated is
#' saved that way. An interrupt ends the save and leaves an existing
#' file untouched.
#'
#' With `force = FALSE`, promises are saved unevaluated. Those that refer
#' to `envir` are evaluated in the environment they are loaded into.
#'
#' rws records the function of an active binding without calling it, with
#' one exception. When R serializes compiled code or the private state of
#' an ALTREP object, it checks whether each environment it encounters is a
#' namespace before calling the rws serialization hook. This check can
#' call an active binding named `.__NAMESPACE__.` or an active `spec`
#' binding in the environment that `.__NAMESPACE__.` refers to.
#'
#' @section Locked bindings:
#' Locked bindings stay locked. So that a file can be loaded a second
#' time, `rws_load()` can replace a locked binding in an unlocked
#' environment if the saved binding is also locked and the two are of the
#' same kind, both active or both ordinary. This includes a lock set by
#' the caller. The replacement is locked again immediately. An unlocked
#' binding in the file cannot replace a locked binding in `envir`.
#'
#' @section Binding cells and duplicate names:
#' Saved as an object, a plain evaluation frame keeps its binding cells,
#' including unnamed cells and attributes on the cells. Saved as a
#' workspace, `envir` supplies named bindings only: a cell without a name
#' is an error, and cell attributes are omitted.
#' If a name to load is already bound more than once in `envir`,
#' `rws_load()` stops without assigning anything.
#'
#' @section Class-specific serialization:
#' A wrapper has two methods. `wrap` converts an object to data that
#' rws can save. `unwrap` rebuilds the object on read. Without a wrapper,
#' external pointers come back as null pointers. Packages can declare
#' wrappers for their classes. See [rws_wrappers] to supply your own.
#'
#' By default, rws wraps terra rasters, vectors, extents, raster
#' datasets and collections when the terra namespace is loaded. Save
#' raster layer units and custom R attributes separately if you need
#' them, as terra can omit them when packing the raster.
#'
#' Set `wrap = FALSE` to skip all wrappers for one write, including
#' built-in wrappers. This can lose data behind external pointers.
#' Objects written this way are read back without calling `unwrap`.
#'
#' Set `unwrap = FALSE` to inspect the values returned by `wrap`, including
#' nested values. rws skips method lookup without warning. If R needs
#' the original object, for example as a function's enclosing environment,
#' the read stops before assigning any workspace bindings.
#'
#' Even with `unwrap = FALSE`, reading other parts of the data can load
#' packages and run code. Only read files and raw vectors you trust.
#'
#' @section When a wrapper fails:
#' * If `wrap` fails, `rws_save()` saves the object without its wrapper.
#'   Data behind an external pointer can be lost. Fix the problem and
#'   save again while you still have the original object.
#' * If `unwrap` is missing or fails, `rws_load()` usually leaves the
#'   object wrapped. You get the value returned by `wrap`. Keep the
#'   original file. Saving again writes the packed value as an ordinary
#'   object. Once the method is available, reload the original file or
#'   call the method yourself, for example with `terra::unwrap()`.
#'
#' In both cases rws warns after saving the file or assigning the
#' bindings. The warning names the variable and the object's class.
#' With `options(warn = 2)`, the warning becomes an error after the
#' save or load has taken effect.
#'
#' The single-object functions [rws_write()], [rws_read()],
#' [rws_serialize()] and [rws_unserialize()] stop on wrapper errors.
#'
#' If one wrapped object contains another, `rws_load()` tries to unwrap
#' each object independently. If the inner method fails, the outer
#' `unwrap` receives the inner object in its packed form. If the outer
#' method also fails, both objects stay packed and rws warns about each.
#'
#' Some parts of a workspace require the original object. These include
#' the environment of a function or promise, the parent of an environment,
#' the function of an active binding, a function's formal arguments and
#' references that R's own serializer writes for compiled code and some
#' ALTREP vectors. If rws cannot unwrap such an object, `rws_load()`
#' stops before assigning any bindings. The error names the variable
#' and class. Once the wrapper works, reload the original file.
#'
#' @section What is not kept:
#' R's own serialization writes compiled code. A vector inside the code is
#' not shared with the rest of the file, and a vector that occurs in the
#' code several times is written each time, as [serialize()] writes it.
#'
#' A list and a copy of it with other attributes share their elements, in R
#' and in a file. The exception is a cycle, where one of the two is reached
#' from inside the other. An element that nothing else refers to can then
#' be written once for each list, and the two lists come back with equal
#' elements that they do not share. If the list holds an environment that
#' holds the copy, this affects only the elements before the environment.
#' If the copy holds an environment that holds the list, it affects all of
#' them. Environments stay shared, and so do elements that something else
#' refers to as well.
#'
#' A vector and a copy of it with other attributes share their data in the
#' same way. If the vector is itself one of the copy's attributes, or is
#' held by one, its data can be written once for each of the two, which
#' then come back with equal data that they do not share.
#'
#' R keeps sixteen flag bits in every object, and [serialize()] writes
#' nearly all of them as they are. rws writes the ones that R gives a
#' meaning, such as the S4 bit, a locked or active binding and the state
#' of a promise. Any other bit, which only C code can have set, is not
#' kept.
#'
#' R's serialization writes the global environment, and any other that R
#' knows by name, as that name. Suppose `envir` is such an environment and
#' compiled code contains a function whose environment is `envir`, rather
#' than the name of a function. Written that way, the code would refer to
#' the environment of that name wherever it is loaded, not to the
#' environment it is loaded into. For the body of a function or the code
#' of a promise, rws therefore writes the expression that the code was
#' compiled from, and R compiles it again when it is used. Compiled code
#' that is a value, such as the result of `compiler::compile()`, stays
#' compiled and keeps referring to the environment of that name.
#'
#' Every environment but the empty one has an enclosing environment, and
#' every closure and unevaluated promise has an environment to be
#' evaluated in. R makes no such object without one, but the C code of a
#' package can, by allocating the object and leaving `NULL` there. That
#' object is not a valid one: R fails when it looks for a variable beyond
#' it. It is saved with an environment in place of the `NULL`, the one
#' that [unserialize()] would put there. For the parent of an environment
#' that is the empty environment, or the base environment before R 4.5,
#' and for a closure or a promise it is the base environment.
#'
#' The reader gives an environment a hash table sized for its bindings if
#' the saved table has a single chain or is larger than its share of a
#' per-stream allowance. The allowance is at least a million chains, or
#' the file's size if larger, shared across all hashed environments in
#' the stream.
#'
#' @section If loading fails:
#' `rws_load()` reads the whole file before it assigns anything to
#' `envir`, and then checks that it can assign every binding. If reading
#' or a check fails, `envir` is left as it was. Reading can still load
#' packages and run wrapper methods. The methods see `envir` as it was
#' before the load, and rws cannot undo their side effects. See
#' "When a wrapper fails" above.
#'
#' After the checks, two things can still stop the assignments partway
#' and leave the bindings assigned before the error. One is running out
#' of memory. The other is specific to R 3.6, where rws calls `rm()` to
#' remove a binding that one of the other kind (active or ordinary) is to
#' replace. R code run by that call can change `envir` so that a later
#' binding can no longer be assigned.
#'
#' @section Errors:
#' Every error that rws signals has the class `rws_error`, so
#' `tryCatch(rws_load(file), rws_error = ...)` handles a load that rws
#' could not complete. Four kinds of failure have a class of their own
#' ahead of that one:
#'
#' * `rws_corrupt_error`: the input is not a file or raw vector that rws
#'   wrote, or is not all of one. This covers a file that was cut short,
#'   a file that does not match its checksum and contents that do not
#'   decode.
#' * `rws_unsupported_error`: the input needs something that this version
#'   of rws, this platform or the running version of R does not have, such
#'   as a newer format.
#' * `rws_io_error`: a file could not be opened, read, written or put in
#'   place.
#' * `rws_memory_error`: rws could not allocate memory. See "Running out
#'   of memory" below.
#'
#' Tell failures apart by these classes rather than by the messages, whose
#' wording can change. A later release can add classes, and can give one
#' to an error that has only `rws_error` now.
#'
#' Errors that rws does not signal itself keep their own classes. These
#' are the errors of R code that rws runs, such as a wrapper or a promise,
#' and R's own, such as when R cannot allocate memory. An argument that
#' is not what the function takes, such as a `file` that is not a string or
#' a `compress` that names no mode, is an ordinary error and need not be an
#' `rws_error`.
#'
#' @section Replacing files:
#' `rws_save()` and `rws_write()` create a temporary file in the
#' destination directory and rename it into place. The directory must
#' be writable and, on POSIX, readable for the durability sync. If the file
#' has other hard links, those names still refer to the old file.
#' A save that fails or is interrupted before replacement leaves the
#' existing file untouched.
#'
#' While it writes, a compressed save checks for an interrupt, such as
#' Ctrl-C, without running R's event handlers. An uncompressed save does
#' not check. Three kinds of interrupt therefore usually take effect only
#' once the new file is in place: one that a front end records only
#' through those handlers, as Rgui does for its Stop button; a limit set
#' with [setTimeLimit()]; and any interrupt during an uncompressed save.
#' A save that finds an interrupt cannot be resumed: a handler that
#' invokes the `resume` restart gets an error. One that comes while a
#' wrapper method or other R code runs is that code's to resume.
#'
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
#' place. A wrapper's `wrap` method can then run twice.
#' `rws_serialize()` does not start again. Zstandard can also lack
#' memory for a block, which is then stored as it is, without a warning.
#'
#' An error from R's own allocations, such as reaching [mem.maxVSize()],
#' ends the save. All modes need memory for each distinct string and
#' shared object, so a workspace with millions of them can still fail to
#' save. The existing file is then left untouched.
#'
#' @section Format compatibility:
#' There is no guarantee yet that later releases of rws can read files
#' and raw vectors written by this one. Objects that rely on R's own
#' serialization, packages or wrappers also require compatible versions
#' of those dependencies.
#'
#' This build reads and writes only format 2, even with compression off,
#' and rejects other format versions. Development builds wrote format 1,
#' earlier builds of rws 0.3.0 among them: load those files with the build
#' that wrote them. The reader checks the header before
#' restoring any workspace bindings. An older reader can reject a newer
#' format or an unknown required feature. Writers may change compression
#' choices and produce different bytes for the same object.
#'
#' A file or raw vector must contain exactly one stream. Each stream ends
#' with a 64-bit checksum (XXH64) of all of its bytes. Readers reject
#' trailing bytes, including a second stream, and a stream whose
#' checksum does not match. A raw vector is checked before anything in
#' it is decoded. A file is hashed as it is read and checked at the end,
#' before `rws_load()` assigns any bindings, so a damaged file can fail
#' to decode first. It is checked earlier, by reading the rest of it twice,
#' before other code gets to work on what it holds: before an `unwrap`
#' method runs, before a package is loaded or attached, and before R's own
#' reader is given compiled code or anything else that R's serialization
#' wrote. That is also done before allocating a vector several times larger
#' than the file. The checksum detects accidental damage, such as an
#' interrupted copy, not deliberate changes.
#'
#' rws runs only on little-endian platforms. Some compressed numeric
#' vectors require IEEE 754 double-precision arithmetic with rounding
#' to nearest: a build that evaluates expressions in extended precision
#' does not write them and cannot read them. Use `compress = FALSE` to
#' exchange files with such a build.
#'
#' @section Compression:
#' All modes are lossless. Choose how much work to spend reducing the
#' size of a file or raw vector.
#'
#' * `"none"` (`FALSE`) writes uncompressed data.
#' * `"fast"` uses Zstandard, numeric packing and byte shuffling. It
#'   reuses successful choices on similar blocks and samples vectors
#'   to find repeated data and transposed matrices. It looks for
#'   selections of rows or columns from an earlier matrix. It skips
#'   extra passes to handle outliers or split blocks.
#' * `"balanced"` (`TRUE`, the default) also checks whether setting aside
#'   outliers or splitting a block into smaller ranges can save space. It
#'   samples numeric blocks to decide when to try storing differences
#'   between successive integers or aligning packed values to whole bytes.
#'   It looks for doubles produced by multiplying integers by a common
#'   factor or dividing by a small integer. It also looks for doubles that
#'   are all single-precision floats, as read from netCDF files and
#'   rasters, which it can store as 32-bit floats. For an array of such
#'   floats, it samples whether a later dimension changes less than the
#'   first, and stores the differences along it if so. It tries grouping
#'   short numeric vectors in lists of records. It looks for columns
#'   derived from earlier columns, rows shared by data frames and vectors
#'   of a linear model that a reader can compute from the rest of it. On
#'   long columns it samples values to decide when to try predictions from
#'   nearby values or earlier columns.
#' * `"compact"` compares encodings on each numeric block and tries
#'   additional methods, including linear prediction from earlier columns,
#'   larger string dictionaries and a more thorough search for repeated data.
#'   It can take much longer to write and use more memory when writing
#'   and reading.
#'
#' The extra searches can cost time even when they save no space. Savings
#' depend on the data. The modes use Zstandard level 1. For eligible text
#' and metadata, `"compact"` can also try level 6 with or without a text
#' prefix. It keeps the smaller result.
#'
#' All three compressed modes can store the data of two independent
#' vectors once if their types and bytes match. The vectors remain
#' independent after loading, each with its own attributes. This search
#' and the transpose search share up to 16 MiB of history. Repeated
#' references to the same object still share it.
#'
#' For tall integer and double matrices, balanced and compact modes can
#' store sorted rows and an index that restores the original order. This
#' can save space in fitted models. Comparing the two layouts takes extra
#' time even when the ordinary layout wins. Balanced mode skips sorting if
#' the ordinary blocks use less than two bits per value.
#' For the QR matrix of a linear model, both modes can instead store the
#' predictors it was computed from and repeat the computation when
#' reading. Finding the steps of the computation can take many times as
#' long as the computation did, which is seconds for a large weighted fit
#' or `glm()` fit with many columns. Interrupting the save ends the search.
#'
#' Some searches keep a history of earlier columns, which takes memory.
#' With the balanced defaults, numeric prediction can use up to 4 MiB of
#' column history when writing and 20 MiB when reading.
#' In compact mode, the limit of 40 MiB for writing or reading
#' already includes this history. In both modes, numeric prediction
#' can use up to 64 MiB more for columns of more than 524,288 rows,
#' and derived columns
#' and selections can use another 72 MiB, or up to 152 MiB when
#' loading a file that refers beyond the first 24 MiB of a vector.
#' In fast mode, selections can use up to 48 MiB, or 128 MiB when loading
#' such a file.
#' Selections of the rows of an earlier data frame have a history of
#' their own in balanced and compact modes: up to 256 MiB of whole numeric
#' columns, and the addresses of up to 16,777,216 strings, which take
#' 128 MiB. A column in both histories is copied once.
#' rws copies this extra history and the history of repeated and transposed
#' vectors only when other code could change them. A save copies them before
#' it runs other code, such as a [wrapper][rws_wrappers] or a method of
#' a package's ALTREP class. A load copies them from
#' where it first gives something it has read to other code, such as
#' an `unwrap` method or R's own unserialization of an object that refers
#' to others, as a compiled function can.
#'
#' Compact mode can also code a column of a data frame from the columns
#' before it, and a vector of another list or of an environment from those
#' written before it. The history of these vectors has a budget of 256 MiB for
#' context IDs, counting four bytes per row. A load can keep up to
#' 512 MiB of double vectors alive because each double takes eight bytes.
#' These can include temporary vectors used to reconstruct strings of
#' digits.
#'
#' Both saving and loading copy these columns as above. Both also copy
#' the numbers that stand for the strings of a column and make a key
#' from a double vector once a later column is coded from it. A save
#' also copies the key of a vector stored as a repeat of an earlier one.
#'
#' Readers detect compression automatically. Using `"none"` avoids
#' features such as packed ratios and matrix row dictionaries. Repeated
#' names, unnamed cells, attributes on binding cells and interrupted
#' promises can still require features that an older reader lacks.
#'
#' @param file The path of the file to write or read.
#'   On Windows, non-ASCII paths require R's native encoding to match
#'   the code page used by the Windows file APIs.
#' @param envir The environment to save or load into, `globalenv()` by
#'   default. Inside a function, pass `envir = environment()` to save or
#'   load the current call's bindings, which is where base R's [load()]
#'   puts them by default. To avoid replacing existing variables, load
#'   into a new environment. User-defined database environments cannot
#'   be saved or loaded into.
#' @param compress One of `"none"` (`FALSE`), `"fast"`, `"balanced"` (`TRUE`)
#'   or `"compact"`. See Compression for the trade-offs.
#' @param force Whether to evaluate the promises bound in `envir` before
#'   saving them. See Promises and active bindings.
#' @param wrap Whether to call class-specific `wrap` methods when writing.
#'   See Class-specific serialization.
#' @param unwrap Whether to call `unwrap` methods when reading. Set to
#'   `FALSE` to leave wrapped objects in their packed form.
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
rws_save <- function(
  file = "workspace.rws",
  envir = globalenv(),
  compress = TRUE,
  force = TRUE,
  wrap = TRUE
) {
  invisible(.Call(r_rws_save, envir, rws_path(file), compress, force, wrap))
}

#' @rdname rws_save
#' @export
rws_load <- function(file = "workspace.rws", envir = globalenv(), unwrap = TRUE) {
  invisible(.Call(r_rws_load, rws_path(file), envir, unwrap))
}

#' Write and read a single object
#'
#' `rws_write()` and `rws_read()` store one object in a file, and
#' `rws_serialize()` and `rws_unserialize()` convert between an object and a
#' raw vector. Sharing within the object is preserved, as it is for
#' [rws_save()].
#'
#' By default, all four stop with an error if a wrapper fails or a required
#' method is missing, even for an object nested inside a list. See
#' [rws_save()] for how workspace saves and loads handle wrapper failures.
#'
#' @param x An R object.
#' @param file The path of the file to write or read.
#'   On Windows, non-ASCII paths require R's native encoding to match
#'   the code page used by the Windows file APIs.
#' @param bytes A raw vector produced by `rws_serialize()`.
#' @inheritParams rws_save
#' @inheritSection rws_save Class-specific serialization
#' @inheritSection rws_save Errors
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
rws_write <- function(x, file, compress = TRUE, wrap = TRUE) {
  invisible(.Call(r_rws_write, x, rws_path(file), compress, wrap))
}

#' @rdname rws_write
#' @export
rws_read <- function(file, unwrap = TRUE) {
  .Call(r_rws_read, rws_path(file), unwrap)
}

#' @rdname rws_write
#' @export
rws_serialize <- function(x, compress = TRUE, wrap = TRUE) {
  .Call(r_rws_serialize, x, compress, wrap)
}

#' @rdname rws_write
#' @export
rws_unserialize <- function(bytes, unwrap = TRUE) {
  .Call(r_rws_unserialize, bytes, unwrap)
}

#' Describe a file without loading it
#'
#' `rws_info()` reports what the header of a file says about it: what the
#' file holds and how it was written. The file is one written by
#' [rws_save()] or [rws_write()].
#'
#' Only the start of the file is read. `rws_info()` restores no objects,
#' loads no packages and runs no code. It also does not check the rest of
#' the file: a file that was damaged or cut short after its header is
#' described as if it were whole, and fails when it is loaded.
#'
#' The result depends on the file alone, not on what this version of rws
#' can read. A file that requires a feature this version lacks, as one
#' written by a later version can, is described like any other, and fails
#' when it is loaded.
#'
#' A file that rws did not write is an `rws_corrupt_error`. A file in a
#' format version whose header this version of rws does not know is an
#' `rws_unsupported_error`, which names the version. See "Errors" in
#' [rws_save()].
#'
#' @param file The path of the file to describe.
#'   On Windows, non-ASCII paths require R's native encoding to match
#'   the code page used by the Windows file APIs.
#'
#' @return A list with these elements:
#' \describe{
#'   \item{`content`}{`"workspace"` for a file written by [rws_save()], or
#'     `"object"` for one written by [rws_write()].}
#'   \item{`format`}{The version of the file format, an integer.}
#'   \item{`compressed`}{Whether the file was written with compression.
#'     The file does not record which mode.}
#'   \item{`rws_version`}{The version of rws that wrote the file, of the
#'     class that [packageVersion()] returns.}
#'   \item{`r_version`}{The version of R that wrote the file, of the class
#'     that [getRversion()] returns.}
#'   \item{`encoding`}{The name of the native encoding of the session that
#'     wrote the file, or `NA` if the file does not record one.}
#' }
#'
#' @seealso "Format compatibility" in [rws_save()].
#'
#' @examples
#' file <- tempfile(fileext = ".rws")
#' rws_write(mtcars, file)
#'
#' info <- rws_info(file)
#' info$content
#' info$r_version >= "4.0.0"
#' unlink(file)
#'
#' @export
rws_info <- function(file = "workspace.rws") {
  info <- .Call(r_rws_info, rws_path(file))
  info$rws_version <- package_version(paste(info$rws_version, collapse = "."))
  info$r_version <- R_system_version(paste(info$r_version, collapse = "."))
  info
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
    if (is.na(native) || !identical(charToRaw(iconv(native, to = encoding)), charToRaw(file))) {
      message <- "'file' cannot be represented in the native encoding"
      stop(errorCondition(message, class = "rws_error", call = sys.call()))
    }
    file <- native
  }

  path.expand(file)
}

#' @useDynLib rws, .registration = TRUE
NULL
