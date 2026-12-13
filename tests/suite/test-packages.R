# Objects as other packages make them. One of them holds more kinds of
# things at once than a test written for one kind does: classes from a
# namespace, environments that close over data, compiled code, external
# pointers with data kept in their tags.
#
# This file is not part of the built package (see .Rbuildignore), since the
# packages it needs are more than a check of this one should have to
# install. Each test is skipped where its packages are missing; the
# 'packages' workflow installs all of them and fails on a skip.

test_that("model fits from stats round-trip", {
  fits <- list(
    lm = lm(mpg ~ wt + factor(cyl), data = mtcars),
    glm = glm(am ~ wt, data = mtcars, family = binomial),
    nls = nls(mpg ~ a * exp(b * wt), data = mtcars, start = list(a = 40, b = -0.3)),
    loess = loess(mpg ~ wt, data = mtcars),
    aov = aov(mpg ~ factor(cyl), data = mtcars),
    arima = arima(lh, order = c(1, 0, 0)),
    prcomp = prcomp(mtcars, scale. = TRUE)
  )

  for (name in names(fits))
    expect_kept(fits[[name]])

  newdata <- data.frame(wt = c(2, 3, 4), cyl = c(4, 6, 8))
  for (name in c("lm", "glm", "nls", "loess")) {
    out <- roundtrip(fits[[name]])
    expect_identical(predict(out, newdata), predict(fits[[name]], newdata))
  }
})

test_that("model fits from the recommended packages round-trip", {
  skip_if_not_installed("mgcv")
  skip_if_not_installed("nlme")
  skip_if_not_installed("survival")

  gam <- mgcv::gam(mpg ~ s(wt) + cyl, data = mtcars)
  expect_kept(gam)
  newdata <- data.frame(wt = c(2, 3, 4), cyl = c(4, 6, 8))
  expect_identical(predict(roundtrip(gam), newdata), predict(gam, newdata))

  lme <- nlme::lme(distance ~ age, random = ~ 1 | Subject, data = nlme::Orthodont)
  expect_kept(lme)
  expect_identical(nlme::fixef(roundtrip(lme)), nlme::fixef(lme))

  cox <- survival::coxph(survival::Surv(time, status) ~ age + sex, data = survival::lung)
  expect_kept(cox)
  expect_kept(survival::survfit(cox))
})

test_that("mixed models round-trip, and rebuild what they kept in C++", {
  skip_if_not_installed("lme4")

  fit <- lme4::lmer(Reaction ~ Days + (Days | Subject), data = lme4::sleepstudy)
  expect_kept(fit)

  # the fit holds external pointers to C++ objects, which come back null and
  # which lme4 makes again from the fields beside them
  out <- roundtrip(fit)
  expect_true(methods::validObject(out))
  expect_identical(lme4::fixef(out), lme4::fixef(fit))
  newdata <- data.frame(Days = c(1, 5), Subject = c("308", "309"))
  expect_identical(predict(out, newdata), predict(fit, newdata))
})

test_that("penalized regressions and random forests round-trip", {
  skip_if_not_installed("glmnet")
  skip_if_not_installed("ranger")

  x <- as.matrix(mtcars[, -1])
  net <- glmnet::glmnet(x, mtcars$mpg)
  expect_kept(net)
  expect_identical(predict(roundtrip(net), x[1:3, ], s = 0.5), predict(net, x[1:3, ], s = 0.5))

  forest <- ranger::ranger(mpg ~ ., data = mtcars, num.trees = 20, seed = 1)
  expect_kept(forest)
  expect_identical(
    predict(roundtrip(forest), mtcars[1:3, ])$predictions,
    predict(forest, mtcars[1:3, ])$predictions
  )
})

test_that("ggplot2 plots round-trip, and still build", {
  skip_if_not_installed("ggplot2")

  plot <- ggplot2::ggplot(mtcars, ggplot2::aes(mpg, wt)) +
    ggplot2::geom_point(ggplot2::aes(colour = factor(cyl))) +
    ggplot2::geom_smooth(method = "lm", formula = y ~ x) +
    ggplot2::facet_wrap(~am) +
    ggplot2::scale_x_log10() +
    ggplot2::theme_minimal()

  expect_kept(plot)

  built <- ggplot2::ggplot_build(plot)
  expect_kept(built)

  # what is drawn, layer by layer: computed again from the plot that was read
  out <- roundtrip(plot)
  for (i in seq_along(plot$layers))
    expect_identical(ggplot2::layer_data(out, i), ggplot2::layer_data(plot, i))
})

test_that("the data frames of other packages round-trip", {
  skip_if_not_installed("tibble")
  skip_if_not_installed("dplyr")
  skip_if_not_installed("data.table")

  tbl <- tibble::tibble(a = 1:5, b = letters[1:5], c = list(1, "a", TRUE, NULL, 2i))
  expect_kept(tbl)

  grouped <- dplyr::group_by(tibble::as_tibble(mtcars), cyl, gear)
  expect_kept(grouped)
  expect_identical(dplyr::summarise(roundtrip(grouped), n = dplyr::n()), dplyr::summarise(grouped, n = dplyr::n()))

  # holds an external pointer to itself, and an index as an attribute
  dt <- data.table::data.table(a = 5:1, b = letters[1:5], key = "a")
  expect_kept(dt)

  out <- roundtrip(dt)
  expect_identical(data.table::key(out), "a")
  expect_identical(out[data.table::J(3L), b], "c")
})

