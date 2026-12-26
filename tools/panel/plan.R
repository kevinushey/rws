# Work with unlabelled integer or category columns. A panel is a run
# containing mostly distinct keys, many of which recur in other runs.
panel_plan <- function(table) {
  n <- nrow(table)
  p <- ncol(table)
  stopifnot(is.data.frame(table), n >= 1024, p >= 3L, p <= 64L)
  columns <- unname(unclass(table))
  values <- lapply(columns, function(x) {
    stopifnot(is.null(dim(x)), length(x) == n, !isS4(x))
    attributes(x) <- NULL
    if (is.character(x) || is.logical(x))
      return(x)
    stopifnot(is.numeric(x), all(is.na(x) | (is.finite(x) & abs(x) <= 2^52 & x == trunc(x))))
    as.double(x)
  })
  index <- seq_len(p)
  numeric <- which(vapply(values, is.numeric, TRUE))
  size <- vapply(values, function(x) length(unique(x)), 0L)
  present <- which(!vapply(values, anyNA, TRUE))
  runs <- lapply(values[present], function(x) rle(x)$lengths)
  ok <- which(lengths(runs) >= 4L & lengths(runs) <= min(8192L, n / 32L))
  if (!length(ok))
    stop("No repeated groups.")
  group <- runs[[ok[which.max(lengths(runs)[ok])]]]
  start <- cumsum(group) - group + 1L
  g <- rep(seq_along(group), group)
  free <- index[vapply(values, function(x) identical(x, x[start][g]), TRUE)]

  # Look for mixed-radix clock values. The transform is reversible even
  # if a column just happens to have this range.
  clock <- numeric[vapply(values[numeric], function(x) {
    x <- x[!is.na(x)]
    length(x) > 0 && max(x) >= 100 && max(x) <= 2400 &&
      min(x) >= 0 && all(x %% 100 < 60)
  }, TRUE)]
  norm <- values
  for (j in clock)
    norm[[j]] <- values[[j]] %/% 100 * 60 + values[[j]] %% 100
  sample <- unique(round(seq(1, n, length.out = 4096L)))
  rules <- vector("list", p)
  # A rule may have exceptions. Store their positions and original values.
  propose <- function(j, rule, prediction) {
    v <- norm[[j]]
    good <- (v == prediction) | (is.na(v) & is.na(prediction))
    bad <- which(is.na(good) | !good)
    if (length(bad) > n / 32L)
      return(FALSE)
    value <- v[bad]
    if (length(bad) && all(is.na(prediction[bad]))) {
      rule$missing <- TRUE
      bad <- match(bad, which(is.na(prediction)))
    }
    if (all(is.finite(value) & abs(value) <= .Machine$integer.max))
      value <- as.integer(value)
    rules[[j]] <<- c(rule, list(at = diff(c(0L, bad)), value = value))
    TRUE
  }
  for (j in setdiff(numeric, free)) {
    v <- norm[[j]][sample]
    for (k in setdiff(clock, j)) {
      if (size[k] <= size[j]) next
      u <- norm[[k]]
      for (op in c("div", "mod")) {
        z <- if (op == "div") u[sample] %/% 60 else u[sample] %% 60
        if (identical(v, z))
          propose(j, list(op = op, a = k), if (op == "div") u %/% 60 else u %% 60)
      }
      if (!is.null(rules[[j]])) break
    }
  }
  # Try an affine function per group, e.g. a coarse timestamp plus
  # a within-group offset. Estimate the slope from adjacent changes.
  for (j in setdiff(numeric, c(free, clock))) {
    if (size[j] < length(group) || !is.null(rules[[j]])) next
    i <- sample[sample > 1 & !sample %in% start]
    for (k in setdiff(numeric[size[numeric] < size[j]], free)) {
      y <- norm[[j]]
      x <- norm[[k]]
      q <- (y[i] - y[i - 1L]) / (x[i] - x[i - 1L])
      q <- q[is.finite(q)]
      if (length(q) < 40L) next
      a <- median(q)
      if (a == 0 || mean(q == a) < .98) next
      b <- y[start] - a * x[start]
      if (propose(j, list(op = "affine", a = k, slope = a, base = diff(c(0, b))), a * x + b[g]))
        break
    }
  }
  available <- setdiff(numeric, c(free, which(lengths(rules) > 0)))
  # Prefer deriving dependent columns with more missing or distinct values.
  for (j in intersect(clock[order(-size[clock])], available)) {
    candidates <- setdiff(available, j)
    for (k in intersect(clock, candidates)) {
      for (m in setdiff(candidates, k)) {
        f <- function(i) (norm[[k]][i] + norm[[m]][i] - 1) %% 1440 + 1
        match <- norm[[j]][sample] == f(sample)
        if (sum(match, na.rm = TRUE) < .75 * length(sample)) next
        if (propose(j, list(op = "sum", a = k, b = m), f(seq_len(n)))) break
      }
      if (!is.null(rules[[j]])) break
    }
    if (!is.null(rules[[j]])) available <- candidates
  }
  keep <- setdiff(index, c(free, which(lengths(rules) > 0)))
  # Ranks preserve the order of categories. Keep a dense numeric range
  # on its original grid when this costs fewer than two additional bits.
  dict <- lapply(norm[keep], function(x) {
    d <- sort(unique(x), na.last = NA, method = "radix")
    if (is.numeric(x) && length(d) && diff(range(d)) < 4 * length(d))
      d <- as.double(seq(min(d), max(d)))
    d
  })
  ranks <- Map(function(x, d) match(x, d, nomatch = 0L), norm[keep], dict)
  card <- lengths(dict)
  candidates <- which(keep %in% present & card > 1 & card < n / 4)
  gsize <- length(group)
  # Compare single and composite keys by the cost of transmitting
  # their dictionaries plus the count of within-panel collisions.
  best <- Inf
  for (a in candidates) {
    for (b in c(0L, candidates[card[candidates] >= card[a] & candidates != a])) {
      mult <- if (b) as.double(card[b]) else 1
      if (card[a] * mult > min(2^23, 64 * n) || card[a] * mult < n / gsize / 2) next
      id <- (ranks[[a]] - 1) * mult + if (b) ranks[[b]] else 1
      distinct <- length(unique(id))
      if (distinct >= best) next
      score <- distinct + sum(duplicated(id * gsize + g)) * 4
      if (score < best) {
        key <- c(a, b)
        code <- id
        best <- score
      }
    }
  }
  if (best >= n / 4)
    stop("No recurrent key.")
  # Pick the lag with the largest overlap in sets of observed keys.
  ids <- unique(code * (gsize + 16) + g)
  periods <- 2:min(10, gsize - 1L)
  score <- vapply(periods, function(lag) mean((ids - lag) %in% ids), 0)
  cycle <- periods[which.max(score)]
  ord <- order(code, g, method = "radix")
  prev <- ord[c(1L, seq_len(n - 1L))]
  same <- code[ord] == code[prev]
  recurrence <- vapply(ranks, function(x) mean(x[ord[same]] == x[prev[same]]), 0)
  stable <- setdiff(which(recurrence > .50), key)
  # Prefer fields with few categories, then high recurrence.
  stable <- stable[order(-recurrence[stable], card[stable])]
  other <- setdiff(seq_along(keep), c(key, stable))
  categorical <- vapply(dict, is.character, TRUE)
  other <- other[order(categorical[other], card[other])]
  at <- c(key[key > 0L], stable, other)
  # The smallest number of decreases within panels identifies an
  # inexpensive order to invert. Missing values sort after present ones.
  decreases <- vapply(norm, function(x) {
    if (is.character(x)) return(n)
    x[is.na(x)] <- Inf
    sum((x[-1] < x[-n])[g[-1] == g[-n]])
  }, 0)
  sorted <- which.min(replace(decreases, free, Inf))
  # Record the order within each equal-value run separately.
  sort.rule <- rules[[sorted]]
  order.key <- match(sorted, keep[at], nomatch = 0L)
  if (identical(sort.rule$op, "sum"))
    order.key <- match(c(sort.rule$a, sort.rule$b), keep[at], nomatch = 0L)
  if (any(order.key == 0L) || order.key[1L] > sum(key > 0L) + length(stable))
    order.key <- 1L
  attrs <- attributes(table)
  if (.row_names_info(table, 1L) < 0) attrs$row.names <- .set_row_names(n)
  spec <- list(
    group = group, cycle = cycle, keys = sum(key > 0L), stable = length(stable),
    order = order.key, dictionaries = dict[at], categorical = categorical[at],
    attrs = attrs, columns = lapply(columns, attributes), types = vapply(columns, typeof, ""),
    free = free, constants = lapply(norm[free], function(x) x[start]),
    keep = keep[at], rules = rules, clock = clock
  )
  list(spec = spec, ranks = ranks[at])
}

