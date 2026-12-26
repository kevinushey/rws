# rws workspace serialization benchmark

``` r

library(bench)
library(dplyr)
library(forcats)
library(ggplot2)
library(tidyr)
library(qs2)
library(rws)
```

If a flight leaves New York 30 minutes late, how late will it arrive? We
use flights from 2013 to see how much we can learn from the departure
delay alone and whether other flight details improve the forecast.

Then we save the whole analysis with
[`save()`](https://rdrr.io/r/base/save.html),
[`saveRDS()`](https://rdrr.io/r/base/readRDS.html), the qs2 package and
three compression modes of
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md).
Alongside file size, save and load time and peak memory, we check which
objects still share data when we load each workspace. We measure the
same methods on other kinds of workspaces, and how much each of rws’s
encodings saves on them.

## Predicting arrival delays

### Prepare the data

We need both delays to score a prediction. This excludes cancelled
flights and flights with no recorded arrival delay. We set aside
December before exploring the data so we can test the forecasts on later
flights.

``` r

flights <- nycflights13::flights
completed <- flights |>
  drop_na(dep_delay, arr_delay) |>
  mutate(gain = dep_delay - arr_delay)
train <- completed |> filter(month < 12)
test <- completed |> filter(month == 12)
```

Of 336,776 scheduled flights, 300,326 go into the January–November
training set and 27,020 into the December test set.

### How much time do flights make up?

The dashed line shows what we’d predict if the delay stayed the same
from departure to arrival. Flights below the line made up time. We zoom
in on the busiest part of the plot and keep all delays for fitting.

``` r

delay_plot <- ggplot(train, aes(dep_delay, arr_delay)) +
  geom_bin_2d(binwidth = c(5, 5)) +
  geom_abline(slope = 1, intercept = 0, linetype = "dashed") +
  coord_cartesian(xlim = c(-30, 120), ylim = c(-60, 150)) +
  scale_fill_viridis_c(transform = "log10", name = "Flights") +
  labs(x = "Departure delay (min)", y = "Arrival delay (min)")

delay_plot
```

![Heat map of arrival delay against departure delay, with a dashed line
where the two are equal.](benchmark-figures/delay-plot-1.webp)

Flights made up a median of 8 minutes. The boxplots show how this varies
by carrier, with outliers hidden for readability.

``` r

carrier_plot <- ggplot(train, aes(gain, fct_reorder(carrier, gain))) +
  geom_vline(xintercept = 0, linetype = "dashed") +
  geom_boxplot(outliers = FALSE) +
  labs(x = "Minutes made up between departure and arrival", y = "Carrier")

carrier_plot
```

![Box plots of the minutes made up between departure and arrival, one
per carrier.](benchmark-figures/carrier-plot-1.webp)

### Fit two regressions

Both models use information available at departure. The first uses only
departure delay. The second adds flight distance, scheduled departure
hour, carrier and origin airport.

``` r

simple_fit <- lm(arr_delay ~ dep_delay, data = train)
adjusted_fit <- lm(
  arr_delay ~ dep_delay + distance + hour + carrier + origin,
  data = train
)
```

For a flight leaving 30 minutes late, the first model predicts an
arrival delay of **24.3 minutes**.

### Check the December forecasts

We compare both models with the forecast that the delay stays the same.
Mean absolute error (MAE) gives the average miss in minutes. Root mean
squared error (RMSE) puts more weight on large misses.

``` r

predictions <- test |>
  mutate(
    simple = predict(simple_fit, newdata = test),
    adjusted = predict(adjusted_fit, newdata = test)
  )

scores <- predictions |>
  select(arr_delay, unchanged = dep_delay, simple, adjusted) |>
  pivot_longer(-arr_delay, names_to = "forecast", values_to = "estimate") |>
  mutate(error = estimate - arr_delay) |>
  summarise(
    mae = mean(abs(error)),
    rmse = sqrt(mean(error^2)),
    .by = forecast
  )

knitr::kable(
  scores,
  digits = 2,
  col.names = c("Forecast", "MAE (min)", "RMSE (min)")
)
```

| Forecast  | MAE (min) | RMSE (min) |
|:----------|----------:|-----------:|
| unchanged |     13.69 |      18.15 |
| simple    |     13.44 |      18.57 |
| adjusted  |     13.31 |      18.45 |

The adjusted model has the lowest MAE, though adding the extra
predictors improves on the simple regression by only about eight seconds
per flight. Keeping the departure delay unchanged gives the lowest RMSE
in December.

## What the workspace holds

Both plots keep the entire training table in `$data`. Each
[`lm()`](https://rdrr.io/r/stats/lm.html) fit keeps a model frame in
`$model` with the columns it used. Because we removed missing delays up
front, both fits can reuse the same `train$dep_delay` vector. Adding
predictions to the test set also leaves the original columns shared.

The sizes below count each object separately. Adding them up would count
shared data more than once.

``` r

tibble::tibble(name = ls(globalenv())) |>
  mutate(
    class = vapply(name, \(x) class(get(x, envir = globalenv()))[1], ""),
    bytes = vapply(name, \(x) as.numeric(object.size(get(x, envir = globalenv()))), 0)
  ) |>
  arrange(desc(bytes)) |>
  mutate(size = scales::label_bytes()(bytes), .keep = "unused") |>
  knitr::kable()
```

| name         | class           | size   |
|:-------------|:----------------|:-------|
| adjusted_fit | lm              | 132 MB |
| simple_fit   | lm              | 77 MB  |
| completed    | tbl_df          | 42 MB  |
| flights      | tbl_df          | 41 MB  |
| carrier_plot | ggplot2::ggplot | 39 MB  |
| delay_plot   | ggplot2::ggplot | 39 MB  |
| train        | tbl_df          | 39 MB  |
| predictions  | tbl_df          | 8 MB   |
| test         | tbl_df          | 4 MB   |
| scores       | tbl_df          | 1 kB   |
| params       | list            | 680 B  |

## Benchmark

We save the workspace with each of these methods and load the file back:

- [`save()`](https://rdrr.io/r/base/save.html) of every variable, as
  [`save.image()`](https://rdrr.io/r/base/save.html) calls it, which
  compresses R’s serialization with gzip;
- [`saveRDS()`](https://rdrr.io/r/base/readRDS.html) of the variables as
  a list, with its default gzip and with `compress = FALSE`;
- qs2’s `qs_save()` of the same list, with its defaults and with 4
  threads;
- [`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
  with each of its three compression modes.

qs2 has no counterpart to
[`save.image()`](https://rdrr.io/r/base/save.html). Like
[`save()`](https://rdrr.io/r/base/save.html), its `qs_savem()` takes the
objects to save as arguments, puts them in a named list and passes that
list to `qs_save()`. To save the workspace, we pass `qs_save()` the
global environment as a list ourselves. `qs_readm()` loads the file like
[`load()`](https://rdrr.io/r/base/load.html). By default, qs2 uses
Zstandard level 3 and one thread, and the `threads` parameter sets how
many the second qs2 method uses. rws uses Zstandard level 1 and one
thread: its bundled Zstandard is built without multithreading. Its
compact mode also tries level 6 on text and metadata and keeps it only
if it saves space.

The `iterations` parameter (currently **5**) controls how many times we
save and load the workspace with each method. The tables give the median
times. Peak memory is how far one save or one load raises the high-water
mark of a new R process’s resident memory, which a process never lowers.
To save, the process first loads the workspace from an uncompressed rws
file. Memory that this used and freed can hide part of what the save
needs, so the save’s number is a lower bound. To load, the process
starts with the packages the workspace uses, so its number includes the
objects it loads.

``` r

# The helpers live on the search path rather than in the global
# environment, so that each save writes only the analysis. The other
# workspaces are measured in processes of their own, which evaluate
# `helpers` as well.
local(envir = attach(list(threads = params$threads, iterations = params$iterations, chosen = params$workspaces), name = "benchmark"), {
  tool_dir <- normalizePath(".")
  helpers <- quote({
    # A method is a pair of calls, evaluated with `envir`, the environment to
    # save or to load into, and `path`.
    save_methods <- list(
      save = list(
        label = "save()",
        file = "workspace.RData",
        save = quote(save(list = names(envir), envir = envir, file = path)),
        load = quote(load(path, envir = envir))
      ),
      rds = list(
        label = "saveRDS()",
        file = "workspace.rds",
        save = quote(saveRDS(as.list(envir, all.names = TRUE), path)),
        load = quote(list2env(readRDS(path), envir))
      ),
      rds_uncompressed = list(
        label = "saveRDS(compress = FALSE)",
        file = "uncompressed.rds",
        save = quote(saveRDS(as.list(envir, all.names = TRUE), path, compress = FALSE)),
        load = quote(list2env(readRDS(path), envir))
      ),
      qs2 = list(
        label = "qs_save()",
        file = "workspace.qs2",
        save = quote(qs2::qs_save(as.list(envir, all.names = TRUE), path)),
        load = quote(qs2::qs_readm(path, env = envir))
      ),
      qs2_threads = list(
        label = sprintf("qs_save(nthreads = %d)", threads),
        file = "threads.qs2",
        save = bquote(qs2::qs_save(as.list(envir, all.names = TRUE), path, nthreads = .(threads))),
        load = bquote(qs2::qs_readm(path, env = envir, nthreads = .(threads)))
      ),
      fast = list(
        label = 'rws_save(compress = "fast")',
        file = "fast.rws",
        save = quote(rws::rws_save(path, envir = envir, compress = "fast")),
        load = quote(rws::rws_load(path, envir = envir))
      ),
      balanced = list(
        label = 'rws_save(compress = "balanced")',
        file = "balanced.rws",
        save = quote(rws::rws_save(path, envir = envir, compress = "balanced")),
        load = quote(rws::rws_load(path, envir = envir))
      ),
      compact = list(
        label = 'rws_save(compress = "compact")',
        file = "compact.rws",
        save = quote(rws::rws_save(path, envir = envir, compress = "compact")),
        load = quote(rws::rws_load(path, envir = envir))
      )
    )

    run <- function(call, envir, path) {
      eval(call, list(envir = envir, path = path), baseenv())
    }

    # The median of `iterations` timed calls of `f`, in seconds. Each starts
    # after a collection, so that no call pays for what an earlier load
    # left behind.
    seconds <- function(f) {
      times <- numeric(iterations)
      for (i in seq_len(iterations)) {
        gc(FALSE)
        start <- bench::hires_time()
        f()
        times[[i]] <- as.numeric(bench::hires_time() - start)
      }
      stats::median(times)
    }

    # Runs in a new R process: see peak_memory().
    high_water_rise <- function(method, direction, input, path, packages) {
      for (package in c("rws", "qs2", packages))
        loadNamespace(package)
      if (direction == "save")
        rws::rws_load(input, envir = globalenv())
      invisible(gc())

      before <- as.numeric(bench::bench_process_memory()[["max"]])
      eval(method[[direction]], list(envir = globalenv(), path = path), baseenv())
      as.numeric(bench::bench_process_memory()[["max"]]) - before
    }

    # The save writes a file of its own, so that the file whose size is
    # reported and that is loaded is the one the timed saves wrote.
    peak_memory <- function(method, input, path, packages) {
      scratch <- file.path(dirname(path), paste0("memory-", basename(path)))
      on.exit(unlink(scratch))
      c(
        save = callr::r(high_water_rise, list(method, "save", input, scratch, packages)),
        load = callr::r(high_water_rise, list(method, "load", input, path, packages))
      )
    }

    sys.source(file.path(tool_dir, "round-trip.R"), envir = environment())
    sys.source(file.path(tool_dir, "codec-scorecard.R"), envir = environment())
    encodings <- read_codecs(tool_dir)

    # Every method and every switch on the variables of `envir`, with the
    # files in `dir`.
    measure_workspace <- function(envir, dir, packages, name) {
      # so that no timed call loads a namespace
      loadNamespace("qs2")
      input <- file.path(dir, "input.rws")
      rws::rws_save(input, envir = envir, compress = FALSE)

      rows <- list()
      for (id in names(save_methods)) {
        m <- save_methods[[id]]
        path <- file.path(dir, m$file)
        save_seconds <- seconds(function() run(m$save, envir, path))
        size <- file.size(path)
        load_seconds <- seconds(function() run(m$load, new.env(), path))

        loaded <- new.env()
        run(m$load, loaded, path)
        if (!setequal(names(loaded), names(envir)))
          stop(m$label, " did not load every variable it saved")
        rm(loaded)

        peak <- peak_memory(m, input, path, packages)
        rows[[id]] <- tibble::tibble(
          method = m$label,
          file = m$file,
          size = size,
          save = save_seconds,
          load = load_seconds,
          save_memory = peak[["save"]],
          load_memory = peak[["load"]]
        )
      }

      trials <- measure_codecs(envir, dir, encodings, iterations, name, dirname(tool_dir))
      list(methods = dplyr::bind_rows(rows), encodings = trials)
    }
  })
  eval(helpers)

  # The workspaces of tools/workspaces.R, with their packages and downloads.
  # compare-builds.R sources its helpers by paths from the repository root.
  knit_dir <- setwd("..")
  sys.source(file.path("tools", "compare-builds.R"), envir = environment())
  setwd(knit_dir)
  rm(knit_dir)
  workspaces <- compare_builds$read_definitions("workspaces.R", NULL)

  # The `workspaces` parameter names the ones to measure besides flights,
  # which is the analysis of this report. They keep the file's order.
  chosen <- trimws(strsplit(chosen, ",", fixed = TRUE)[[1]])
  if (length(chosen) > 0) {
    unknown <- setdiff(chosen, names(workspaces))
    if (length(unknown) > 0)
      stop("unknown workspace: ", paste(unknown, collapse = ", "))
    workspaces <- workspaces[names(workspaces) %in% c("flights", chosen)]
    rm(unknown)
  }

  data_dir <- file.path(tools::R_user_dir("rws", "cache"), "workspaces")
  compare_builds$prepare(workspaces, data_dir)

  # Runs in a new R process, which builds the workspace in its global
  # environment and measures it there: see measure_workspaces().
  measure_new_workspace <- function(helpers, settings, definitions, name, data_dir, dir) {
    measuring <- list2env(settings, envir = new.env(parent = baseenv()))
    eval(helpers, measuring)

    defined <- new.env(parent = baseenv())
    sys.source(definitions, envir = defined)
    workspace <- defined$workspaces[[name]]
    setwd(data_dir)
    eval(workspace$code, globalenv())

    measuring$measure_workspace(globalenv(), dir, workspace$packages, name)
  }

  # Each workspace of tools/workspaces.R but those in `skip`.
  measure_workspaces <- function(skip) {
    results <- list()
    for (name in setdiff(names(workspaces), skip)) {
      dir <- tempfile("rws-workspace-")
      dir.create(dir)
      results[[name]] <- callr::r(
        measure_new_workspace,
        list(
          helpers,
          list(threads = threads, iterations = iterations, tool_dir = tool_dir),
          normalizePath("workspaces.R"),
          name,
          data_dir,
          dir
        )
      )
      unlink(dir, recursive = TRUE)
    }
    results
  }
})
```

    ## Warning: replacing previous import 'S4Arrays::makeNindexFromArrayViewport' by
    ## 'DelayedArray::makeNindexFromArrayViewport' when loading 'SummarizedExperiment'

``` r

bench_dir <- tempfile("rws-bench-")
dir.create(bench_dir)

flights_results <- measure_workspace(globalenv(), bench_dir, workspaces$flights$packages, "flights")
results <- flights_results$methods
```

``` r

results |>
  mutate(
    across(c(size, save_memory, load_memory), scales::label_bytes()),
    across(c(save, load), \(x) round(x, 2))
  ) |>
  select(method, file, size, save, load, save_memory, load_memory) |>
  knitr::kable(
    col.names = c("Method", "File", "File size", "Save (s)", "Load (s)", "Peak memory, save", "Peak memory, load"),
    align = "llrrrrr"
  )
```

| Method | File | File size | Save (s) | Load (s) | Peak memory, save | Peak memory, load |
|:---|:---|---:|---:|---:|---:|---:|
| save() | workspace.RData | 100 MB | 9.44 | 1.36 | 9 MB | 371 MB |
| saveRDS() | workspace.rds | 100 MB | 9.51 | 1.30 | 9 MB | 370 MB |
| saveRDS(compress = FALSE) | uncompressed.rds | 410 MB | 1.03 | 1.09 | 9 MB | 371 MB |
| qs_save() | workspace.qs2 | 95 MB | 0.85 | 0.52 | 13 MB | 374 MB |
| qs_save(nthreads = 4) | threads.qs2 | 95 MB | 0.30 | 0.35 | 113 MB | 735 MB |
| rws_save(compress = “fast”) | fast.rws | 65 MB | 0.15 | 0.07 | 43 MB | 194 MB |
| rws_save(compress = “balanced”) | balanced.rws | 4 MB | 0.23 | 0.05 | 158 MB | 199 MB |
| rws_save(compress = “compact”) | compact.rws | 2 MB | 0.72 | 0.15 | 260 MB | 259 MB |

### Which references survive a round trip?

We load each file into a fresh environment. For example, we check that
`simple_fit$model$dep_delay` and `train$dep_delay` contain identical
values. Then we use
[`rlang::is_reference()`](https://rlang.r-lib.org/reference/is_reference.html)
to check whether they point to the same vector in memory.

A `TRUE` in the table means a plot shares the training table, a fit
shares the training set’s departure delays, or the predictions share the
test set’s arrival delays.

``` r

shared_data <- function(ws) {
  shared <- function(x, y) {
    stopifnot(identical(x, y))
    rlang::is_reference(x, y)
  }

  tibble::tibble(
    delay_plot = shared(ws$train, ws$delay_plot$data),
    carrier_plot = shared(ws$train, ws$carrier_plot$data),
    simple_fit = shared(ws$train$dep_delay, ws$simple_fit$model$dep_delay),
    adjusted_fit = shared(ws$train$dep_delay, ws$adjusted_fit$model$dep_delay),
    predictions = shared(ws$test$arr_delay, ws$predictions$arr_delay)
  )
}

restored <- lapply(unname(save_methods), function(method) {
  ws <- new.env()
  run(method$load, ws, file.path(bench_dir, method$file))
  shared_data(ws)
})

bind_rows(shared_data(globalenv()), restored) |>
  mutate(workspace = c("Original", results$file), .before = 1) |>
  knitr::kable()
```

| workspace        | delay_plot | carrier_plot | simple_fit | adjusted_fit | predictions |
|:-----------------|:-----------|:-------------|:-----------|:-------------|:------------|
| Original         | TRUE       | TRUE         | TRUE       | TRUE         | TRUE        |
| workspace.RData  | FALSE      | FALSE        | FALSE      | FALSE        | FALSE       |
| workspace.rds    | FALSE      | FALSE        | FALSE      | FALSE        | FALSE       |
| uncompressed.rds | FALSE      | FALSE        | FALSE      | FALSE        | FALSE       |
| workspace.qs2    | FALSE      | FALSE        | FALSE      | FALSE        | FALSE       |
| threads.qs2      | FALSE      | FALSE        | FALSE      | FALSE        | FALSE       |
| fast.rws         | TRUE       | TRUE         | TRUE       | TRUE         | TRUE        |
| balanced.rws     | TRUE       | TRUE         | TRUE       | TRUE         | TRUE        |
| compact.rws      | TRUE       | TRUE         | TRUE       | TRUE         | TRUE        |

Base R writes these ordinary vectors and data frames each time it
encounters them. So does qs2, which compresses the output of R’s own
serializer. rws writes each shared object once and restores the
references to it. Compression also affects file size, so the sizes alone
cannot tell us which objects are shared.

To see whether qs2’s compression removes repeated copies, we save the
training table once and twice.

``` r

qs2_size <- function(x) {
  path <- tempfile(fileext = ".qs2")
  qs_save(x, path)
  file.size(path)
}

copies_ratio <- qs2_size(list(train, train)) / qs2_size(list(train))
qs2_vs_rdata <- with(results, size[file == "workspace.qs2"] / size[file == "workspace.RData"])
```

The file with two copies is 2.00 times as large, so qs2’s compression
does not find the second copy. The workspace repeats the training
columns several times, which helps explain why `workspace.qs2` is only
5% smaller than `workspace.RData`.

### Elapsed time

``` r

results |>
  pivot_longer(c(save, load), names_to = "step", values_to = "seconds") |>
  mutate(
    file = fct_rev(factor(file, results$file)),
    step = factor(step, c("save", "load"), c("Save", "Load"))
  ) |>
  ggplot(aes(seconds, file)) +
  geom_col() +
  facet_wrap(vars(step), scales = "free_x") +
  labs(x = "Median elapsed time (s)", y = NULL)
```

![Bar charts of the median save time and load time of each
file.](benchmark-figures/plot-time-1.webp)

### File size

``` r

ggplot(results, aes(size, fct_rev(fct_inorder(file)))) +
  geom_col() +
  scale_x_continuous(labels = scales::label_bytes()) +
  labs(x = "File size", y = NULL)
```

![Bar chart of the size of each
file.](benchmark-figures/plot-size-1.webp)

### Peak memory

``` r

results |>
  pivot_longer(c(save_memory, load_memory), names_to = "step", values_to = "bytes") |>
  mutate(
    file = fct_rev(factor(file, results$file)),
    step = factor(step, c("save_memory", "load_memory"), c("Save", "Load"))
  ) |>
  ggplot(aes(bytes, file)) +
  geom_col() +
  facet_wrap(vars(step), scales = "free_x") +
  scale_x_continuous(labels = scales::label_bytes()) +
  labs(x = "Peak memory", y = NULL)
```

![Bar charts of the peak memory of saving and loading each
file.](benchmark-figures/plot-memory-1.webp)

### Time vs. size

Points toward the lower left are both faster and smaller.

``` r

ggplot(results, aes(save, size)) +
  geom_point() +
  ggrepel::geom_text_repel(aes(label = file), point.padding = 0.5, seed = 1) +
  scale_x_continuous(label = scales::label_number(suffix = " s")) +
  scale_y_continuous(label = scales::label_bytes()) +
  labs(
    title = "R Workspace Serialization",
    subtitle = "Measuring the time vs. space tradeoff of different serialization methods.",
    x = "Median save time",
    y = "File size"
  )
```

![Scatter plot of file size against median save time, with a labelled
point for each file.](benchmark-figures/plot-tradeoff-1.webp)

## Other workspaces

The flight analysis is one kind of session. `tools/workspaces.R` in the
source repository defines others, which `tools/compare-builds.R` also
uses to compare two builds of rws. Its `flights` workspace is the
analysis above, so its rows come from the measurements above.

``` r

tibble::tibble(
  workspace = names(workspaces),
  description = vapply(workspaces, `[[`, "", "description")
) |>
  knitr::kable(col.names = c("Workspace", "Description"))
```

| Workspace | Description |
|:---|:---|
| flights | The flight delay analysis of tools/benchmark.Rmd as of \#393: training and test sets, two plots, two regressions and their December forecasts. |
| flight_models | Models of arrival delay on the training flights of the flights workspace: a linear regression, a logistic regression for delays over 15 minutes and a mixed model with carrier and origin effects. The fits of \#383 and \#391. |
| flight_tables | The flights, weather and planes of nycflights13 as data.tables: the flights joined with the weather at their origin and hour, mean delays by carrier and month and by origin and visibility, and each plane’s mean delay and age. |
| diamonds | Diamond prices: a log-linear regression on carat and cut, and a random forest of 50 trees on every column. The fits of \#383 and \#391. |
| air_temperature | Six-hourly air temperature near the surface for the first 100 days of 2023 on a 2.5 degree global grid, as an array of latitude by longitude by time, with the mean of each cell and the departures from it. The grid of \#380. |
| shakespeare | Word and word pair counts in the complete works of Shakespeare, keeping the lines of text and every word in order. |
| portfolio | A Monte Carlo study of a portfolio of 40 assets: 100,000 draws of their annual returns from a three-factor model, the portfolio’s return in each draw and its value at risk. |
| rna_seq | Differential expression in the airway RNA-seq experiment with DESeq2: the counts as a SummarizedExperiment, the fitted data set, its results table and significant genes, normalized and variance-stabilized counts, and a PCA of the samples and the distances between them. |
| microarray | The B-cell samples of the ALL leukemia microarrays: expression values, a limma fit of BCR/ABL against no fusion with its table of genes, and a cross-validated lasso classifier on the transposed matrix. |
| single_cell | The Seurat tutorial on 2,700 blood cells: sparse counts, the object after normalization, scaling, PCA, clustering and UMAP, and the marker genes of each cluster. |
| health_survey | NHANES 2017-2018 read from SAS transport files: demographics, body measures, blood pressure, cholesterol and a day of dietary recall, joined by respondent, with a survey design, adults’ weighted mean body mass index by age group and sex and a weighted regression of their systolic pressure. |
| storm_tracks | Atlantic storm positions as simple features: one point per observation, one line per storm, the countries of the world, the country each position lies in, positions by country and storm status, and the points in another projection. |
| stock_returns | Daily prices of the S&P 500 constituents from 2007 to 2015 as an xts matrix, their log returns, a training and a test period, each stock’s market beta, the correlations of the stocks, and the index’s returns and rolling volatility. |
| electricity | Half-hourly electricity demand in Victoria, Australia, as a tsibble: two years to train on and one to test, daily totals, a regression on temperature, hour and holidays, and its forecast errors. |
| clinical_trial | Analysis data sets of a clinical trial in CDISC ADaM form: subjects, adverse events, laboratory results and vital signs, with the number of subjects who had each treatment-emergent adverse event by arm, mean laboratory changes by arm, test and visit, and baseline vitals. |
| health_records | Synthetic electronic health records read from CSV files: patients, encounters, conditions, observations and medications keyed by UUIDs, with the diabetic patients and their HbA1c results, and every patient’s visit counts and medication costs. |
| bike_trips | A month of bike share trips read with read.csv(): ride identifiers and timestamps as text, parsed times, trip minutes, the trips of 1 to 120 minutes, their number and median length by start station and rider type, and their number by weekday and hour. |
| commutes | Home-to-work job counts between census blocks of Rhode Island, with block identifiers as 15-digit strings, summed to census tracts and to the share of each home tract’s jobs in the state that are in the same tract. |
| covid | Cumulative COVID-19 cases and deaths by day: the wide tables as published, with a row per country or province, the same in long form, a table by country and day with daily counts, seven-day averages and new cases per 100,000 people, and each country’s last day. |
| email_network | The Enron email network: the edge list as read, the graph, each node’s degree, PageRank, component and Louvain community, and the distances from the node of highest degree. |
| growth_panel | A country-year panel from the Penn World Table: the table as published, GDP per person and its growth since 1970, a regression of growth with country and year fixed effects, and mean growth by country and decade. |
| baseball | Season batting lines, players and salaries from the Lahman baseball database, with batting, on-base and slugging averages for seasons of 100 at bats or more, career totals and a regression of salary on performance. |
| digits | 10,000 handwritten digits as a matrix of pixel intensities, the same scaled to \[0, 1\], a training and a test split, the first 50 principal components of the training rows, and a 5-nearest-neighbour classifier on them with its confusion table. |
| census_income | The adult census income data with a stratified split, ten cross-validation folds of the training rows, a logistic regression and a random forest, and the forest’s test predictions. |
| github_events | An hour of public GitHub events: the parsed JSON as a list of records, a table with one row per event, the pushed commits, and events by type and for the 100 busiest repositories. |
| hospital_events | The event log of a Dutch academic hospital: one row for each activity done for a patient over three years, in 98 columns of codes, with the attributes of a case repeated on each of its events. The log, its cases, how often each activity occurs, how often work passes from one department to another, events by month and department, and the events of the most common diagnosis. |
| exchange_rates | Daily exchange rates against the US dollar from 2000 to 2015 as an xts matrix, two stock indices, oil and gold prices, and the rates’ log returns, monthly means, rolling volatility and correlations. The quoted prices have two to four decimal places and change little from one day to the next. |
| transit_ridership | Daily entries at Chicago rail stations from 2001 to 2016, in thousands and nearly all to three decimal places, with the weather and games of each day: the table, its station and weather columns, weekly totals and weekday means. A weekend day has about a quarter of a weekday’s entries, and 3% of weekdays under half the usual. |
| livestock | Monthly counts of animals slaughtered in Australia by kind and state from 1972 to 2018, as published: all but 1% are exact multiples of 100. The tsibble, a plain table of it, monthly totals by kind and by state, and yearly totals. |

We build each of the others in the global environment of a new R process
and measure every method on it there, as above. Model fits refer to the
environment they were made in, through their formulas. R’s serializer
writes the global environment by name, but it would write any other
environment in full, the workspace with it.

``` r

corpus <- c(list(flights = flights_results), measure_workspaces(skip = "flights"))
corpus_methods <- bind_rows(lapply(corpus, `[[`, "methods"), .id = "workspace")
trials <- bind_rows(lapply(corpus, `[[`, "encodings"), .id = "workspace")
unavailable <- unavailable_codecs()
measured <- codec_results(trials, encodings, names(corpus), unavailable)
corpus_encodings <- filter(measured, switch != "control")

# One row per workspace and one column per method.
by_workspace <- function(column, format) {
  methods <- unique(corpus_methods$method)
  corpus_methods |>
    mutate(
      method = factor(method, methods),
      workspace = factor(workspace, names(corpus)),
      value = format(.data[[column]])
    ) |>
    select(workspace, method, value) |>
    pivot_wider(names_from = method, values_from = value) |>
    arrange(workspace) |>
    knitr::kable(
      col.names = c("Workspace", as.character(methods)),
      align = c("l", rep("r", length(methods)))
    )
}
```

### File size

``` r

by_workspace("size", scales::label_bytes())
```

| Workspace | save() | saveRDS() | saveRDS(compress = FALSE) | qs_save() | qs_save(nthreads = 4) | rws_save(compress = “fast”) | rws_save(compress = “balanced”) | rws_save(compress = “compact”) |
|:---|---:|---:|---:|---:|---:|---:|---:|---:|
| flights | 100 MB | 100 MB | 410 MB | 95 MB | 95 MB | 65 MB | 4 MB | 2 MB |
| flight_models | 80 MB | 80 MB | 340 MB | 63 MB | 63 MB | 60 MB | 7 MB | 5 MB |
| flight_tables | 14 MB | 14 MB | 129 MB | 14 MB | 14 MB | 11 MB | 4 MB | 2 MB |
| diamonds | 13 MB | 13 MB | 64 MB | 11 MB | 11 MB | 11 MB | 9 MB | 7 MB |
| air_temperature | 29 MB | 29 MB | 67 MB | 29 MB | 29 MB | 30 MB | 5 MB | 5 MB |
| shakespeare | 10 MB | 10 MB | 39 MB | 10 MB | 10 MB | 9 MB | 9 MB | 7 MB |
| portfolio | 31 MB | 31 MB | 33 MB | 29 MB | 29 MB | 29 MB | 29 MB | 29 MB |
| rna_seq | 41 MB | 41 MB | 109 MB | 37 MB | 37 MB | 22 MB | 18 MB | 17 MB |
| microarray | 49 MB | 49 MB | 56 MB | 43 MB | 43 MB | 12 MB | 12 MB | 12 MB |
| single_cell | 25 MB | 25 MB | 132 MB | 22 MB | 22 MB | 25 MB | 23 MB | 13 MB |
| health_survey | 6 MB | 6 MB | 45 MB | 6 MB | 6 MB | 4 MB | 3 MB | 2 MB |
| storm_tracks | 923 kB | 923 kB | 10 MB | 896 kB | 896 kB | 667 kB | 609 kB | 588 kB |
| stock_returns | 26 MB | 26 MB | 82 MB | 25 MB | 25 MB | 15 MB | 5 MB | 5 MB |
| electricity | 6 MB | 6 MB | 15 MB | 5 MB | 5 MB | 4 MB | 502 kB | 378 kB |
| clinical_trial | 4 MB | 4 MB | 200 MB | 4 MB | 4 MB | 3 MB | 2 MB | 708 kB |
| health_records | 6 MB | 6 MB | 87 MB | 5 MB | 5 MB | 4 MB | 3 MB | 2 MB |
| bike_trips | 4 MB | 4 MB | 28 MB | 5 MB | 5 MB | 3 MB | 1 MB | 946 kB |
| commutes | 2 MB | 2 MB | 52 MB | 2 MB | 2 MB | 2 MB | 1 MB | 847 kB |
| covid | 5 MB | 5 MB | 41 MB | 4 MB | 4 MB | 4 MB | 3 MB | 3 MB |
| email_network | 3 MB | 3 MB | 14 MB | 2 MB | 2 MB | 1 MB | 1 MB | 1 MB |
| growth_panel | 4 MB | 4 MB | 9 MB | 4 MB | 4 MB | 3 MB | 2 MB | 2 MB |
| baseball | 9 MB | 9 MB | 33 MB | 8 MB | 8 MB | 7 MB | 3 MB | 2 MB |
| digits | 15 MB | 15 MB | 161 MB | 13 MB | 13 MB | 10 MB | 10 MB | 6 MB |
| census_income | 17 MB | 17 MB | 45 MB | 16 MB | 16 MB | 12 MB | 2 MB | 2 MB |
| github_events | 7 MB | 7 MB | 52 MB | 6 MB | 6 MB | 4 MB | 4 MB | 3 MB |
| hospital_events | 2 MB | 2 MB | 153 MB | 1 MB | 1 MB | 1 MB | 553 kB | 191 kB |
| exchange_rates | 702 kB | 702 kB | 1 MB | 562 kB | 562 kB | 529 kB | 307 kB | 254 kB |
| transit_ridership | 849 kB | 849 kB | 4 MB | 851 kB | 851 kB | 493 kB | 472 kB | 325 kB |
| livestock | 252 kB | 252 kB | 2 MB | 156 kB | 156 kB | 161 kB | 161 kB | 133 kB |

### Save time (s)

``` r

by_workspace("save", \(x) sprintf("%.2f", x))
```

| Workspace | save() | saveRDS() | saveRDS(compress = FALSE) | qs_save() | qs_save(nthreads = 4) | rws_save(compress = “fast”) | rws_save(compress = “balanced”) | rws_save(compress = “compact”) |
|:---|---:|---:|---:|---:|---:|---:|---:|---:|
| flights | 9.44 | 9.51 | 1.03 | 0.85 | 0.30 | 0.15 | 0.23 | 0.72 |
| flight_models | 7.25 | 7.24 | 0.67 | 0.74 | 0.20 | 0.22 | 0.31 | 0.88 |
| flight_tables | 2.31 | 2.30 | 0.31 | 0.21 | 0.07 | 0.07 | 0.08 | 0.58 |
| diamonds | 2.02 | 2.02 | 0.05 | 0.13 | 0.04 | 0.13 | 0.22 | 0.54 |
| air_temperature | 3.09 | 3.08 | 0.04 | 0.21 | 0.06 | 0.13 | 0.16 | 0.32 |
| shakespeare | 1.07 | 1.05 | 0.24 | 0.19 | 0.08 | 0.06 | 0.06 | 0.26 |
| portfolio | 0.81 | 0.80 | 0.03 | 0.02 | 0.01 | 0.02 | 0.02 | 0.04 |
| rna_seq | 2.69 | 2.70 | 0.32 | 0.32 | 0.09 | 0.11 | 0.15 | 0.31 |
| microarray | 1.27 | 1.28 | 0.05 | 0.04 | 0.01 | 0.01 | 0.01 | 0.03 |
| single_cell | 2.56 | 2.56 | 0.10 | 0.19 | 0.05 | 0.14 | 0.16 | 0.90 |
| health_survey | 0.86 | 0.86 | 0.03 | 0.07 | 0.02 | 0.07 | 0.13 | 0.77 |
| storm_tracks | 0.13 | 0.13 | 0.05 | 0.02 | 0.01 | 0.01 | 0.01 | 0.03 |
| stock_returns | 2.31 | 2.32 | 0.05 | 0.15 | 0.04 | 0.04 | 0.13 | 0.33 |
| electricity | 0.28 | 0.28 | 0.01 | 0.03 | 0.01 | 0.02 | 0.04 | 0.08 |
| clinical_trial | 1.39 | 1.39 | 0.88 | 0.31 | 0.23 | 0.07 | 0.09 | 0.55 |
| health_records | 0.84 | 0.83 | 0.30 | 0.13 | 0.07 | 0.03 | 0.04 | 0.25 |
| bike_trips | 0.59 | 0.58 | 0.10 | 0.07 | 0.03 | 0.03 | 0.04 | 0.11 |
| commutes | 0.67 | 0.67 | 0.19 | 0.08 | 0.04 | 0.02 | 0.03 | 0.27 |
| covid | 0.63 | 0.61 | 0.13 | 0.06 | 0.03 | 0.02 | 0.05 | 0.25 |
| email_network | 0.36 | 0.34 | 0.03 | 0.02 | 0.01 | 0.01 | 0.02 | 0.11 |
| growth_panel | 0.39 | 0.39 | 0.01 | 0.02 | 0.01 | 0.01 | 0.03 | 0.14 |
| baseball | 1.01 | 1.01 | 0.08 | 0.08 | 0.02 | 0.04 | 0.07 | 0.48 |
| digits | 1.73 | 1.73 | 0.11 | 0.14 | 0.04 | 0.12 | 0.13 | 0.33 |
| census_income | 1.13 | 1.12 | 0.05 | 0.06 | 0.02 | 0.04 | 0.25 | 0.37 |
| github_events | 0.70 | 0.69 | 0.26 | 0.14 | 0.07 | 0.06 | 0.06 | 0.16 |
| hospital_events | 0.75 | 0.75 | 0.38 | 0.13 | 0.09 | 0.03 | 0.05 | 0.29 |
| exchange_rates | 0.05 | 0.05 | 0.00 | 0.00 | 0.00 | 0.00 | 0.01 | 0.02 |
| transit_ridership | 0.11 | 0.11 | 0.00 | 0.01 | 0.00 | 0.01 | 0.01 | 0.06 |
| livestock | 0.04 | 0.04 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.01 |

### Load time (s)

``` r

by_workspace("load", \(x) sprintf("%.2f", x))
```

| Workspace | save() | saveRDS() | saveRDS(compress = FALSE) | qs_save() | qs_save(nthreads = 4) | rws_save(compress = “fast”) | rws_save(compress = “balanced”) | rws_save(compress = “compact”) |
|:---|---:|---:|---:|---:|---:|---:|---:|---:|
| flights | 1.36 | 1.30 | 1.09 | 0.52 | 0.35 | 0.07 | 0.05 | 0.15 |
| flight_models | 0.86 | 0.86 | 0.66 | 0.35 | 0.20 | 0.10 | 0.07 | 0.18 |
| flight_tables | 0.32 | 0.32 | 0.30 | 0.12 | 0.08 | 0.03 | 0.02 | 0.14 |
| diamonds | 0.07 | 0.07 | 0.03 | 0.04 | 0.01 | 0.04 | 0.03 | 0.04 |
| air_temperature | 0.10 | 0.10 | 0.03 | 0.05 | 0.02 | 0.04 | 0.02 | 0.02 |
| shakespeare | 0.45 | 0.45 | 0.36 | 0.20 | 0.16 | 0.09 | 0.09 | 0.11 |
| portfolio | 0.07 | 0.07 | 0.02 | 0.01 | 0.01 | 0.01 | 0.01 | 0.01 |
| rna_seq | 0.80 | 0.81 | 0.65 | 0.44 | 0.31 | 0.13 | 0.14 | 0.13 |
| microarray | 0.15 | 0.15 | 0.05 | 0.03 | 0.01 | 0.01 | 0.01 | 0.01 |
| single_cell | 0.14 | 0.14 | 0.07 | 0.06 | 0.02 | 0.05 | 0.06 | 0.04 |
| health_survey | 0.04 | 0.04 | 0.02 | 0.02 | 0.01 | 0.01 | 0.01 | 0.06 |
| storm_tracks | 0.04 | 0.05 | 0.04 | 0.01 | 0.01 | 0.01 | 0.00 | 0.01 |
| stock_returns | 0.10 | 0.10 | 0.04 | 0.04 | 0.02 | 0.01 | 0.02 | 0.02 |
| electricity | 0.02 | 0.02 | 0.01 | 0.01 | 0.00 | 0.01 | 0.00 | 0.01 |
| clinical_trial | 0.88 | 0.88 | 0.93 | 0.29 | 0.27 | 0.05 | 0.04 | 0.09 |
| health_records | 0.33 | 0.33 | 0.30 | 0.13 | 0.11 | 0.02 | 0.02 | 0.08 |
| bike_trips | 0.15 | 0.16 | 0.13 | 0.07 | 0.06 | 0.02 | 0.02 | 0.03 |
| commutes | 0.20 | 0.20 | 0.19 | 0.10 | 0.06 | 0.01 | 0.02 | 0.07 |
| covid | 0.13 | 0.13 | 0.12 | 0.05 | 0.04 | 0.01 | 0.01 | 0.04 |
| email_network | 0.04 | 0.03 | 0.03 | 0.01 | 0.01 | 0.01 | 0.01 | 0.01 |
| growth_panel | 0.02 | 0.02 | 0.01 | 0.01 | 0.00 | 0.00 | 0.00 | 0.00 |
| baseball | 0.13 | 0.13 | 0.10 | 0.05 | 0.04 | 0.02 | 0.02 | 0.09 |
| digits | 0.13 | 0.12 | 0.08 | 0.05 | 0.02 | 0.04 | 0.04 | 0.04 |
| census_income | 0.08 | 0.08 | 0.04 | 0.03 | 0.01 | 0.01 | 0.02 | 0.02 |
| github_events | 0.36 | 0.35 | 0.31 | 0.16 | 0.14 | 0.06 | 0.06 | 0.07 |
| hospital_events | 0.37 | 0.37 | 0.38 | 0.11 | 0.10 | 0.03 | 0.03 | 0.05 |
| exchange_rates | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| transit_ridership | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| livestock | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |

### Peak memory while saving

``` r

by_workspace("save_memory", scales::label_bytes())
```

| Workspace | save() | saveRDS() | saveRDS(compress = FALSE) | qs_save() | qs_save(nthreads = 4) | rws_save(compress = “fast”) | rws_save(compress = “balanced”) | rws_save(compress = “compact”) |
|:---|---:|---:|---:|---:|---:|---:|---:|---:|
| flights | 9 MB | 9 MB | 9 MB | 13 MB | 113 MB | 43 MB | 158 MB | 260 MB |
| flight_models | 1 MB | 1 MB | 639 kB | 4 MB | 163 MB | 101 MB | 206 MB | 322 MB |
| flight_tables | 197 kB | 197 kB | 0 B | 5 MB | 58 MB | 3 MB | 15 MB | 103 MB |
| diamonds | 115 kB | 115 kB | 0 B | 5 MB | 74 MB | 12 MB | 23 MB | 43 MB |
| air_temperature | 508 kB | 492 kB | 33 kB | 4 MB | 102 MB | 2 MB | 2 MB | 7 MB |
| shakespeare | 508 kB | 475 kB | 33 kB | 3 MB | 15 MB | 25 MB | 24 MB | 52 MB |
| portfolio | 197 kB | 180 kB | 0 B | 4 MB | 56 MB | 1 MB | 1 MB | 6 MB |
| rna_seq | 4 MB | 4 MB | 4 MB | 6 MB | 32 MB | 69 MB | 96 MB | 137 MB |
| microarray | 164 kB | 147 kB | 0 B | 4 MB | 45 MB | 2 MB | 0 B | 41 MB |
| single_cell | 0 B | 0 B | 0 B | 4 MB | 131 MB | 18 MB | 64 MB | 88 MB |
| health_survey | 229 kB | 213 kB | 0 B | 4 MB | 53 MB | 23 MB | 34 MB | 38 MB |
| storm_tracks | 573 kB | 573 kB | 115 kB | 3 MB | 5 MB | 459 kB | 2 MB | 11 MB |
| stock_returns | 492 kB | 475 kB | 16 kB | 6 MB | 107 MB | 2 MB | 8 MB | 38 MB |
| electricity | 147 kB | 66 kB | 0 B | 2 MB | 23 MB | 22 MB | 39 MB | 60 MB |
| clinical_trial | 344 kB | 229 kB | 0 B | 4 MB | 14 MB | 9 MB | 11 MB | 60 MB |
| health_records | 213 kB | 213 kB | 0 B | 3 MB | 17 MB | 5 MB | 15 MB | 65 MB |
| bike_trips | 475 kB | 492 kB | 33 kB | 3 MB | 11 MB | 19 MB | 31 MB | 60 MB |
| commutes | 197 kB | 197 kB | 0 B | 4 MB | 25 MB | 3 MB | 17 MB | 105 MB |
| covid | 213 kB | 147 kB | 0 B | 4 MB | 22 MB | 2 MB | 14 MB | 119 MB |
| email_network | 197 kB | 197 kB | 0 B | 4 MB | 21 MB | 4 MB | 13 MB | 47 MB |
| growth_panel | 82 kB | 82 kB | 0 B | 3 MB | 18 MB | 11 MB | 14 MB | 26 MB |
| baseball | 213 kB | 197 kB | 0 B | 4 MB | 28 MB | 32 MB | 66 MB | 101 MB |
| digits | 229 kB | 197 kB | 0 B | 4 MB | 142 MB | 3 MB | 4 MB | 28 MB |
| census_income | 82 kB | 98 kB | 0 B | 1 MB | 46 MB | 31 MB | 50 MB | 67 MB |
| github_events | 590 kB | 541 kB | 98 kB | 3 MB | 10 MB | 14 MB | 13 MB | 35 MB |
| hospital_events | 213 kB | 197 kB | 0 B | 5 MB | 28 MB | 8 MB | 11 MB | 66 MB |
| exchange_rates | 492 kB | 475 kB | 33 kB | 3 MB | 5 MB | 2 MB | 4 MB | 4 MB |
| transit_ridership | 229 kB | 213 kB | 0 B | 3 MB | 10 MB | 737 kB | 1 MB | 7 MB |
| livestock | 115 kB | 115 kB | 0 B | 3 MB | 5 MB | 2 MB | 2 MB | 9 MB |

### Peak memory while loading

``` r

by_workspace("load_memory", scales::label_bytes())
```

| Workspace | save() | saveRDS() | saveRDS(compress = FALSE) | qs_save() | qs_save(nthreads = 4) | rws_save(compress = “fast”) | rws_save(compress = “balanced”) | rws_save(compress = “compact”) |
|:---|---:|---:|---:|---:|---:|---:|---:|---:|
| flights | 371 MB | 370 MB | 371 MB | 374 MB | 735 MB | 194 MB | 199 MB | 259 MB |
| flight_models | 311 MB | 311 MB | 316 MB | 315 MB | 597 MB | 278 MB | 404 MB | 497 MB |
| flight_tables | 120 MB | 119 MB | 116 MB | 121 MB | 231 MB | 121 MB | 144 MB | 199 MB |
| diamonds | 36 MB | 36 MB | 37 MB | 41 MB | 70 MB | 78 MB | 71 MB | 72 MB |
| air_temperature | 67 MB | 67 MB | 67 MB | 70 MB | 107 MB | 68 MB | 68 MB | 68 MB |
| shakespeare | 53 MB | 54 MB | 53 MB | 56 MB | 95 MB | 58 MB | 59 MB | 64 MB |
| portfolio | 33 MB | 33 MB | 33 MB | 35 MB | 41 MB | 33 MB | 33 MB | 33 MB |
| rna_seq | 102 MB | 114 MB | 111 MB | 119 MB | 220 MB | 124 MB | 145 MB | 171 MB |
| microarray | 51 MB | 52 MB | 51 MB | 52 MB | 73 MB | 61 MB | 59 MB | 58 MB |
| single_cell | 124 MB | 123 MB | 123 MB | 127 MB | 213 MB | 124 MB | 132 MB | 139 MB |
| health_survey | 37 MB | 37 MB | 34 MB | 40 MB | 46 MB | 62 MB | 66 MB | 64 MB |
| storm_tracks | 8 MB | 8 MB | 10 MB | 10 MB | 21 MB | 3 MB | 5 MB | 7 MB |
| stock_returns | 82 MB | 82 MB | 82 MB | 83 MB | 154 MB | 97 MB | 97 MB | 95 MB |
| electricity | 14 MB | 14 MB | 14 MB | 17 MB | 24 MB | 29 MB | 41 MB | 52 MB |
| clinical_trial | 138 MB | 138 MB | 138 MB | 140 MB | 339 MB | 158 MB | 160 MB | 196 MB |
| health_records | 35 MB | 35 MB | 35 MB | 37 MB | 124 MB | 43 MB | 48 MB | 65 MB |
| bike_trips | 28 MB | 28 MB | 26 MB | 30 MB | 58 MB | 31 MB | 32 MB | 43 MB |
| commutes | 30 MB | 30 MB | 30 MB | 33 MB | 85 MB | 31 MB | 40 MB | 85 MB |
| covid | 33 MB | 33 MB | 33 MB | 35 MB | 76 MB | 34 MB | 36 MB | 96 MB |
| email_network | 12 MB | 12 MB | 13 MB | 16 MB | 32 MB | 11 MB | 12 MB | 26 MB |
| growth_panel | 9 MB | 9 MB | 9 MB | 12 MB | 17 MB | 21 MB | 19 MB | 22 MB |
| baseball | 34 MB | 31 MB | 32 MB | 36 MB | 66 MB | 57 MB | 56 MB | 72 MB |
| digits | 160 MB | 161 MB | 160 MB | 162 MB | 317 MB | 161 MB | 162 MB | 163 MB |
| census_income | 34 MB | 33 MB | 37 MB | 37 MB | 62 MB | 26 MB | 55 MB | 73 MB |
| github_events | 84 MB | 83 MB | 83 MB | 85 MB | 135 MB | 64 MB | 66 MB | 68 MB |
| hospital_events | 137 MB | 136 MB | 136 MB | 136 MB | 285 MB | 156 MB | 161 MB | 176 MB |
| exchange_rates | 852 kB | 1 MB | 852 kB | 3 MB | 3 MB | 4 MB | 4 MB | 3 MB |
| transit_ridership | 3 MB | 3 MB | 3 MB | 5 MB | 7 MB | 5 MB | 5 MB | 7 MB |
| livestock | 82 kB | 770 kB | 737 kB | 2 MB | 3 MB | 1 MB | 983 kB | 3 MB |

## What each encoding saves

For each switch enabled by default, we save every workspace with it at 0
and compare the file with the one that the mode’s defaults give. A
switch can leave the file unchanged if the writer skipped a trial or
tried it and found a better encoding. The size difference measures how
much the switch saves with all the other defaults in place. It can be
negative when one choice prevents a better encoding later.

Some switches also turn off the encodings that depend on them, and their
rows count what the group saves. `RWS_DEDUP_PAYLOADS=0` also turns off
transposed matrices. `RWS_MATRIX_ROWS=0` turns off row dictionaries,
including shared ones, and wide matrices. QR replay stays enabled.
Disabling prediction also removes group lookup in compact mode.
Disabling derived columns removes missing terms, logarithms, scattered
changes and context differences, disabling contexts removes steps,
differences and column order, disabling records removes adjacent
columns, and disabling float32 removes its strides. Savings for
overlapping trials cannot be added. Fast mode honors
`RWS_STRING_DELTAS`, `RWS_DEDUP_PAYLOADS` and `RWS_TRANSPOSE`. The
report marks opt-in encodings as off. The outlier plan and subdivision
have no switch. The [encodings
article](https://kevinushey.github.io/rws/articles/encodings.html) says
which mode tries what, and what each encoding saves on input built for
it.

``` r

encoding_summary <- corpus_encodings |>
  summarise(
    changed = sum(changed),
    saved = sum(saved),
    share = sum(saved) / sum(without),
    .by = c(mode, switch)
  ) |>
  right_join(
    encodings |>
      pivot_longer(all_of(codec_modes), names_to = "mode", values_to = "enabled"),
    by = c("mode", "switch")
  )

encoding_summary |>
  mutate(
    result = case_when(
      !enabled ~ "off",
      switch %in% unavailable ~ "not in this build",
      changed == 0 ~ "no change",
      .default = sprintf(
        "%d of %d, %s (%.2f%%)",
        changed,
        length(corpus),
        scales::label_bytes()(saved),
        100 * share
      )
    )
  ) |>
  select(encoding, switch, mode, result) |>
  pivot_wider(names_from = mode, values_from = result) |>
  select(encoding, switch, fast, balanced, compact) |>
  arrange(match(switch, encodings$switch)) |>
  knitr::kable(col.names = c("Encoding", "Switch", "Fast", "Balanced", "Compact"))
```

| Encoding | Switch | Fast | Balanced | Compact |
|:---|:---|:---|:---|:---|
| Integer differences | RWS_DELTA | off | 5 of 29, 31 kB (0.02%) | 12 of 29, 3 kB (0.00%) |
| Byte alignment | RWS_ALIGN | off | 9 of 29, 259 kB (0.16%) | 9 of 29, 24 kB (0.02%) |
| Prediction | RWS_PREDICT | off | 16 of 29, 8 MB (4.43%) | 23 of 29, 4 MB (3.01%) |
| Decimal prediction | RWS_DECIMAL_PREDICTION | off | 8 of 29, 3 MB (1.66%) | 3 of 29, 3 MB (1.86%) |
| Ordered doubles | RWS_ORDERED | off | off | 17 of 29, 580 kB (0.44%) |
| Float32 values | RWS_FLOAT32 | off | 2 of 29, 3 MB (1.56%) | 2 of 29, 2 MB (1.74%) |
| Float32 strides | RWS_FLOAT32_STRIDES | off | 1 of 29, 716 kB (0.43%) | 1 of 29, 716 kB (0.54%) |
| Grid of products and ratios | RWS_GRID | off | 5 of 29, 155 kB (0.09%) | 6 of 29, 33 kB (0.02%) |
| Per-element scales | RWS_SCALES | off | off | 3 of 29, 3 kB (0.00%) |
| Palette | RWS_PALETTE | off | off | 4 of 29, 982 kB (0.74%) |
| Patches | RWS_PATCHES | off | off | 7 of 29, 44 kB (0.03%) |
| Dominant values | RWS_DOMINANT | off | off | 18 of 29, 1 MB (0.91%) |
| Numeric runs | RWS_RLE | off | off | 15 of 29, 32 kB (0.02%) |
| Linear prediction | RWS_LINEAR | off | off | 15 of 29, 1 MB (0.80%) |
| Mixed radix | RWS_RADIX | off | off | 4 of 29, 180 kB (0.14%) |
| Derived columns | RWS_DERIVED | off | 20 of 29, 41 MB (20.02%) | 20 of 29, 39 MB (22.57%) |
| Missing terms | RWS_MISSING_TERMS | off | 5 of 29, 166 kB (0.10%) | 5 of 29, 100 kB (0.08%) |
| Scattered changes | RWS_CHANGES | off | 9 of 29, 123 kB (0.07%) | 5 of 29, 2 kB (0.00%) |
| Logarithms | RWS_LOG | off | 5 of 29, 7 MB (3.98%) | 5 of 29, 7 MB (4.84%) |
| Group lookup | RWS_GROUP_LOOKUP | off | off | 1 of 29, -1 kB (-0.00%) |
| Missing masks | RWS_MISSING_MASKS | off | off | 3 of 29, 121 kB (0.09%) |
| Row maps | RWS_ROW_MAPS | off | 12 of 29, 25 MB (12.96%) | 12 of 29, 12 MB (8.45%) |
| Character row maps | RWS_STRING_ROW_MAPS | off | 8 of 29, 5 MB (2.75%) | 7 of 29, 2 MB (1.26%) |
| Column contexts | RWS_CONTEXTS | off | off | 22 of 29, 8 MB (5.83%) |
| Column steps and differences | RWS_CONTEXT_STEPS | off | off | 11 of 29, 626 kB (0.47%) |
| Column order | RWS_COLUMN_ORDER | off | off | 4 of 29, 314 kB (0.24%) |
| Large dictionaries | RWS_LARGE_DICTIONARIES | off | off | 5 of 29, 61 kB (0.05%) |
| String deltas | RWS_STRING_DELTAS | 11 of 29, 3 MB (0.72%) | 10 of 29, 2 MB (1.02%) | 10 of 29, 2 MB (1.26%) |
| Timestamp strings | RWS_TIMESTAMPS | off | 1 of 29, 503 kB (0.30%) | 1 of 29, 475 kB (0.36%) |
| Date strings | RWS_DATES | off | off | 1 of 29, 61 kB (0.05%) |
| Digit strings | RWS_DIGITS | off | 5 of 29, 773 kB (0.47%) | 6 of 29, 542 kB (0.41%) |
| String planes | RWS_STRING_PLANES | off | 6 of 29, 114 kB (0.07%) | 5 of 29, 95 kB (0.07%) |
| Hexadecimal keys | RWS_HEX | off | 1 of 29, 122 kB (0.07%) | 1 of 29, 205 kB (0.15%) |
| Zstandard level 6 for text | RWS_TEXT_ZSTD | off | off | 20 of 29, 136 kB (0.10%) |
| Text prefix | RWS_TEXT_PREFIX | off | off | 12 of 29, 1 MB (1.01%) |
| Records | RWS_RECORDS | off | 1 of 29, 52 kB (0.03%) | 2 of 29, 387 kB (0.29%) |
| Adjacent columns | RWS_ADJACENT | off | off | 1 of 29, 336 kB (0.25%) |
| Equal payloads | RWS_DEDUP_PAYLOADS | 16 of 29, 9 MB (2.35%) | 18 of 29, 7 MB (3.95%) | 18 of 29, 7 MB (4.74%) |
| Transposed matrices | RWS_TRANSPOSE | 1 of 29, 7 MB (1.82%) | 1 of 29, 7 MB (3.83%) | 1 of 29, 6 MB (4.64%) |
| Matrix row dictionaries | RWS_MATRIX_ROWS | off | 18 of 29, 5 MB (3.10%) | 16 of 29, 14 MB (9.71%) |
| Shared numeric dictionaries | RWS_SHARED_DICTIONARIES | off | 5 of 29, 707 kB (0.43%) | 3 of 29, 644 kB (0.49%) |
| Matrix selections | RWS_MATRIX_SELECTIONS | 3 of 29, 18 MB (4.76%) | 3 of 29, 18 MB (9.71%) | 3 of 29, 16 MB (11.03%) |
| Replayed QR matrices | RWS_QR | off | 7 of 29, 32 MB (16.27%) | 7 of 29, 31 MB (19.08%) |
| Model matrix lookups | RWS_QR_LOOKUPS | off | 6 of 29, 643 kB (0.39%) | 6 of 29, 584 kB (0.44%) |
| Replayed fit vectors | RWS_FIT | off | 5 of 29, 8 MB (4.72%) | 5 of 29, 8 MB (5.65%) |
| Computed vectors of glm fits | RWS_GLM | off | 4 of 29, 4 MB (2.20%) | 4 of 29, 4 MB (2.62%) |
| Matrix products | RWS_PRODUCTS | off | off | 1 of 29, 3 MB (2.09%) |

Each cell gives the number of workspaces whose file changed with the
switch at 0, the bytes the switch saved in all of them together, and
what share that is of their size with the switch at 0. The next table
gives that share for each workspace, in percent. An empty cell means the
switch left the file unchanged. The encodings that save the most come
first in each mode, by their mean over the workspaces.

``` r

encoding_map(corpus_encodings, encodings, names(corpus)) |>
  knitr::raw_html()
```

|  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|----|
| fast | flights | flight_models | flight_tables | diamonds | air_temperature | shakespeare | portfolio | rna_seq | microarray | single_cell | health_survey | storm_tracks | stock_returns | electricity | clinical_trial | health_records | bike_trips | commutes | covid | email_network | growth_panel | baseball | digits | census_income | github_events | hospital_events | exchange_rates | transit_ridership | livestock |
| Matrix selections |  |  |  |  |  |  |  |  | 34.9 |  |  |  | 29.4 |  |  |  |  |  |  |  |  |  | 31.0 |  |  |  |  |  |  |
| Equal payloads |  | 0.6 |  | 0.1 |  |  |  | 1.3 | 34.6 | 0.0 | 14.8 | 6.6 | 0.0 | 5.7 | 2.7 | 0.1 |  |  |  |  | 0.0 | 1.9 |  |  |  | 0.3 | 0.7 | 0.2 |  |
| String deltas |  |  | 0.1 |  |  |  |  | 6.9 |  | 0.1 |  |  |  |  | 0.0 | 0.2 | 10.7 |  | 0.1 | 19.7 | 0.6 | 2.1 |  |  |  | 5.8 |  |  |  |
| Transposed matrices |  |  |  |  |  |  |  |  | 34.6 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| balanced | flights | flight_models | flight_tables | diamonds | air_temperature | shakespeare | portfolio | rna_seq | microarray | single_cell | health_survey | storm_tracks | stock_returns | electricity | clinical_trial | health_records | bike_trips | commutes | covid | email_network | growth_panel | baseball | digits | census_income | github_events | hospital_events | exchange_rates | transit_ridership | livestock |
| Derived columns | 49.5 | 36.6 | 11.2 | 3.2 | 81.5 |  |  | 7.7 |  | 0.1 | 4.3 |  | 54.9 | 33.5 | 21.7 |  | 19.0 | 1.6 |  | 1.3 | 2.5 | 14.4 |  | 10.2 |  | 0.3 | 33.8 | 2.6 |  |
| Replayed QR matrices | 76.0 | 47.3 |  | 1.0 |  |  |  |  |  |  | 4.6 |  |  | 63.2 |  |  |  |  |  |  |  | 44.4 |  | 84.0 |  |  |  |  |  |
| Row maps | 71.2 | 56.8 | 44.1 |  |  |  |  |  |  |  | 2.0 | 0.6 |  | 44.9 | 2.2 |  | 39.2 |  |  |  | 21.9 | 15.1 |  | 10.8 |  | 2.0 |  |  |  |
| Replayed fit vectors | 58.8 | 15.3 |  | 6.8 |  |  |  |  |  |  |  |  |  | 49.2 |  |  |  |  |  |  |  | 6.7 |  |  |  |  |  |  |  |
| Matrix selections |  |  |  |  |  |  |  |  | 34.9 |  |  |  | 54.9 |  |  |  |  |  |  |  |  |  | 31.0 |  |  |  |  |  |  |
| Prediction | 25.2 | 17.6 | 21.6 |  |  | 0.6 |  | 5.3 |  | 7.5 | 0.7 |  | 1.0 |  | 2.6 | 8.4 |  |  | 6.8 | 3.6 |  | 0.3 |  | 0.6 |  | 10.9 | 4.9 |  |  |
| Logarithms |  |  |  | 1.5 |  |  |  |  |  |  |  |  | 54.9 |  |  |  |  |  |  |  | 2.4 | 1.0 |  |  |  |  | 33.8 |  |  |
| Matrix row dictionaries | 0.7 | 27.2 |  | 10.3 |  |  |  | 1.3 |  | 0.0 | 6.6 |  | 7.0 | 2.8 | 1.0 | 0.0 |  | 19.0 | 2.1 | 2.0 |  | 7.2 |  | 3.2 | 0.2 |  | 0.3 | 1.4 |  |
| Character row maps | 32.2 | 20.5 | 17.5 |  |  |  |  |  |  |  |  | 0.6 |  |  | 1.8 |  | 9.0 |  |  |  |  | 0.5 |  |  |  | 1.4 |  |  |  |
| Computed vectors of glm fits |  | 30.2 |  |  |  |  |  | 0.0 |  |  | 2.5 |  |  |  |  |  |  |  |  |  |  |  |  | 25.8 |  |  |  |  |  |
| Decimal prediction |  |  | 0.1 | 0.6 |  |  |  |  |  |  |  |  | 33.3 | 4.4 | 0.1 |  |  |  | 0.2 |  |  |  |  |  |  |  | 10.7 | 1.4 |  |
| Float32 values |  |  |  |  | 31.8 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 10.4 |  |  |  |  |  |  |  |  |
| Equal payloads |  | 0.0 | 0.0 | 0.0 |  |  |  | 0.0 | 34.6 | 0.0 | 4.9 | 0.0 | 0.0 | 0.0 | 1.8 | 0.0 |  |  |  |  | 0.0 | 0.0 |  | 0.0 |  | -4.6 | 0.0 | 0.0 |  |
| Transposed matrices |  |  |  |  |  |  |  |  | 34.6 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Digit strings |  |  |  |  |  |  |  | 2.0 |  |  |  |  |  |  |  | 0.1 |  | 20.5 |  | 1.7 |  |  |  |  |  | 8.7 |  |  |  |
| Timestamp strings |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 27.7 |  |  |  |  |  |  |  |  |  |  |  |  |
| Model matrix lookups | 6.4 | 2.8 |  | 1.0 |  |  |  |  |  |  |  |  |  | 0.8 |  |  |  |  |  |  |  | 0.5 |  | 3.7 |  |  |  |  |  |
| Byte alignment |  |  | 2.9 |  |  |  |  | 0.0 |  |  | 0.8 | 0.3 |  |  | 2.3 |  |  |  |  | 0.1 |  |  |  | 0.1 |  | 8.5 |  | 0.0 |  |
| String deltas |  |  | 0.2 |  |  |  |  | 7.7 |  | 0.1 |  |  |  |  | 0.0 | 0.2 |  |  | 0.1 | 0.0 | 0.9 | 4.8 |  |  |  | -0.1 |  |  |  |
| Shared numeric dictionaries |  |  |  | 4.8 |  |  |  |  |  |  | 4.9 |  |  |  | 0.2 |  |  |  |  |  |  | 2.5 |  |  |  |  |  | 0.6 |  |
| Float32 strides |  |  |  |  | 12.4 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Records |  |  |  |  |  |  |  |  |  |  |  | 7.8 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| String planes |  |  |  |  |  |  |  |  |  | 0.0 |  |  |  |  |  | 0.0 | 5.7 |  |  |  | 0.4 | 0.6 |  |  | 0.0 |  |  |  |  |
| Grid of products and ratios |  |  |  |  |  |  |  |  |  |  | 0.5 |  |  |  |  |  | 3.0 |  | 2.0 |  | 1.2 |  |  |  |  | 0.1 |  |  |  |
| Missing terms |  |  | 1.2 |  |  |  |  |  |  |  | 0.4 |  |  |  | 4.4 |  |  |  |  |  | 0.0 |  |  |  |  | 0.2 |  |  |  |
| Hexadecimal keys |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 3.8 |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Scattered changes |  |  |  | 0.2 |  |  |  | 0.0 |  |  | 2.4 |  |  |  | 0.0 |  |  |  |  |  | 0.0 | 0.4 |  | 0.0 |  | 0.1 |  | 0.2 |  |
| Integer differences |  |  |  |  |  |  |  |  |  | 0.0 | 0.1 |  |  | 0.0 |  |  |  |  |  | 1.8 |  |  |  |  | 0.0 |  |  |  |  |
| compact | flights | flight_models | flight_tables | diamonds | air_temperature | shakespeare | portfolio | rna_seq | microarray | single_cell | health_survey | storm_tracks | stock_returns | electricity | clinical_trial | health_records | bike_trips | commutes | covid | email_network | growth_panel | baseball | digits | census_income | github_events | hospital_events | exchange_rates | transit_ridership | livestock |
| Derived columns | 61.6 | 42.0 | 11.5 | 2.2 | 81.5 |  |  | 7.6 |  | 0.2 | 0.7 |  | 55.2 | 37.1 | 14.6 | 3.3 | 20.1 |  |  | 0.0 | 2.5 | 16.1 |  | 9.1 |  | 0.2 | 37.6 | 1.1 |  |
| Column contexts | 45.8 | 27.1 | 40.0 | 0.7 |  | 0.1 |  |  |  | 0.2 | 12.1 | 1.4 |  | 13.7 | 57.2 | 26.9 | 19.3 | 20.5 | 7.4 | 0.6 | 0.2 | 13.6 |  | 1.1 | 0.2 | 52.9 |  | 10.0 | 5.7 |
| Replayed QR matrices | 86.2 | 56.7 |  | 1.3 |  |  |  |  |  |  | 5.6 |  |  | 68.7 |  |  |  |  |  |  |  | 51.3 |  | 85.9 |  |  |  |  |  |
| Row maps | 74.2 | 50.3 | 2.3 |  |  |  |  |  |  |  | 1.7 | 0.4 |  | 49.0 | 4.9 |  | 33.8 |  |  |  | 21.5 | 16.5 |  | 9.7 |  | -4.0 |  |  |  |
| Replayed fit vectors | 74.5 | 19.9 |  | 8.4 |  |  |  |  |  |  |  |  |  | 56.2 |  |  |  |  |  |  |  | 8.6 |  |  |  |  |  |  |  |
| Matrix row dictionaries | 0.1 | 35.1 |  | 16.5 |  |  |  | 0.7 |  | 40.9 | 10.4 |  | 7.8 |  | 0.1 |  |  | 10.3 | -0.8 |  | 0.0 | 3.7 | 0.1 | 3.6 | 0.3 |  | 0.4 |  |  |
| Matrix selections |  |  |  |  |  |  |  |  | 34.8 |  |  |  | 54.8 |  |  |  |  |  |  |  |  |  | 35.8 |  |  |  |  |  |  |
| Logarithms |  |  |  | 0.8 |  |  |  |  |  |  |  |  | 55.2 |  |  |  |  |  |  |  | 2.5 | 0.6 |  |  |  |  | 37.6 |  |  |
| Computed vectors of glm fits |  | 38.0 |  |  |  |  |  | 0.0 |  |  | 2.7 |  |  |  |  |  |  |  |  |  |  |  |  | 29.0 |  |  |  |  |  |
| Prediction | 1.4 | 3.2 | 2.3 | 8.9 |  | 0.8 |  | 5.9 |  | 12.3 | 0.3 | 0.0 | 1.3 | 0.1 | -0.3 | 1.3 | 0.3 | 1.5 | -0.8 | -2.4 | 0.0 | 0.0 |  | 4.7 |  | 1.3 | 15.5 |  | 6.9 |
| Character row maps | 29.8 | 14.0 | 0.8 |  |  |  |  |  |  |  |  | 0.4 |  |  | 3.8 |  | 6.9 |  |  |  |  | 0.7 |  |  |  |  |  |  |  |
| Decimal prediction |  |  |  | 0.0 |  |  |  |  |  |  |  |  | 32.2 |  |  |  |  |  |  |  |  |  |  |  |  |  | 9.3 |  |  |
| Float32 values |  |  |  |  | 29.7 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 8.9 |  |  |  |  |  |  |  |  |
| Equal payloads |  | 0.0 | 0.0 | 0.0 |  |  |  | 0.0 | 34.2 | 0.0 | 5.1 | 0.0 | 0.0 | 0.0 | 1.1 | 0.0 |  |  |  |  | 0.0 | 0.0 |  | 0.0 |  | -2.9 | 0.0 | 0.0 |  |
| Transposed matrices |  |  |  |  |  |  |  |  | 34.2 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Column steps and differences | 6.5 | 2.7 | 3.0 | 0.1 |  |  |  |  |  |  | 0.0 | 0.2 |  |  |  | 12.0 |  | 1.0 |  |  |  |  |  |  | 0.2 | 7.9 |  |  | 0.0 |
| Timestamp strings |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 33.4 |  |  |  |  |  |  |  |  |  |  |  |  |
| Digit strings |  |  |  |  |  |  |  | 2.0 |  |  |  |  |  |  |  | 0.2 |  | 13.9 |  | 1.9 |  |  |  |  | 0.2 | 14.1 |  |  |  |
| Matrix products |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 31.5 |  |  |  |  |  |  |
| Linear prediction | 1.7 | 0.7 | -0.4 | 10.2 |  |  |  | 0.6 |  | 0.0 | 0.0 |  |  |  | 0.7 |  | 6.1 |  | 0.0 | 0.0 |  | 0.1 |  | 4.9 |  | 0.8 |  | 5.6 |  |
| Text prefix | 1.5 | 0.3 |  |  |  | 8.9 |  | 0.5 | 0.0 |  |  |  |  |  | 0.1 |  |  | 0.0 | 0.0 | 1.0 |  | 0.2 |  |  | 15.2 | 0.0 |  |  |  |
| Column order | 5.4 | 2.2 | 3.0 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 16.3 |  |  |  |
| Ordered doubles | 0.6 | 2.3 |  |  |  |  |  | 0.1 | 0.1 | 0.1 | 5.9 | 0.2 | 0.9 | 0.0 | 0.1 |  |  | 0.5 | 4.2 |  | 2.1 | 0.8 | 0.1 | 1.1 |  |  | 4.2 |  |  |
| Model matrix lookups | 11.5 | 3.6 |  | 1.3 |  |  |  |  |  |  |  |  |  | 0.6 |  |  |  |  |  |  |  | 0.5 |  | 4.2 |  |  |  |  |  |
| Records |  |  |  |  |  |  |  |  |  |  |  | 8.1 |  |  |  |  |  |  | 10.6 |  |  |  |  |  |  |  |  |  |  |
| Shared numeric dictionaries |  |  |  | 5.6 |  |  |  |  |  |  | 7.1 |  |  |  |  |  |  |  |  |  |  | 3.0 |  |  |  |  |  |  |  |
| Palette |  |  |  |  |  |  |  | 0.0 |  | 0.6 |  |  |  | 1.8 |  |  |  |  |  |  |  |  | 12.7 |  |  |  |  |  |  |
| String deltas |  |  | 0.3 |  |  |  |  | 7.9 |  | 0.2 |  |  |  |  | -0.1 | 0.3 |  |  | 0.2 | 0.1 | 0.8 | 5.9 |  |  |  | -0.3 |  |  |  |
| Float32 strides |  |  |  |  | 12.3 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Dominant values |  | 0.0 | 0.0 | 0.4 |  |  |  | 0.0 |  | 4.9 | 0.1 |  |  | 0.0 | -0.3 | 0.0 | 0.0 | -2.0 |  | 0.0 | 0.1 | 0.0 | 7.5 | -0.1 |  | 0.7 |  | 0.0 |  |
| Adjacent columns |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 10.6 |  |  |  |  |  |  |  |  |  |  |
| Hexadecimal keys |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 9.6 |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Patches |  |  |  |  |  |  |  |  |  |  | 0.0 |  |  | 8.4 |  | 0.0 | 1.1 |  |  |  |  | 0.0 | 0.0 |  |  |  |  | -0.5 |  |
| Missing terms |  |  | 2.2 |  |  |  |  |  |  |  | 0.4 |  |  |  | 5.7 |  |  |  |  |  | 0.0 |  |  |  |  | 0.1 |  |  |  |
| String planes |  |  |  |  |  |  |  |  |  | 0.0 |  |  |  |  |  | 0.1 | 6.9 |  |  |  | 0.5 | 0.5 |  |  |  |  |  |  |  |
| Mixed radix | 3.6 | 1.5 | 1.9 |  |  |  |  |  |  |  |  |  |  |  | 0.0 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Missing masks |  |  |  |  |  |  |  |  |  |  | 2.7 |  |  |  |  |  |  |  |  |  | 2.4 | 0.3 |  |  |  |  |  |  |  |
| Zstandard level 6 for text | 0.1 | 0.2 | 0.1 | 0.0 |  | 0.5 |  | 0.1 | 0.0 | 0.1 | 0.0 |  |  | 0.0 | 0.3 | 1.9 | 0.0 | 0.0 | 0.1 | 0.0 |  | 0.5 |  | 0.0 | 0.0 | 0.2 |  |  |  |
| Grid of products and ratios |  |  |  |  |  |  |  |  |  |  | 0.1 |  |  | 1.0 |  |  | 0.3 |  | 0.2 |  | 1.0 |  |  |  |  | 0.4 |  |  |  |
| Large dictionaries |  |  |  |  |  | -0.1 |  |  |  | 0.0 |  |  |  |  |  | 0.0 |  |  |  |  |  | 2.1 |  |  | 0.4 |  |  |  |  |
| Date strings |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 2.4 |  |  |  |  |  |  |  |
| Byte alignment |  | 0.1 | -0.3 |  |  |  |  | 0.0 |  |  | 0.6 |  |  |  | 0.3 |  |  |  |  | 0.4 | 0.0 |  |  | 0.1 |  | 0.8 |  |  |  |
| Per-element scales |  |  |  |  |  |  |  |  |  |  | 0.0 |  |  |  | 0.1 |  |  |  |  |  |  |  |  |  |  |  |  |  | 1.7 |
| Numeric runs | 0.0 | 0.0 | 0.3 |  |  |  |  |  | 0.0 | 0.0 |  | 0.0 |  |  | 1.1 | 0.1 |  | 0.0 | 0.2 | 0.6 | 0.0 | 0.2 |  |  |  | -0.7 |  |  | 0.0 |
| Integer differences |  | 0.0 |  |  |  |  |  | 0.0 |  | 0.0 | 0.0 |  |  | 0.0 |  | 0.0 |  |  |  | 0.2 |  |  |  | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 |  |
| Scattered changes |  |  |  |  |  |  |  | 0.0 |  |  | 0.0 |  |  |  | 0.1 |  |  |  |  |  |  |  |  |  |  | 0.1 |  | 0.0 |  |
| Group lookup |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | -0.1 |  |  |  |  |  |  |  |  |  |  |  |  |  |

### Encodings that save little

``` r

compact_encodings <- encoding_summary |>
  filter(mode == "compact", enabled, !switch %in% unavailable)
rare <- compact_encodings |>
  filter(share < 0.001) |>
  arrange(changed, share)
```

Of the 47 switches enabled by default in compact mode on this build, 13
saved less than 0.1% of what the workspaces take with them at 0. A few
large workspaces can outweigh a big saving on a smaller one.

``` r

rare |>
  mutate(
    saved = scales::label_bytes()(saved),
    share = scales::percent(share, accuracy = 0.01)
  ) |>
  select(encoding, switch, changed, saved, share) |>
  knitr::kable(
    col.names = c("Encoding", "Switch", "Workspaces changed", "Bytes saved", "Share"),
    align = "llrrr"
  )
```

| Encoding | Switch | Workspaces changed | Bytes saved | Share |
|:---|:---|---:|---:|---:|
| Group lookup | RWS_GROUP_LOOKUP | 1 | -1 kB | 0.00% |
| Date strings | RWS_DATES | 1 | 61 kB | 0.05% |
| Per-element scales | RWS_SCALES | 3 | 3 kB | 0.00% |
| Missing masks | RWS_MISSING_MASKS | 3 | 121 kB | 0.09% |
| Scattered changes | RWS_CHANGES | 5 | 2 kB | 0.00% |
| Large dictionaries | RWS_LARGE_DICTIONARIES | 5 | 61 kB | 0.05% |
| String planes | RWS_STRING_PLANES | 5 | 95 kB | 0.07% |
| Missing terms | RWS_MISSING_TERMS | 5 | 100 kB | 0.08% |
| Grid of products and ratios | RWS_GRID | 6 | 33 kB | 0.02% |
| Patches | RWS_PATCHES | 7 | 44 kB | 0.03% |
| Byte alignment | RWS_ALIGN | 9 | 24 kB | 0.02% |
| Integer differences | RWS_DELTA | 12 | 3 kB | 0.00% |
| Numeric runs | RWS_RLE | 15 | 32 kB | 0.02% |

### Where each encoding helps

These are the largest percentage saving and increase for a single
workspace in compact mode, and the number of workspaces that saved more
than 1%. Both percentages use the size with the switch off. A dash means
no workspace got smaller or larger, respectively.

For files identical byte for byte, the last two columns count the
workspaces and give their median percentage change in save time.
Positive means slower with the switch on. The scorecard below describes
how the times were measured. Small differences can be noise. A trial
that ran and lost and one skipped altogether count alike here.

``` r

largest <- function(workspace, share) {
  i <- which.max(share)
  if (share[i] > 0)
    sprintf("%s (%.3g%%)", workspace[i], 100 * share[i])
  else
    "—"
}

corpus_encodings |>
  filter(mode == "compact", !switch %in% unavailable) |>
  mutate(share = saved / without) |>
  summarise(
    best = largest(workspace, share),
    above = sum(share > 0.01),
    worst = largest(workspace, -share),
    unchanged = sum(!changed),
    time = median((save_on / save_off - 1)[!changed]),
    .by = switch
  ) |>
  mutate(time = if_else(is.na(time), "—", sprintf("%+.1f%%", 100 * time))) |>
  knitr::kable(
    col.names = c("Switch", "Largest saving", "Over 1%", "Largest increase", "Unchanged", "Save time"),
    align = "llrlrr"
  )
```

| Switch | Largest saving | Over 1% | Largest increase | Unchanged | Save time |
|:---|:---|---:|:---|---:|---:|
| RWS_ADJACENT | covid (10.6%) | 1 | — | 28 | +0.0% |
| RWS_ALIGN | hospital_events (0.791%) | 0 | flight_tables (0.265%) | 20 | +0.0% |
| RWS_CHANGES | clinical_trial (0.0724%) | 0 | transit_ridership (0.0484%) | 24 | +0.8% |
| RWS_COLUMN_ORDER | hospital_events (16.3%) | 4 | — | 25 | +0.2% |
| RWS_CONTEXT_STEPS | health_records (12%) | 6 | — | 18 | +1.2% |
| RWS_CONTEXTS | clinical_trial (57.2%) | 16 | — | 7 | +0.3% |
| RWS_DATES | baseball (2.41%) | 1 | — | 28 | +0.1% |
| RWS_DECIMAL_PREDICTION | stock_returns (32.2%) | 2 | diamonds (0.0332%) | 26 | +0.1% |
| RWS_DEDUP_PAYLOADS | microarray (34.2%) | 3 | hospital_events (2.91%) | 11 | +0.3% |
| RWS_DELTA | email_network (0.187%) | 0 | — | 17 | -0.2% |
| RWS_DERIVED | air_temperature (81.5%) | 16 | — | 9 | +1.2% |
| RWS_DIGITS | hospital_events (14.1%) | 4 | — | 23 | +0.5% |
| RWS_DOMINANT | digits (7.54%) | 2 | commutes (1.97%) | 11 | +0.4% |
| RWS_FIT | flights (74.5%) | 5 | — | 24 | +0.4% |
| RWS_FLOAT32 | air_temperature (29.7%) | 2 | — | 27 | -0.1% |
| RWS_FLOAT32_STRIDES | air_temperature (12.3%) | 1 | — | 28 | +0.1% |
| RWS_GLM | flight_models (38%) | 3 | — | 25 | -0.1% |
| RWS_GRID | electricity (0.975%) | 0 | — | 23 | +0.3% |
| RWS_GROUP_LOOKUP | — | 0 | health_records (0.064%) | 28 | +0.3% |
| RWS_HEX | health_records (9.58%) | 1 | — | 28 | +0.2% |
| RWS_LARGE_DICTIONARIES | baseball (2.12%) | 1 | shakespeare (0.0512%) | 24 | +0.1% |
| RWS_LINEAR | diamonds (10.2%) | 5 | flight_tables (0.449%) | 14 | +0.7% |
| RWS_LOG | stock_returns (55.2%) | 3 | — | 24 | +0.4% |
| RWS_MATRIX_ROWS | single_cell (40.9%) | 8 | covid (0.763%) | 13 | +0.8% |
| RWS_MATRIX_SELECTIONS | stock_returns (54.8%) | 3 | — | 26 | +0.1% |
| RWS_MISSING_MASKS | health_survey (2.68%) | 2 | — | 26 | +0.1% |
| RWS_MISSING_TERMS | clinical_trial (5.73%) | 2 | — | 24 | +0.3% |
| RWS_ORDERED | health_survey (5.93%) | 6 | — | 12 | +1.4% |
| RWS_PALETTE | digits (12.7%) | 2 | — | 25 | +0.9% |
| RWS_PATCHES | electricity (8.42%) | 2 | transit_ridership (0.55%) | 22 | +0.2% |
| RWS_PREDICT | exchange_rates (15.5%) | 13 | email_network (2.36%) | 6 | +2.0% |
| RWS_PRODUCTS | digits (31.5%) | 1 | — | 28 | +0.3% |
| RWS_QR | flights (86.2%) | 7 | — | 22 | -0.0% |
| RWS_QR_LOOKUPS | flights (11.5%) | 4 | — | 23 | +0.5% |
| RWS_RADIX | flights (3.62%) | 3 | clinical_trial (0.00621%) | 25 | +0.7% |
| RWS_RECORDS | covid (10.6%) | 2 | — | 27 | -0.1% |
| RWS_RLE | clinical_trial (1.08%) | 1 | hospital_events (0.742%) | 14 | +0.3% |
| RWS_ROW_MAPS | flights (74.2%) | 10 | hospital_events (4.01%) | 17 | +0.6% |
| RWS_SCALES | livestock (1.66%) | 1 | — | 26 | +0.8% |
| RWS_SHARED_DICTIONARIES | health_survey (7.13%) | 3 | — | 26 | -0.2% |
| RWS_STRING_DELTAS | rna_seq (7.9%) | 2 | hospital_events (0.333%) | 19 | +0.1% |
| RWS_STRING_PLANES | bike_trips (6.91%) | 1 | — | 24 | +0.5% |
| RWS_STRING_ROW_MAPS | flights (29.8%) | 4 | — | 22 | +0.0% |
| RWS_TEXT_PREFIX | github_events (15.2%) | 4 | — | 17 | +0.6% |
| RWS_TEXT_ZSTD | health_records (1.87%) | 1 | — | 9 | -0.1% |
| RWS_TIMESTAMPS | bike_trips (33.4%) | 1 | — | 28 | +0.0% |
| RWS_TRANSPOSE | microarray (34.2%) | 1 | — | 28 | +0.2% |

For repeated measurements on individual inputs, run
`Rscript tools/encodings.R`. Its examples include tables and lists with
the same keys, and decimal and grid values with different numbers of
distinct values. Those cases stay separate from the workspace totals.

## Codec scorecard

These are proposed thresholds for including a trial in a mode. A failure
is a reason to investigate. It does not change the writer or reader. We
timed each setting 5 times on each of 29 workspaces. Use at least five
runs for timing comparisons, preferably on an idle machine. A subset of
the corpus gives a preliminary result only.

- **Size** requires positive net savings and either 0.1% across the
  whole corpus or both 2% and 32 KiB on one workspace. The example shows
  the biggest percentage saving among qualifying workspaces, if any.
- **Cost** is the extra time for one save and one load summed across all
  workspaces, divided by the net MiB saved. A negative cost means
  faster.
- **Save** is the 95th percentile increase in save time among workspaces
  saving less than 1%, including any that grew.
- **Load** is the change in total load time.

``` r

knitr::kable(codec_limits, col.names = c("Mode", "ms/MiB", "Save p95 (%)", "Load (%)"))
```

| Mode     | ms/MiB | Save p95 (%) | Load (%) |
|:---------|-------:|-------------:|---------:|
| fast     |      2 |            1 |        1 |
| balanced |     25 |            3 |        5 |
| compact  |    250 |            5 |       25 |

The two default saves bracket the trials. We reverse the order every
other run, taking the fastest save and load of each setting separately.
Identical files share a load time. A second measurement with the
defaults gives a control for timing noise. Treat failures close to that
noise as inconclusive. A dash means the measure does not apply. We check
the restored variables before scoring.

``` r

scores <- codec_scorecard(measured)
for (mode in codec_modes) {
  cat("\n\n## ", mode, "\n\n", sep = "")
  print(knitr::kable(codec_table(scores[scores$mode == mode, ], encodings)))
  cat("\n\n")
}
```

### fast

| Encoding | Saved | Example | ms/MiB | Save p95 | Load | Result |
|:---|:---|:---|:---|:---|:---|:---|
| Defaults vs. defaults | 0% | — | — | 2.75% | 1.38% | control |
| Matrix selections | 4.76% | microarray 34.88% (6,639,422 B) | -6.46 | 3.26% | -2.52% | Fail save |
| Equal payloads | 2.35% | microarray 34.64% (6,567,758 B) | -1.40 | 11.57% | 0.26% | Fail save |
| Transposed matrices | 1.82% | microarray 34.64% (6,567,633 B) | -0.49 | 4.96% | -0.10% | Fail save |
| String deltas | 0.72% | email_network 19.66% (339,730 B) | -1.90 | 4.56% | 0.29% | Fail save |

### balanced

| Encoding | Saved | Example | ms/MiB | Save p95 | Load | Result |
|:---|:---|:---|:---|:---|:---|:---|
| Defaults vs. defaults | 0% | — | — | 1.18% | -1.44% | control |
| Replayed QR matrices | 16.3% | census_income 83.96% (9,860,690 B) | 11.00 | 1.37% | 0.97% | pass |
| Matrix selections | 9.71% | stock_returns 54.90% (6,441,329 B) | -8.43 | 1.49% | -2.83% | pass |
| Replayed fit vectors | 4.72% | flights 58.74% (5,539,046 B) | -5.15 | 1.16% | -1.30% | pass |
| Logarithms | 3.98% | stock_returns 54.90% (6,443,165 B) | 1.57 | 1.08% | 0.36% | pass |
| Equal payloads | 3.95% | microarray 34.64% (6,567,758 B) | -8.25 | 1.35% | -0.43% | pass |
| Transposed matrices | 3.83% | microarray 34.64% (6,567,633 B) | -3.12 | 1.11% | -0.17% | pass |
| Character row maps | 2.75% | flights 32.18% (1,846,291 B) | -7.09 | 1.30% | -0.85% | pass |
| Computed vectors of glm fits | 2.2% | flight_models 30.17% (2,964,534 B) | -7.18 | 1.19% | -0.16% | pass |
| Float32 values | 1.56% | air_temperature 31.82% (2,371,976 B) | 10.14 | 1.67% | -0.68% | pass |
| String deltas | 1.02% | rna_seq 7.73% (1,482,674 B) | -17.22 | 1.54% | -1.63% | pass |
| Digit strings | 0.467% | commutes 20.54% (340,174 B) | 0.04 | 2.87% | 0.48% | pass |
| Float32 strides | 0.433% | air_temperature 12.35% (716,246 B) | 4.58 | 1.77% | -0.31% | pass |
| Shared numeric dictionaries | 0.427% | health_survey 4.88% (170,253 B) | 7.72 | 2.23% | -0.42% | pass |
| Model matrix lookups | 0.389% | flights 6.43% (267,184 B) | -293 | 0.97% | -0.88% | pass |
| Timestamp strings | 0.305% | bike_trips 27.70% (503,341 B) | 10.25 | 1.51% | -0.34% | pass |
| Hexadecimal keys | 0.0738% | health_records 3.78% (121,630 B) | -37.69 | 1.18% | -0.11% | pass |
| Records | 0.0315% | storm_tracks 7.85% (51,863 B) | -93.02 | 1.62% | -0.02% | pass |
| Derived columns | 20% | air_temperature 81.47% (22,351,924 B) | 1.71 | 6.09% | -1.66% | Fail save |
| Row maps | 13% | flights 71.14% (9,593,892 B) | -5.52 | 8.78% | -5.40% | Fail save |
| Prediction | 4.43% | flights 25.14% (1,306,997 B) | 13.39 | 3.17% | 2.22% | Fail save |
| Matrix row dictionaries | 3.1% | flight_models 27.19% (2,562,026 B) | 45.00 | 48.35% | -3.19% | Fail cost, save |
| Decimal prediction | 1.66% | stock_returns 33.33% (2,646,106 B) | 3.61 | 3.56% | 0.89% | Fail save |
| Byte alignment | 0.157% | hospital_events 8.50% (51,376 B) | 49.77 | 1.74% | -0.31% | Fail cost |
| Missing terms | 0.1% | clinical_trial 4.37% (103,941 B) | 54.95 | 1.65% | 0.15% | Fail cost |
| Grid of products and ratios | 0.094% | bike_trips 3.01% (40,819 B) | 56.49 | 1.54% | -0.20% | Fail cost |
| Scattered changes | 0.0743% | health_survey 2.42% (82,298 B) | 100 | 2.72% | -0.71% | Fail cost |
| String planes | 0.0695% | bike_trips 5.73% (79,906 B) | 141 | 4.60% | -0.27% | Fail cost, save |
| Integer differences | 0.0187% | email_network 1.85% (22,339 B) | -419 | 1.32% | -1.52% | Fail size |

### compact

| Encoding | Saved | Example | ms/MiB | Save p95 | Load | Result |
|:---|:---|:---|:---|:---|:---|:---|
| Defaults vs. defaults | 0% | — | — | 4.82% | 0.90% | control |
| Matrix selections | 11% | stock_returns 54.85% (6,352,632 B) | -12.81 | 4.73% | -0.49% | pass |
| Transposed matrices | 4.64% | microarray 34.20% (6,431,464 B) | 4.16 | 4.24% | -0.11% | pass |
| Computed vectors of glm fits | 2.62% | flight_models 37.99% (2,830,405 B) | -1.46 | 4.73% | -0.14% | pass |
| Matrix products | 2.09% | digits 31.52% (2,813,405 B) | 32.45 | 4.84% | 1.61% | pass |
| Decimal prediction | 1.86% | stock_returns 32.22% (2,485,864 B) | -2.14 | 2.64% | 0.45% | pass |
| Float32 values | 1.74% | air_temperature 29.75% (2,152,258 B) | 30.49 | 2.18% | 0.26% | pass |
| String deltas | 1.26% | rna_seq 7.90% (1,484,350 B) | -1.36 | 2.36% | -1.25% | pass |
| Character row maps | 1.26% | flights 29.79% (791,755 B) | -248 | 2.70% | -7.11% | pass |
| Text prefix | 1.01% | github_events 15.15% (523,584 B) | 135 | 4.29% | 2.36% | pass |
| Digit strings | 0.408% | commutes 13.88% (136,588 B) | -154 | 2.47% | 0.74% | pass |
| Timestamp strings | 0.358% | bike_trips 33.41% (474,797 B) | 41.50 | 4.81% | -0.17% | pass |
| Records | 0.292% | covid 10.55% (335,535 B) | 137 | 3.92% | -0.04% | pass |
| Adjacent columns | 0.253% | covid 10.55% (335,535 B) | 105 | 3.08% | -0.12% | pass |
| Hexadecimal keys | 0.155% | health_records 9.58% (204,821 B) | 215 | 4.36% | -0.09% | pass |
| Derived columns | 22.6% | air_temperature 81.47% (22,351,924 B) | 3.51 | 9.22% | -5.51% | Fail save |
| Replayed QR matrices | 19.1% | flights 86.16% (11,615,062 B) | 13.65 | 6.75% | 1.35% | Fail save |
| Matrix row dictionaries | 9.71% | single_cell 40.93% (9,348,114 B) | 59.09 | 17.78% | -2.59% | Fail save |
| Row maps | 8.45% | flights 74.17% (5,357,952 B) | -157 | 6.16% | -20.64% | Fail save |
| Column contexts | 5.83% | clinical_trial 57.24% (947,877 B) | 370 | 50.36% | 82.23% | Fail cost, save, load |
| Replayed fit vectors | 5.65% | flights 74.47% (5,443,435 B) | -1.81 | 6.25% | -0.66% | Fail save |
| Logarithms | 4.84% | stock_returns 55.20% (6,443,165 B) | 12.50 | 5.45% | 0.40% | Fail save |
| Equal payloads | 4.74% | microarray 34.20% (6,431,561 B) | -29.28 | 5.42% | -0.45% | Fail save |
| Prediction | 3.01% | exchange_rates 15.47% (46,520 B) | 160 | 13.33% | -4.19% | Fail save |
| Dominant values | 0.905% | digits 7.54% (498,284 B) | 139 | 5.57% | -2.69% | Fail save |
| Linear prediction | 0.802% | diamonds 10.24% (742,427 B) | 115 | 6.33% | -2.06% | Fail save |
| Palette | 0.738% | digits 12.71% (889,806 B) | 98.40 | 5.27% | -1.88% | Fail save |
| Float32 strides | 0.539% | air_temperature 12.35% (716,129 B) | 69.21 | 5.10% | -0.18% | Fail save |
| Shared numeric dictionaries | 0.485% | health_survey 7.13% (183,280 B) | 80.62 | 5.44% | 0.12% | Fail save |
| Column steps and differences | 0.472% | health_records 12.02% (264,146 B) | 740 | 15.96% | 4.04% | Fail cost, save |
| Model matrix lookups | 0.44% | flights 11.46% (241,563 B) | -987 | 5.38% | -0.63% | Fail save |
| Ordered doubles | 0.437% | health_survey 5.93% (150,287 B) | 405 | 7.57% | 0.90% | Fail cost, save |
| Column order | 0.237% | hospital_events 16.27% (37,119 B) | 445 | 4.07% | 0.39% | Fail cost |
| Mixed radix | 0.136% | flights 3.62% (70,054 B) | 1,088 | 5.55% | -0.83% | Fail cost, save |
| Zstandard level 6 for text | 0.103% | health_records 1.87% (36,768 B) | 1,245 | 12.79% | 0.14% | Fail cost, save |
| Missing masks | 0.0914% | health_survey 2.68% (65,821 B) | 925 | 3.87% | 0.08% | Fail cost |
| Missing terms | 0.0757% | clinical_trial 5.73% (43,028 B) | 788 | 3.82% | 0.21% | Fail cost |
| String planes | 0.0717% | bike_trips 6.91% (70,273 B) | 491 | 3.78% | 0.40% | Fail cost |
| Large dictionaries | 0.0462% | baseball 2.12% (53,032 B) | 2,148 | 5.97% | 1.52% | Fail cost, save |
| Date strings | 0.0459% | baseball 2.41% (60,585 B) | 839 | 4.60% | 0.32% | Fail cost |
| Patches | 0.0334% | electricity 8.42% (34,734 B) | 2,420 | 3.88% | 0.58% | Fail cost |
| Grid of products and ratios | 0.0248% | electricity 0.98% (3,721 B) | 2,285 | 5.28% | 0.26% | Fail size, cost, save |
| Numeric runs | 0.0245% | clinical_trial 1.08% (7,696 B) | 2,302 | 3.15% | -0.71% | Fail size, cost |
| Byte alignment | 0.0183% | hospital_events 0.79% (1,524 B) | 1,834 | 2.71% | -1.21% | Fail size, cost |
| Per-element scales | 0.00253% | livestock 1.66% (2,249 B) | 31,766 | 6.10% | 0.36% | Fail size, cost, save |
| Integer differences | 0.0023% | email_network 0.19% (1,999 B) | 8,253 | 3.17% | 0.19% | Fail size, cost |
| Scattered changes | 0.0012% | clinical_trial 0.07% (513 B) | 32,373 | 4.95% | -0.77% | Fail size, cost |
| Group lookup | -0.000937% | — | — | 5.06% | -0.08% | Fail size, save |

## Versions and machine

``` r

copyrights <- readLines(system.file("COPYRIGHTS", package = "rws"), n = 1)
zstd_version <- regmatches(copyrights, regexpr("[0-9]+\\.[0-9]+\\.[0-9]+", copyrights))
stopifnot(length(zstd_version) == 1)

checkout <- tryCatch(
  system2("git", c("rev-parse", "--short", "HEAD"), stdout = TRUE, stderr = FALSE),
  error = function(e) NA_character_,
  warning = function(w) NA_character_
)

processor <- switch(
  Sys.info()[["sysname"]],
  Darwin = system2("sysctl", c("-n", "machdep.cpu.brand_string"), stdout = TRUE),
  Linux = sub(".*:\\s*", "", grep("^model name", readLines("/proc/cpuinfo"), value = TRUE)[1]),
  Windows = Sys.getenv("PROCESSOR_IDENTIFIER"),
  NA_character_
)

tibble::tribble(
  ~Item, ~Value,
  "R", R.version.string,
  "rws", as.character(packageVersion("rws")),
  "Zstandard bundled with rws", zstd_version,
  "qs2", as.character(packageVersion("qs2")),
  "Commit of the checkout", checkout,
  "Processor", processor,
  "Physical cores", as.character(ps::ps_cpu_count(logical = FALSE)),
  "Memory", scales::label_bytes()(ps::ps_system_memory()$total),
  "Operating system", utils::osVersion
) |>
  knitr::kable()
```

| Item                       | Value                        |
|:---------------------------|:-----------------------------|
| R                          | R version 4.6.1 (2026-06-24) |
| rws                        | 0.3.0                        |
| Zstandard bundled with rws | 1.6.0                        |
| qs2                        | 0.5.0                        |
| Commit of the checkout     | 1257a3e2                     |
| Processor                  | Apple M4 Pro                 |
| Physical cores             | 14                           |
| Memory                     | 52 GB                        |
| Operating system           | macOS Golden Gate 27.2.1     |

qs2 bundles its own Zstandard and does not report its version. The
report measures the installed rws. It can come from another checkout if
its codec catalogue matches the one in this checkout.

## Session info

``` r

sessionInfo()
```

    ## R version 4.6.1 (2026-06-24)
    ## Platform: aarch64-apple-darwin23
    ## Running under: macOS Golden Gate 27.2.1
    ## 
    ## Matrix products: default
    ## BLAS:   /Library/Frameworks/R.framework/Versions/4.6/Resources/lib/libRblas.0.dylib 
    ## LAPACK: /Library/Frameworks/R.framework/Versions/4.6/Resources/lib/libRlapack.dylib;  LAPACK version 3.12.1
    ## 
    ## locale:
    ## [1] en_US.UTF-8/en_US.UTF-8/en_US.UTF-8/C/en_US.UTF-8/en_US.UTF-8
    ## 
    ## time zone: America/Los_Angeles
    ## tzcode source: internal
    ## 
    ## attached base packages:
    ## [1] stats     graphics  grDevices utils     datasets  methods   base     
    ## 
    ## other attached packages:
    ## [1] rws_0.3.0     qs2_0.5.0     tidyr_1.3.2   ggplot2_4.0.5 forcats_1.0.1
    ## [6] dplyr_1.2.1   bench_1.1.4  
    ## 
    ## loaded via a namespace (and not attached):
    ##   [1] RcppAnnoy_0.0.23            splines_4.6.1              
    ##   [3] tibble_3.3.1                xts_0.14.3                 
    ##   [5] fastDummies_1.7.6           lifecycle_1.0.5            
    ##   [7] Rdpack_2.6.6                sf_1.1-4                   
    ##   [9] globals_0.21.0              processx_3.10.0            
    ##  [11] lattice_0.22-9              MASS_7.3-65                
    ##  [13] survey_4.5                  magrittr_2.0.5             
    ##  [15] limma_4.0.1                 sass_0.5.0                 
    ##  [17] rmarkdown_2.33              jquerylib_0.1.4            
    ##  [19] yaml_2.3.12                 otel_0.3.0                 
    ##  [21] Seurat_6.0.1                sctransform_0.4.3          
    ##  [23] charport_0.3.0              spam_2.11-4                
    ##  [25] sp_2.2-4                    qrmdata_2025-07-24-3       
    ##  [27] cowplot_1.2.0               pbapply_1.7-5              
    ##  [29] DBI_1.4.0                   minqa_1.2.8                
    ##  [31] RColorBrewer_1.1-3          lubridate_1.9.5            
    ##  [33] abind_1.4-8                 Rtsne_0.17                 
    ##  [35] GenomicRanges_1.66.0        purrr_1.3.0                
    ##  [37] BiocGenerics_0.60.1         sandwich_3.1-3             
    ##  [39] rappdirs_0.3.4              IRanges_2.48.0             
    ##  [41] S4Vectors_0.52.1            dreamerr_1.5.0             
    ##  [43] ggrepel_0.9.8               irlba_2.4.1                
    ##  [45] listenv_1.2.0               terra_1.9-67               
    ##  [47] anytime_0.3.13              units_1.1-2                
    ##  [49] RSpectra_0.16-2             modeldata_1.6.0            
    ##  [51] parallelly_1.50.0           codetools_0.2-20           
    ##  [53] DelayedArray_0.40.0         tidyselect_1.2.1           
    ##  [55] shape_1.4.6.1               farver_2.1.2               
    ##  [57] lme4_2.1-0                  matrixStats_1.6.0          
    ##  [59] stats4_4.6.1                Seqinfo_1.4.0              
    ##  [61] jsonlite_2.1.0              e1071_1.7-17               
    ##  [63] pwt10_10.01-0               Formula_1.2-6              
    ##  [65] progressr_1.2.0             ggridges_0.5.7             
    ##  [67] survival_3.8-6              iterators_1.0.14           
    ##  [69] foreach_1.5.2               ALL_1.56.0                 
    ##  [71] tools_4.6.1                 ica_1.0-3                  
    ##  [73] Rcpp_1.1.2                  glue_1.8.1                 
    ##  [75] gridExtra_2.3.1             SparseArray_1.14.0         
    ##  [77] xfun_0.64                   ranger_0.18.0              
    ##  [79] DESeq2_1.54.2               MatrixGenerics_1.26.0      
    ##  [81] numDeriv_2016.8-1.1         withr_3.0.3                
    ##  [83] fastmap_1.2.0               mitools_2.7                
    ##  [85] boot_1.3-32                 spData_2.3.5               
    ##  [87] eventdataR_0.3.1            callr_3.8.0                
    ##  [89] digest_0.6.39               timechange_0.4.0           
    ##  [91] R6_2.6.1                    scattermore_1.2            
    ##  [93] airway_1.34.0               generics_0.1.4             
    ##  [95] pls_2.9-0                   data.table_1.18.6.1        
    ##  [97] class_7.3-23                httr_1.4.9                 
    ##  [99] S4Arrays_1.14.3             uwot_0.2.5                 
    ## [101] pkgconfig_2.0.3             gtable_0.3.6               
    ## [103] S7_1.0.1                    XVector_0.54.0             
    ## [105] furrr_0.4.0                 htmltools_0.5.9            
    ## [107] dotCall64_1.2               nycflights13_1.0.2         
    ## [109] SeuratObject_5.4.0          scales_1.4.0               
    ## [111] Biobase_2.74.1              png_0.1-9                  
    ## [113] reformulas_0.4.4            tsibble_1.2.0              
    ## [115] knitr_1.53                  tzdb_0.5.0                 
    ## [117] reshape2_1.4.5              nlme_3.1-169               
    ## [119] nloptr_2.2.1                proxy_0.4-29               
    ## [121] cachem_1.1.0                zoo_1.9-1                  
    ## [123] rsample_1.3.2               stringr_1.6.0              
    ## [125] KernSmooth_2.23-26          parallel_4.6.1             
    ## [127] stringmagic_1.3.0           pillar_1.11.1              
    ## [129] grid_4.6.1                  vctrs_0.7.4                
    ## [131] RANN_2.6.3                  fixest_0.14.2              
    ## [133] cluster_2.1.8.2             evaluate_1.0.5             
    ## [135] readr_2.2.0                 cli_3.6.6                  
    ## [137] locfit_1.5-9.12             compiler_4.6.1             
    ## [139] rlang_1.3.0                 future.apply_1.21.0        
    ## [141] labeling_0.4.3              classInt_0.4-11            
    ## [143] ps_1.9.3                    plyr_1.8.9                 
    ## [145] stringi_1.8.9               pharmaverseadam_1.4.0      
    ## [147] viridisLite_0.4.3           BiocParallel_1.48.1        
    ## [149] glmnet_5.2                  Matrix_1.7-5               
    ## [151] Lahman_14.0-0               RcppHNSW_0.7.0             
    ## [153] hms_1.1.4                   patchwork_1.3.2            
    ## [155] future_1.83.0               tsibbledata_0.4.1          
    ## [157] statmod_1.5.3               SummarizedExperiment_1.44.0
    ## [159] haven_2.6.1                 rbibutils_2.4.1            
    ## [161] igraph_2.3.4                RcppParallel_6.2.2         
    ## [163] bslib_0.12.0