test_that("vectors of classes from other packages round-trip", {
  skip_if_not_installed("lubridate")
  skip_if_not_installed("bit64")
  skip_if_not_installed("vctrs")

  expect_kept(lubridate::ymd_hms("2024-01-01 12:00:00", tz = "America/Vancouver") + lubridate::days(0:3))
  expect_kept(lubridate::interval(lubridate::ymd("2024-01-01"), lubridate::ymd("2024-03-01")))
  expect_kept(lubridate::period(3, "months"))
  expect_kept(bit64::as.integer64(2)^60 + bit64::as.integer64(1:3))
  expect_kept(vctrs::new_rcrd(list(x = 1:3, y = letters[1:3]), class = "rws_test_rcrd"))
  expect_kept(vctrs::list_of(1:2, 3L))
})

test_that("time series round-trip", {
  skip_if_not_installed("zoo")
  skip_if_not_installed("xts")

  expect_kept(zoo::zoo(c(1.5, 2.5, 3.5), as.Date("2024-01-01") + 0:2))
  expect_kept(xts::xts(matrix(1:10, 5), as.POSIXct("2024-01-01", tz = "UTC") + 0:4))
  expect_kept(ts(1:24, start = c(2020, 1), frequency = 12))
})

test_that("Matrix classes round-trip", {
  skip_if_not_installed("Matrix")

  set.seed(1)
  sparse <- Matrix::rsparsematrix(50, 50, 0.1)
  objects <- list(
    sparse,
    Matrix::Matrix(diag(3)),
    Matrix::Diagonal(4, x = 1:4),
    methods::as(sparse, "TsparseMatrix"),
    Matrix::crossprod(sparse),
    Matrix::lu(sparse + Matrix::Diagonal(50, 10)),
    Matrix::sparseVector(c(1, 2), c(3, 7), 10)
  )

  for (object in objects) {
    expect_kept(object)
    expect_true(methods::validObject(roundtrip(object), complete = TRUE))
  }

  expect_identical(roundtrip(sparse) %*% rep(1, 50), sparse %*% rep(1, 50))
})

test_that("R6 and S7 objects from classes with parents round-trip", {
  skip_if_not_installed("R6")
  skip_if_not_installed("S7")

  Base <- R6::R6Class(
    "RwsTestBase",
    public = list(n = 0, add = function() { self$n <- self$n + 1; invisible(self) }),
    active = list(double = function() self$n * 2),
    private = list(secret = "kept")
  )
  Child <- R6::R6Class(
    "RwsTestChild",
    inherit = Base,
    public = list(add = function() { super$add(); super$add() }, reveal = function() private$secret)
  )

  out <- roundtrip(Child$new()$add())
  expect_identical(out$n, 2)
  expect_identical(out$add()$double, 8)
  expect_identical(out$reveal(), "kept")

  Shape <- S7::new_class("RwsTestShape", properties = list(name = S7::class_character))
  Circle <- S7::new_class(
    "RwsTestCircle",
    parent = Shape,
    properties = list(
      r = S7::class_double,
      area = S7::new_property(S7::class_double, getter = function(self) pi * self@r^2)
    ),
    validator = function(self) if (self@r < 0) "@r must not be negative"
  )

  circle <- Circle(name = "c", r = 2)
  expect_kept(circle)

  out <- roundtrip(list(Circle, circle))
  expect_true(S7::S7_inherits(out[[2]], out[[1]]))
  expect_identical(out[[2]]@area, circle@area)
  expect_error(out[[1]](name = "c", r = -1), "must not be negative")
})

test_that("graphs round-trip, and are rebuilt from what they kept", {
  skip_if_not_installed("igraph")

  graph <- igraph::make_ring(10)
  igraph::V(graph)$name <- letters[1:10]
  igraph::E(graph)$weight <- seq_len(igraph::ecount(graph))
  expect_kept(graph)

  # the graph itself is behind an external pointer, which comes back null
  out <- roundtrip(graph)
  expect_identical(igraph::vcount(out), 10)
  expect_identical(igraph::degree(out), igraph::degree(graph))
  expect_identical(igraph::distances(out, "a", "f"), igraph::distances(graph, "a", "f"))
  expect_true(igraph::identical_graphs(out, graph))
})

test_that("xml2 documents, nodes and node sets are usable after loading", {
  skip_if_not_installed("xml2")

  doc <- xml2::read_xml("<a><b>one</b><b>two</b></a>")
  nodes <- xml2::xml_find_all(doc, "/a/b")
  node <- nodes[[1]]
  empty <- xml2::xml_find_all(doc, "/a/c")
  for (compress in c(FALSE, TRUE)) {
    bytes <- rws_serialize(list(doc, node, nodes, empty, doc), compress)
    out <- rws_unserialize(bytes)
    expect_true(same_object(out[[1]], out[[5]]))
    expect_identical(xml2::xml_text(xml2::xml_find_first(out[[1]], "/a/b[2]")), "two")
    expect_s3_class(out[[2]], "xml_node")
    expect_identical(xml2::xml_text(out[[2]]), "one")
    expect_s3_class(out[[3]], "xml_nodeset")
    expect_identical(xml2::xml_text(out[[3]]), c("one", "two"))
    expect_true(same_object(out[[2]], out[[3]][[1]]))
    xml2::xml_set_text(out[[2]], "changed")
    expect_identical(xml2::xml_text(out[[3]]), c("changed", "two"))
    expect_s3_class(out[[4]], "xml_nodeset")
    expect_length(out[[4]], 0L)
  }
})