panel_table <- function(s, ranks) {
  group <- rep(seq_along(s$group), s$group)
  x <- vector("list", length(s$types))
  x[s$keep] <- Map(function(d, r) {
    r[r == 0L] <- NA_integer_
    d[r]
  }, s$dictionaries, ranks)
  x[s$free] <- lapply(s$constants, function(v) v[group])
  for (op in c("sum", "mod", "div", "affine")) {
    for (j in which(lengths(s$rules) > 0)) {
      r <- s$rules[[j]]
      if (r$op != op) next
      a <- x[[r$a]]
      y <- switch(op,
        sum = (a + x[[r$b]] - 1) %% 1440 + 1,
        mod = a %% 60,
        div = a %/% 60,
        affine = r$slope * a + cumsum(r$base)[group]
      )
      at <- cumsum(r$at)
      if (isTRUE(r$missing)) at <- which(is.na(y))[at]
      y[at] <- r$value
      x[[j]] <- y
    }
  }
  for (k in s$clock) x[[k]] <- x[[k]] %/% 60 * 100 + x[[k]] %% 60
  for (k in seq_along(x)) {
    storage.mode(x[[k]]) <- s$types[k]
    attributes(x[[k]]) <- s$columns[[k]]
  }
  attributes(x) <- s$attrs
  x
}