test_that("xml2 nodes still belong to the document saved with them", {
  skip_if_not_installed("xml2")

  for (reverse in c(FALSE, TRUE)) {
    doc <- xml2::read_xml("<r><a>first</a><a>second</a></r>")
    nodes <- xml2::xml_find_all(doc, "//a")
    x <- list(doc, nodes[[2]], nodes)
    out <- if (reverse) rev(roundtrip(rev(x))) else roundtrip(x)
    xml2::xml_set_text(out[[2]], "changed")
    expect_identical(xml2::xml_text(out[[3]]), c("first", "changed"))
    expect_identical(xml2::xml_text(out[[1]]), "firstchanged")
    xml2::xml_set_text(xml2::xml_child(out[[1]], 1), "new")
    expect_identical(xml2::xml_text(out[[3]]), c("new", "changed"))
    expect_identical(xml2::xml_text(doc), "firstsecond")
  }
})

test_that("xml2 sharing distinguishes documents and handles namespaces and detached nodes", {
  skip_if_not_installed("xml2")

  text <- '<r xmlns:q="urn:one"><q:a/><q:a xmlns:q="urn:two" id="z">x</q:a></r>'
  doc <- xml2::read_xml(text)
  other <- xml2::read_xml(text)
  node <- xml2::xml_child(doc, 2)
  attr <- xml2::xml_find_first(node, "@id")
  out <- roundtrip(list(node, other, doc, attr, doc$doc))
  xml2::xml_set_text(out[[1]], "changed")
  expect_identical(xml2::xml_text(out[[2]]), "x")
  expect_identical(xml2::xml_text(out[[3]]), "changed")
  xml2::xml_set_attr(out[[1]], "id", "new")
  expect_identical(xml2::xml_text(out[[4]]), "new")
  expect_identical(attributes(out[[5]]), attributes(doc$doc))

  detached <- xml2::xml_child(doc, 1)
  xml2::xml_remove(detached)
  out <- roundtrip(list(doc, detached))
  expect_identical(xml2::xml_text(out[[2]]), "")
})

test_that("xml2 text and comment nodes stay attached to their parent", {
  skip_if_not_installed("xml2")

  for (reverse in c(FALSE, TRUE)) {
    doc <- xml2::read_xml("<r><p>before<!--note--></p></r>")
    nodes <- xml2::xml_contents(xml2::xml_child(doc))
    x <- list(doc, nodes[[1]], nodes[[2]])
    out <- if (reverse) rev(roundtrip(rev(x))) else roundtrip(x)
    parent <- xml2::xml_child(out[[1]])
    expect_identical(xml2::xml_parent(out[[2]]), parent)
    expect_identical(xml2::xml_parent(out[[3]]), parent)
    xml2::xml_set_text(out[[2]], "after")
    xml2::xml_set_text(out[[3]], "edited")
    text <- xml2::xml_text(xml2::xml_contents(parent))
    expect_identical(text[[1]], "after")
    expect_true(grepl("edited", text[[2]], fixed = TRUE))
  }
})

test_that("xml2 positions survive coalescing adjacent text", {
  skip_if_not_installed("xml2")

  for (reverse in c(FALSE, TRUE)) {
    doc <- xml2::read_xml("<r>one<cut/>two<a>A</a><a>B</a></r>")
    xml2::xml_remove(xml2::xml_child(doc, 1))
    x <- list(doc, xml2::xml_child(doc, 1), xml2::xml_contents(doc)[[1]])
    out <- if (reverse) rev(roundtrip(rev(x))) else roundtrip(x)
    expect_identical(xml2::xml_text(out[[3]]), xml2::xml_text(x[[3]]))
    expect_identical(xml2::xml_text(out[[2]]), "A")
    xml2::xml_set_text(out[[2]], "new")
    expect_identical(xml2::xml_text(out[[1]]), "onetwonewB")
  }
})

test_that("a nested read keeps the outer xml2 node linked to its own document", {
  skip_if_not_installed("xml2")

  inner <- xml2::read_xml("<r><a>inside</a></r>")
  bytes <- rws_serialize(list(xml2::xml_child(inner), inner))
  rws_register_wrapper("xml_box", function(x) x[[1]], function(node) {
    inside <- rws_unserialize(bytes)
    list(node, inside)
  })
  on.exit(rws_unregister_wrapper("xml_box"))

  for (reverse in c(FALSE, TRUE)) {
    doc <- xml2::read_xml("<r><a>outside</a></r>")
    box <- structure(list(xml2::xml_child(doc)), class = "xml_box")
    x <- list(doc, box)
    out <- if (reverse) rev(roundtrip(rev(x))) else roundtrip(x)
    inside <- out[[2]][[2]]
    xml2::xml_set_text(inside[[1]], "inner")
    expect_identical(xml2::xml_text(out[[1]]), "outside")
    xml2::xml_set_text(out[[2]][[1]], "outer")
    expect_identical(xml2::xml_text(out[[1]]), "outer")
    expect_identical(xml2::xml_text(inside[[2]]), "inner")
  }
})

test_that("the xml2 owner index grows without combining identical documents", {
  skip_if_not_installed("xml2")

  docs <- lapply(seq_len(32L), function(i) xml2::read_xml("<r><a/></r>"))
  out <- roundtrip(list(lapply(docs, xml2::xml_child), docs))
  for (i in seq_along(docs))
    xml2::xml_set_text(out[[1]][[i]], as.character(i))
  expect_identical(vapply(out[[2]], xml2::xml_text, ""), as.character(seq_along(docs)))
})

test_that("wide xml2 node sets keep their positions without saving unrelated siblings", {
  skip_if_not_installed("xml2")

  text <- paste0("<r>", strrep("<a/>", 1000L), "<other>private</other></r>")
  doc <- xml2::read_xml(text)
  nodes <- xml2::xml_find_all(doc, "//a")
  out <- roundtrip(list(nodes, doc))
  xml2::xml_set_text(out[[1]][[999]], "here")
  expect_identical(xml2::xml_text(xml2::xml_child(out[[2]], 999)), "here")
  expect_identical(xml2::xml_text(xml2::xml_child(out[[2]], 1000)), "")
  alone <- roundtrip(nodes[[1]])
  expect_length(xml2::xml_find_all(alone, "//other"), 0L)
})

test_that("xml2 preserves whitespace between elements without adding indentation", {
  skip_if_not_installed("xml2")

  for (gap in c(" ", "", "\n  ")) {
    text <- paste0("<r><b>left</b>", gap, "<i>right</i></r>")
    doc <- xml2::read_xml(text, options = character())
    contents <- xml2::xml_text(xml2::xml_contents(doc))
    nodes <- xml2::xml_find_all(doc, "/r")
    for (compress in c(FALSE, TRUE)) {
      out <- rws_unserialize(rws_serialize(list(doc, nodes), compress))
      alone <- rws_unserialize(rws_serialize(nodes, compress))
      for (x in list(out[[1]], out[[2]][[1]], alone[[1]])) {
        expect_identical(xml2::xml_text(x), paste0("left", gap, "right"))
        expect_identical(xml2::xml_text(xml2::xml_contents(x)), contents)
      }
    }
  }
})

test_that("xml2 still discards indentation inserted by older writers", {
  skip_if_not_installed("xml2")

  doc <- xml2::read_xml("<r><b>left</b><i>right</i></r>")
  old <- xml2::xml_serialize(doc, NULL)
  out <- rws:::unwrap_xml(old)
  expect_identical(xml2::xml_text(out), "leftright")
  expect_length(xml2::xml_contents(out), 2L)
})

test_that("xml2 document nodes selected by XPath round-trip", {
  skip_if_not_installed("xml2")

  for (doc in list(
    xml2::read_xml("<r><b>left</b> <i>right</i></r>", options = character()),
    xml2::read_html("<p>one</p>")
  )) {
    node <- xml2::xml_find_first(doc, "/")
    nodes <- xml2::xml_find_all(doc, "/")
    for (x in list(node, xml2::xml_parent(xml2::xml_root(doc)), nodes)) {
      out <- roundtrip(x)
      expect_identical(class(out), class(x))
      expect_identical(xml2::xml_type(out), xml2::xml_type(x))
      expect_identical(xml2::xml_text(out), xml2::xml_text(x))
    }
  }
})

test_that("an xml2 node set keeps the positions of missing matches", {
  skip_if_not_installed("xml2")

  doc <- xml2::read_xml("<root><a><b>one</b></a><a/></root>")
  nodes <- xml2::xml_find_first(xml2::xml_find_all(doc, "/root/a"), "b")
  out <- roundtrip(nodes)
  expect_identical(xml2::xml_text(out), c("one", NA_character_))
  expect_s3_class(out[[2]], "xml_missing")
})

test_that("xml2 attributes, text and comments survive outside an element", {
  skip_if_not_installed("xml2")

  doc <- xml2::read_xml("<a xmlns:n='urn:test' n:id='1'>text<!--hello--></a>")
  nodes <- xml2::xml_find_all(doc, "/a/@* | /a/node()")
  out <- roundtrip(nodes)
  expect_identical(xml2::xml_type(out), c("attribute", "text", "comment"))
  expect_identical(xml2::xml_text(out), c("1", "text", "hello"))
  expect_identical(xml2::xml_name(out[[1]], xml2::xml_ns(out[[1]])), "n:id")
  expect_identical(xml2::xml_text(roundtrip(nodes[[2]])), "text")
  expect_identical(xml2::xml_text(xml2::xml_find_all(doc, "/a/@* | /a/node()")), c("1", "text", "hello"))
})

test_that("xml2 entity references survive alone, in node sets and with their document", {
  skip_if_not_installed("xml2")

  doc <- xml2::read_xml(paste0(
    '<!DOCTYPE r [<!ENTITY word "hello"><!ENTITY label "&word;!">',
    '<!ENTITY unused "other">]><r id="&label;">one &label; two<sibling/></r>'
  ))
  nodes <- xml2::xml_contents(doc)
  ref <- nodes[[2]]
  alone <- roundtrip(ref)
  expect_identical(xml2::xml_type(alone), "entity_ref")
  expect_identical(xml2::xml_name(alone), "label")
  expect_identical(xml2::xml_text(alone), "hello!")
  expect_false(grepl("unused", as.character(xml2::xml_root(alone)), fixed = TRUE))
  expect_length(xml2::xml_find_all(alone, "//sibling"), 0L)

  out <- roundtrip(nodes)
  expect_identical(xml2::xml_type(out), xml2::xml_type(nodes))
  expect_identical(xml2::xml_text(out), xml2::xml_text(nodes))
  attribute_ref <- function(x) xml2::xml_contents(xml2::xml_find_first(x, "@id"))[[1]]
  nested_ref <- function(x) {
    dtd <- xml2::xml_contents(xml2::xml_find_first(x, "/"))[[1]]
    label <- xml2::xml_contents(dtd)[[2]]
    xml2::xml_contents(label)[[1]]
  }
  expect_identical(xml2::xml_text(roundtrip(attribute_ref(doc))), "hello!")
  expect_identical(xml2::xml_text(roundtrip(nested_ref(doc))), "hello")
  for (reverse in c(FALSE, TRUE)) {
    x <- list(doc, nodes, attribute_ref(doc), nested_ref(doc))
    out <- if (reverse) rev(roundtrip(rev(x))) else roundtrip(x)
    expect_identical(xml2::xml_text(out[[2]]), xml2::xml_text(nodes))
    expect_identical(out[[2]][[2]], xml2::xml_contents(out[[1]])[[2]])
    expect_identical(out[[3]], attribute_ref(out[[1]]))
    expect_identical(out[[4]], nested_ref(out[[1]]))
  }
})