# Regress differences between successive observations of each key.
# Try rounded slopes, so that subtracting the prediction stays lossless.
panel_header <- function(plan) {
  s <- plan$spec
  d <- s$dictionaries
  z <- plan$ranks
  p <- length(z)
  n <- sum(s$group)
  grid <- vapply(d, function(x) is.numeric(x) && all(diff(x) == 1), TRUE)
  offset <- vapply(seq_len(p), function(j) if (grid[j]) d[[j]][1] - 1 else 0, 0)
  if (any(!is.finite(offset) | abs(offset) > 1000000)) stop("Grid offset too large.")
  fixed <- s$keys + s$stable
  order <- c(seq_len(fixed), setdiff(s$order, seq_len(fixed)))
  order <- c(order, setdiff(seq_len(p), order))
  beta <- matrix(0L, p, p)
  id <- do.call(base::order, z[seq_len(s$keys)])
  differences <- vapply(z, function(x) diff(replace(x, x == 0L, NA_integer_)[id]), integer(n-1))
  same <- rowSums(abs(differences[,seq_len(s$keys),drop = FALSE])) == 0
  for (j in order[order > fixed & grid[order]]) {
    pred <- order[seq_len(match(j, order) - 1L)]
    pred <- pred[grid[pred]]
    if (!length(pred)) next
    v <- differences[same, c(j, pred), drop = FALSE]
    v <- v[complete.cases(v), , drop = FALSE]
    if (nrow(v) < 100L) next
    v <- v[apply(abs(v), 1, max) < max(128, quantile(abs(v), .99)), , drop = FALSE]
    if (nrow(v) < 100L) next
    b <- lm.fit(v[, -1, drop = FALSE], v[, 1])$coefficients
    b <- sign(b) * ifelse(abs(b) >= .4, pmax(1, round(abs(b))), 0)
    b[is.na(b) | abs(b) > 4] <- 0
    if (mean(abs(v[, 1] - v[, -1, drop = FALSE] %*% b)) < mean(abs(v[, 1])) * .98)
      beta[pred, j] <- b
  }
  as.integer(c(
    n, p, length(s$group), s$keys, s$stable,
    s$order[1] - 1, if (length(s$order) == 2) s$order[2] - 1 else -1,
    s$group, lengths(d), offset, s$categorical, order - 1L, s$keep %in% s$clock, beta, unlist(panel_classes(plan)), s$cycle
  ))
}

# Partition a large alphabet by the smaller alphabet most nearly
# determined by it. Encode exceptions to this partition separately.
panel_classes <- function(plan) {
  z <- plan$ranks
  s <- plan$spec
  sizes <- lengths(s$dictionaries)
  fixed <- seq_len(s$keys + s$stable)
  res <- vector("list", length(z))
  for (k in which(s$categorical & seq_along(z) > length(fixed))) {
    y <- z[[k]]
    best <- sum(y > 0) * log2(sizes[k])
    for (j in fixed[sizes[fixed] <= min(128, sizes[k] / 2)]) {
      counts <- table(factor(y, levels = seq_len(sizes[k])), factor(z[[j]], levels = 0:sizes[j]))
      owner <- max.col(counts, ties.method = "first") - 1L
      wrong <- sum(z[[j]][y > 0] != owner[y])
      cost <- sum(log2(tabulate(owner + 1L)[owner[y] + 1L])) +
        (wrong * 2 + length(owner)) * log2(sizes[j] + 1)
      if (cost < best) {
        res[[k]] <- c(j, owner)
        best <- cost
      }
    }
    if (is.null(res[[k]])) res[[k]] <- integer(1L + sizes[k])

    # Group labels with similar distributions of the earlier fields.
    # Square-root frequencies give each field equal weight.
    by <- res[[k]][1]
    cluster <- integer(sizes[k])
    if (by > 0) {
      partition <- res[[k]][-1]
      for (l in unique(partition)) {
        labels <- which(partition == l)
        use <- setdiff(fixed, by)
        if (!length(use) || length(labels) < 15 || length(labels) > 4096) next
        i <- which(z[[by]] == l & y %in% labels)
        features <- lapply(use, function(j) {
          v <- z[[j]][i]
          if (max(v) > 256) v <- floor(128 * v / max(v))
          m <- table(factor(y[i], levels = labels), v)
          sqrt(m / pmax(1, rowSums(m)))
        })
        tree <- hclust(dist(do.call(cbind, features)), method = "ward.D2")
        cluster[labels] <- cutree(tree, k = min(31, round(sqrt(length(labels) / 3))))
      }
    }
    res[[k]] <- c(res[[k]], 0L, cluster)
  }
  res
}