test_that("xml2 references inside an entity's markup remain linked", {
  skip_if_not_installed("xml2")

  doc <- xml2::read_xml(paste0(
    '<!DOCTYPE r [<!ENTITY word "hello">',
    '<!ENTITY label \'<b id="&word;">&word;</b>\'>]><r>&label;</r>'
  ))
  refs <- function(doc) {
    dtd <- xml2::xml_contents(xml2::xml_find_first(doc, "/"))[[1]]
    label <- xml2::xml_contents(dtd)[[2]]
    b <- xml2::xml_contents(label)[[1]]
    list(xml2::xml_contents(b)[[1]], xml2::xml_contents(xml2::xml_find_first(b, "@id"))[[1]])
  }
  for (reverse in c(FALSE, TRUE)) {
    x <- list(doc, refs(doc))
    out <- if (reverse) rev(roundtrip(rev(x))) else roundtrip(x)
    expect_identical(out[[2]], refs(out[[1]]))
  }
})

test_that("unused declarations do not detach remaining xml2 references", {
  skip_if_not_installed("xml2")

  doc <- xml2::read_xml(paste0(
    '<!DOCTYPE r [<!ENTITY word "hello"><!ENTITY label "&word;!">]>',
    '<r><drop>&label;</drop>&word;</r>'
  ))
  xml2::xml_remove(xml2::xml_child(doc))
  for (reverse in c(FALSE, TRUE)) {
    x <- list(doc, xml2::xml_contents(doc)[[1]])
    out <- if (reverse) rev(roundtrip(rev(x))) else roundtrip(x)
    expect_identical(out[[2]], xml2::xml_contents(out[[1]])[[1]])
  }
})

test_that("xml2 elements keep internal entities declared by their document", {
  skip_if_not_installed("xml2")

  doc <- xml2::read_xml(
    '<!DOCTYPE r [<!ENTITY label "hello">]><r><a id="&label;">&label; <b>world</b></a><other/></r>',
    options = character()
  )
  node <- xml2::xml_child(doc)
  out <- roundtrip(node)
  expect_identical(xml2::xml_text(out), "hello world")
  expect_true(grepl("<!DOCTYPE a [", as.character(xml2::xml_root(out)), fixed = TRUE))
  expect_identical(xml2::xml_attr(out, "id"), "hello")
  expect_identical(xml2::xml_type(xml2::xml_contents(out)), xml2::xml_type(xml2::xml_contents(node)))
  expect_length(xml2::xml_find_all(out, "//other"), 0L)
})

test_that("an xml2 element keeps only the declarations its entities need", {
  skip_if_not_installed("xml2")

  doc <- xml2::read_xml(paste0(
    '<!DOCTYPE r [<!ENTITY word "hello"><!ENTITY greeting "&word;!">',
    '<!ENTITY unused "other"><!ATTLIST a tags NMTOKENS #IMPLIED>]>',
    '<r xmlns:q="urn:test"><a tags="old" q:id="&greeting;"/><b/></r>'
  ))
  node <- xml2::xml_child(doc)
  xml2::xml_set_attr(node, "tags", "one  two")
  out <- roundtrip(node)
  expect_identical(xml2::xml_attr(out, "tags"), "one  two")
  id <- xml2::xml_find_first(out, "@q:id", ns = c(q = "urn:test"))
  expect_identical(xml2::xml_text(id), "hello!")
  expect_false(grepl("unused", as.character(xml2::xml_root(out)), fixed = TRUE))
  expect_true(is.raw(rws:::wrap_xml(xml2::xml_child(doc, 2))))
})

test_that("an xml2 element keeps its qualified name in the doctype", {
  skip_if_not_installed("xml2")

  doc <- xml2::read_xml(paste0(
    '<!DOCTYPE r [<!ENTITY % label "unused"><!ENTITY label "hello">]>',
    '<r xmlns:q="urn:test"><q:a>&label;</q:a></r>'
  ))
  out <- roundtrip(xml2::xml_child(doc))
  text <- as.character(xml2::xml_root(out))
  expect_identical(xml2::xml_text(out), "hello")
  expect_true(grepl("<!DOCTYPE q:a [", text, fixed = TRUE))
  expect_false(grepl("unused", text, fixed = TRUE))
})

test_that("a caller can temporarily override an xml2 default", {
  skip_if_not_installed("xml2")

  doc <- xml2::read_xml("<book>text</book>")
  bytes <- rws_serialize(doc)

  rws_register_wrapper("xml_document", xml2::xml_text, identity)
  on.exit(rws_unregister_wrapper("xml_document"))
  expect_identical(roundtrip(doc), "text")
  expect_identical(xml2::xml_text(rws_unserialize(bytes)), "text")

  rws_unregister_wrapper("xml_document")
  expect_identical(xml2::xml_text(roundtrip(doc)), "text")
})

test_that("Bioconductor's vectors and ranges round-trip", {
  skip_if_not_installed("S4Vectors")
  skip_if_not_installed("IRanges")
  skip_if_not_installed("GenomicRanges")

  rle <- S4Vectors::Rle(c("a", "a", "b", "c", "c", "c"))
  frame <- S4Vectors::DataFrame(id = 1:3, score = c(0.5, 1.5, 2.5), rle = S4Vectors::Rle(c(TRUE, FALSE, FALSE)))
  S4Vectors::metadata(frame)$note <- "kept"
  ranges <- IRanges::IRanges(start = c(1, 10, 20), width = c(5, 5, 10), names = c("a", "b", "c"))

  genomic <- GenomicRanges::GRanges(
    seqnames = S4Vectors::Rle(c("chr1", "chr2"), c(2, 1)),
    ranges = ranges,
    strand = c("+", "-", "*"),
    score = c(1.5, 2.5, 3.5),
    seqlengths = c(chr1 = 1000, chr2 = 2000)
  )

  objects <- list(
    rle,
    frame,
    ranges,
    IRanges::IRangesList(a = ranges, b = ranges[1]),
    genomic,
    GenomicRanges::GRangesList(first = genomic, second = genomic[1]),
    S4Vectors::Hits(c(1L, 2L), c(3L, 1L), 3L, 3L),
    S4Vectors::SimpleList(a = 1, b = "x")
  )

  for (object in objects) {
    expect_kept(object)
    expect_true(methods::validObject(roundtrip(object), complete = TRUE))
  }

  out <- roundtrip(genomic)
  expect_identical(IRanges::width(out), IRanges::width(genomic))
  expect_identical(as.character(GenomicRanges::seqnames(out)), c("chr1", "chr1", "chr2"))
  expect_identical(
    S4Vectors::queryHits(IRanges::findOverlaps(out, genomic)),
    S4Vectors::queryHits(IRanges::findOverlaps(genomic, genomic))
  )
})

test_that("Bioconductor's sequences round-trip, with the bytes kept behind an external pointer", {
  skip_if_not_installed("Biostrings")

  # the letters are a raw vector in the tag of an external pointer
  dna <- Biostrings::DNAStringSet(c(first = "ACGTACGTNN", second = "GGGCCC", third = ""))
  expect_kept(dna)

  out <- roundtrip(dna)
  expect_true(methods::validObject(out, complete = TRUE))
  expect_identical(as.character(out), as.character(dna))
  expect_identical(as.character(Biostrings::reverseComplement(out)), as.character(Biostrings::reverseComplement(dna)))

  protein <- Biostrings::AAString("MKVLAAGIVGLLLAQ")
  expect_kept(protein)
  expect_identical(as.character(roundtrip(protein)), as.character(protein))

  expect_kept(Biostrings::matchPattern("CGT", dna[[1]]))
})

test_that("Bioconductor's experiment containers round-trip", {
  skip_if_not_installed("Biobase")
  skip_if_not_installed("SummarizedExperiment")
  skip_if_not_installed("SingleCellExperiment")
  skip_if_not_installed("DelayedArray")

  set.seed(1)
  counts <- matrix(rpois(60, 10), 10, dimnames = list(paste0("gene", 1:10), paste0("cell", 1:6)))
  samples <- S4Vectors::DataFrame(group = rep(c("a", "b"), 3), row.names = colnames(counts))
  rows <- GenomicRanges::GRanges("chr1", IRanges::IRanges(seq(1, 100, 10), width = 5), names = rownames(counts))

  # the assay data of an ExpressionSet is in a locked environment
  eset <- Biobase::ExpressionSet(
    assayData = counts + 0,
    phenoData = Biobase::AnnotatedDataFrame(as.data.frame(samples))
  )
  expect_kept(eset)
  out <- roundtrip(eset)
  expect_true(methods::validObject(out, complete = TRUE))
  expect_identical(Biobase::exprs(out), Biobase::exprs(eset))
  expect_true(environmentIsLocked(Biobase::assayData(out)))

  se <- SummarizedExperiment::SummarizedExperiment(
    assays = list(counts = counts, logged = log1p(counts)),
    rowRanges = rows,
    colData = samples,
    metadata = list(note = "kept")
  )
  expect_kept(se)
  out <- roundtrip(se)
  expect_true(methods::validObject(out, complete = TRUE))
  expect_identical(SummarizedExperiment::assay(out, "logged"), log1p(counts))
  expect_identical(dim(out[1:3, out$group == "a"]), c(3L, 3L))

  sce <- SingleCellExperiment::SingleCellExperiment(
    assays = list(counts = counts),
    colData = samples,
    reducedDims = list(PCA = prcomp(t(counts))$x[, 1:2])
  )
  expect_kept(sce)
  out <- roundtrip(sce)
  expect_true(methods::validObject(out, complete = TRUE))
  expect_identical(SingleCellExperiment::reducedDim(out, "PCA"), SingleCellExperiment::reducedDim(sce, "PCA"))

  # operations that have not been carried out yet
  delayed <- log1p(DelayedArray::DelayedArray(counts)) * 2
  expect_kept(delayed)
  expect_identical(as.matrix(roundtrip(delayed)), log1p(counts) * 2)
})

test_that("limma's fits round-trip", {
  skip_if_not_installed("limma")

  set.seed(1)
  expression <- matrix(rnorm(120), 20, dimnames = list(paste0("gene", 1:20), paste0("s", 1:6)))
  design <- model.matrix(~ factor(rep(c("a", "b"), 3)))

  fit <- limma::eBayes(limma::lmFit(expression, design))
  expect_kept(fit)
  expect_identical(limma::topTable(roundtrip(fit), coef = 2), limma::topTable(fit, coef = 2))

  expect_kept(methods::new("EList", list(E = expression, design = design)))
})

test_that("simple features and their geometries round-trip", {
  skip_if_not_installed("sf")

  points <- sf::st_sf(
    id = 1:3,
    name = c("a", "b", "c"),
    geometry = sf::st_sfc(sf::st_point(c(0, 0)), sf::st_point(c(1, 1)), sf::st_point(c(2, 0)), crs = 4326)
  )
  square <- sf::st_polygon(list(rbind(c(0, 0), c(1, 0), c(1, 1), c(0, 1), c(0, 0))))
  hole <- sf::st_polygon(list(
    rbind(c(0, 0), c(4, 0), c(4, 4), c(0, 4), c(0, 0)),
    rbind(c(1, 1), c(2, 1), c(2, 2), c(1, 2), c(1, 1))
  ))
  shapes <- sf::st_sf(
    kind = c("square", "hole", "many", "line"),
    geometry = sf::st_sfc(
      square,
      hole,
      sf::st_multipolygon(list(square, hole + 10)),
      sf::st_linestring(rbind(c(0, 0), c(1, 1), c(2, 0))),
      crs = 3857
    )
  )

  for (object in list(points, shapes, sf::st_geometry(shapes), sf::st_crs(4326), sf::st_bbox(shapes))) {
    expect_kept(object)
  }

  out <- roundtrip(shapes)
  expect_identical(sf::st_is_valid(out), rep(TRUE, 4))
  expect_identical(sf::st_area(out), sf::st_area(shapes))
  expect_identical(sf::st_crs(out), sf::st_crs(shapes))
  expect_identical(sf::st_as_text(sf::st_geometry(out)), sf::st_as_text(sf::st_geometry(shapes)))

  # the data frame that ships with the package, read from a file
  counties <- sf::st_read(system.file("shape/nc.shp", package = "sf"), quiet = TRUE)
  expect_kept(counties)
  expect_identical(sf::st_area(roundtrip(counties)), sf::st_area(counties))
})

test_that("the classes of sp and stars round-trip", {
  skip_if_not_installed("sp")
  skip_if_not_installed("stars")

  points <- sp::SpatialPointsDataFrame(
    cbind(x = c(1, 2, 3), y = c(3, 2, 1)),
    data.frame(value = c(10, 20, 30)),
    proj4string = sp::CRS("+proj=longlat +datum=WGS84")
  )
  expect_kept(points)
  out <- roundtrip(points)
  expect_true(methods::validObject(out, complete = TRUE))
  expect_identical(sp::bbox(out), sp::bbox(points))

  grid <- sp::SpatialGridDataFrame(
    sp::GridTopology(c(0.5, 0.5), c(1, 1), c(4, 3)),
    data.frame(value = 1:12)
  )
  expect_kept(grid)

  cube <- stars::st_as_stars(array(1:24, c(x = 4, y = 3, band = 2)))
  expect_kept(cube)
  out <- roundtrip(cube)
  expect_identical(dim(out), dim(cube))
  expect_identical(out[[1]], cube[[1]])
})

test_that("terra's packed rasters and vectors round-trip", {
  skip_if_not_installed("terra")

  # A raster or vector is a C++ object behind an external pointer, which no
  # serialization keeps. terra::wrap() makes what does serialize of one.
  raster <- terra::rast(nrows = 6, ncols = 8, nlyrs = 2, vals = 1:96, crs = "EPSG:4326")
  names(raster) <- c("first", "second")
  packed <- terra::wrap(raster)
  expect_kept(packed)

  out <- terra::unwrap(roundtrip(packed))
  expect_identical(terra::values(out), terra::values(raster))
  expect_identical(names(out), names(raster))
  expect_identical(terra::crs(out), terra::crs(raster))

  vector <- terra::vect(cbind(x = c(1, 2, 3), y = c(3, 2, 1)), atts = data.frame(id = 1:3), crs = "EPSG:4326")
  packed <- terra::wrap(vector)
  expect_kept(packed)
  expect_identical(terra::geom(terra::unwrap(roundtrip(packed))), terra::geom(vector))
})

test_that("terra objects in a workspace are packed and restored automatically", {
  skip_if_not_installed("terra")

  env <- new.env(parent = emptyenv())
  env$raster <- terra::rast(nrows = 2, ncols = 3, vals = 1:6, crs = "EPSG:4326")
  env$other <- env$raster
  env$vector <- terra::vect(cbind(x = 1:3, y = 3:1), atts = data.frame(id = 1:3), crs = "EPSG:4326")

  has_wrap <- function(class) methods::hasMethod("wrap", class, where = asNamespace("terra"))
  if (has_wrap("SpatExtent"))
    env$extent <- terra::ext(env$raster)
  if (has_wrap("SpatRasterDataset"))
    env$dataset <- terra::sds(list(env$raster, env$raster + 1))
  if (has_wrap("SpatRasterCollection"))
    env$collection <- terra::sprc(list(env$raster, env$raster + 2))

  file <- tempfile()
  on.exit(unlink(file))
  for (compress in c(FALSE, TRUE)) {
    rws_save(file, env, compress)
    out <- new.env(parent = emptyenv())
    rws_load(file, out)
    expect_true(same_object(out$raster, out$other))
    expect_identical(terra::values(out$raster), terra::values(env$raster))
    expect_identical(terra::crs(out$raster), terra::crs(env$raster))
    expect_identical(terra::geom(out$vector), terra::geom(env$vector))
    expect_identical(as.data.frame(out$vector), as.data.frame(env$vector))
    if (has_wrap("SpatExtent"))
      expect_identical(as.vector(out$extent), as.vector(env$extent))
    if (has_wrap("SpatRasterDataset"))
      expect_identical(terra::values(out$dataset[[2]]), terra::values(env$dataset[[2]]))
    if (has_wrap("SpatRasterCollection")) {
      restored <- terra::as.list(out$collection)
      expect_identical(terra::values(restored[[2]]), terra::values(env$raster + 2))
    }
  }
})

# Keep the other packages and hooks of the test process out of these tests.
in_fresh_session <- function(code, file = tempfile(), libs = .libPaths()) {
  script <- tempfile(fileext = ".R")
  on.exit(unlink(script))
  setup <- c("args <- commandArgs(TRUE)", ".libPaths(args[-1])", "file <- args[[1]]")
  writeLines(c(setup, deparse(substitute(code))), script)
  args <- c("--vanilla", shQuote(c(script, file, libs)))
  expect_identical(system2(file.path(R.home("bin"), "Rscript"), args), 0L)
}

test_that("reading a package's representation loads its wrapper in a fresh session", {
  lib <- tempfile()
  dir.create(lib)
  file <- tempfile()
  on.exit(unlink(c(lib, file), recursive = TRUE))
  args <- c("CMD", "INSTALL", "--no-byte-compile", "-l", shQuote(lib), "fixtures/rwsfixture")
  expect_identical(system2(file.path(R.home("bin"), "R"), args), 0L)
  loadNamespace("rwsfixture", lib.loc = lib)
  on.exit(unloadNamespace("rwsfixture"), add = TRUE, after = FALSE)
  rws_write(structure(list(value = 21), class = "rws_fixture"), file)

  in_fresh_session({
    stopifnot(!isNamespaceLoaded("rwsfixture"))
    x <- rws::rws_read(file)
    stopifnot(isNamespaceLoaded("rwsfixture"), !"package:rwsfixture" %in% search())
    stopifnot(inherits(x, "rws_fixture"), identical(x$value, 21), identical(x$doubled, 42))
  }, file, c(lib, .libPaths()))
})

test_that("the first wrap can load the package that wraps its result", {
  skip_if_not_installed("xml2")

  in_fresh_session({
    rws::rws_register_wrapper(
      "rws_xml",
      wrap = function(x) list(doc = xml2::read_xml(x$text)),
      unwrap = function(x) xml2::xml_text(x$doc)
    )
    stopifnot(!isNamespaceLoaded("xml2"))
    x <- structure(list(text = "<book>text</book>"), class = "rws_xml")
    stopifnot(identical(rws::rws_unserialize(rws::rws_serialize(x)), "text"))
  })
})

test_that("unloading and reloading xml2 removes and restores its defaults", {
  skip_if_not_installed("xml2")

  in_fresh_session({
    x <- structure(list(), class = "xml_nodeset")
    plain <- rws::rws_serialize(x)
    stopifnot(!isNamespaceLoaded("xml2"))
    loadNamespace("xml2")
    wrapped <- rws::rws_serialize(x)
    stopifnot(!identical(wrapped, plain))

    unloadNamespace("xml2")
    stopifnot(identical(rws::rws_serialize(x), plain), !isNamespaceLoaded("xml2"))
    loadNamespace("xml2")
    stopifnot(identical(rws::rws_serialize(x), wrapped))
  })
})

test_that("default wrappers work in a fresh session and with namespaces already loaded", {
  skip_if_not_installed("xml2")
  skip_if_not_installed("terra")

  file <- tempfile()
  on.exit(unlink(file))
  doc <- xml2::read_xml("<book>text</book>")
  raster <- terra::rast(nrows = 2, ncols = 3, vals = 1:6)
  rws_write(list(doc = doc, raster = raster), file)

  in_fresh_session({
    event <- packageEvent("xml2", "onLoad")
    setHook(event, function(...) invisible())
    before <- getHook(event)

    loadNamespace("rws")
    stopifnot(!isNamespaceLoaded("xml2"), !isNamespaceLoaded("terra"))
    x <- rws::rws_read(file)
    stopifnot(isNamespaceLoaded("xml2"), isNamespaceLoaded("terra"))

    unloadNamespace("rws")
    stopifnot(identical(getHook(event), before))
    y <- rws::rws_unserialize(rws::rws_serialize(x))
    stopifnot(identical(xml2::xml_text(y$doc), "text"), sum(terra::values(y$raster)) == 21)
  }, file)
})

test_that("a workspace of objects from many packages is saved and loaded whole", {
  skip_if_not_installed("ggplot2")
  skip_if_not_installed("sf")
  skip_if_not_installed("SummarizedExperiment")

  # Made in the workspace, as a session's objects are made in the global
  # environment, so that the plot and the formula of the fit hold it and
  # not this test's frame. Its parent is one that is written by name.
  workspace <- new.env(parent = globalenv())
  evalq(envir = workspace, {
    data <- sf::st_read(system.file("shape/nc.shp", package = "sf"), quiet = TRUE)
    plot <- ggplot2::ggplot(data) + ggplot2::geom_sf(ggplot2::aes(fill = AREA))
    fit <- lm(BIR74 ~ AREA + PERIMETER, data = data)
    experiment <- SummarizedExperiment::SummarizedExperiment(
      assays = list(births = as.matrix(sf::st_drop_geometry(data)[c("BIR74", "BIR79")]))
    )
  })

  for (compress in c(FALSE, TRUE)) {
    path <- tempfile()
    rws_save(path, workspace, compress = compress)

    out <- new.env(parent = globalenv())
    rws_load(path, out)
    unlink(path)

    expect_setequal(names(out), names(workspace))
    for (name in names(workspace))
      expect_serialized_alike(out[[name]], workspace[[name]])

    # what was made in the workspace holds the one that was loaded into
    expect_true(same_object(out$plot$plot_env, out))
    expect_true(same_object(environment(formula(out$fit)), out))

    # the plot and the fit each hold the data, which is written once
    expect_true(same_object(out$plot$data$AREA, out$data$AREA))
    expect_true(same_object(out$fit$model$AREA, out$data$AREA))
  }
})
