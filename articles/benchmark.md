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
| save() | workspace.RData | 100 MB | 9.10 | 1.29 | 9 MB | 371 MB |
| saveRDS() | workspace.rds | 100 MB | 9.27 | 1.30 | 9 MB | 371 MB |
| saveRDS(compress = FALSE) | uncompressed.rds | 410 MB | 1.00 | 1.08 | 9 MB | 371 MB |
| qs_save() | workspace.qs2 | 95 MB | 0.84 | 0.51 | 13 MB | 374 MB |
| qs_save(nthreads = 4) | threads.qs2 | 95 MB | 0.28 | 0.33 | 113 MB | 740 MB |
| rws_save(compress = “fast”) | fast.rws | 65 MB | 0.14 | 0.07 | 17 MB | 194 MB |
| rws_save(compress = “balanced”) | balanced.rws | 4 MB | 0.20 | 0.05 | 44 MB | 196 MB |
| rws_save(compress = “compact”) | compact.rws | 2 MB | 0.53 | 0.14 | 82 MB | 213 MB |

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
| air_temperature | 29 MB | 29 MB | 67 MB | 29 MB | 29 MB | 30 MB | 3 MB | 3 MB |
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
| digits | 15 MB | 15 MB | 161 MB | 13 MB | 13 MB | 10 MB | 10 MB | 3 MB |
| census_income | 17 MB | 17 MB | 45 MB | 16 MB | 16 MB | 12 MB | 2 MB | 2 MB |
| github_events | 7 MB | 7 MB | 52 MB | 6 MB | 6 MB | 4 MB | 4 MB | 3 MB |
| hospital_events | 2 MB | 2 MB | 153 MB | 1 MB | 1 MB | 1 MB | 553 kB | 191 kB |
| exchange_rates | 702 kB | 702 kB | 1 MB | 562 kB | 562 kB | 529 kB | 307 kB | 254 kB |
| transit_ridership | 849 kB | 849 kB | 4 MB | 851 kB | 851 kB | 493 kB | 472 kB | 325 kB |
| livestock | 252 kB | 252 kB | 2 MB | 156 kB | 156 kB | 161 kB | 89 kB | 61 kB |

### Save time (s)

``` r

by_workspace("save", \(x) sprintf("%.2f", x))
```

| Workspace | save() | saveRDS() | saveRDS(compress = FALSE) | qs_save() | qs_save(nthreads = 4) | rws_save(compress = “fast”) | rws_save(compress = “balanced”) | rws_save(compress = “compact”) |
|:---|---:|---:|---:|---:|---:|---:|---:|---:|
| flights | 9.10 | 9.27 | 1.00 | 0.84 | 0.28 | 0.14 | 0.20 | 0.53 |
| flight_models | 6.94 | 6.91 | 0.66 | 0.72 | 0.20 | 0.21 | 0.28 | 0.68 |
| flight_tables | 2.21 | 2.21 | 0.28 | 0.20 | 0.07 | 0.07 | 0.09 | 0.46 |
| diamonds | 1.81 | 1.81 | 0.04 | 0.12 | 0.04 | 0.12 | 0.20 | 0.48 |
| air_temperature | 2.74 | 2.74 | 0.04 | 0.20 | 0.06 | 0.12 | 0.16 | 0.20 |
| shakespeare | 0.93 | 0.93 | 0.22 | 0.17 | 0.07 | 0.05 | 0.05 | 0.21 |
| portfolio | 0.76 | 0.75 | 0.03 | 0.02 | 0.01 | 0.02 | 0.02 | 0.04 |
| rna_seq | 2.50 | 2.50 | 0.29 | 0.29 | 0.09 | 0.09 | 0.13 | 0.26 |
| microarray | 1.21 | 1.21 | 0.05 | 0.04 | 0.01 | 0.01 | 0.01 | 0.02 |
| single_cell | 2.32 | 2.32 | 0.10 | 0.18 | 0.05 | 0.13 | 0.16 | 0.58 |
| health_survey | 0.78 | 0.78 | 0.03 | 0.06 | 0.02 | 0.06 | 0.12 | 0.72 |
| storm_tracks | 0.12 | 0.12 | 0.04 | 0.02 | 0.01 | 0.01 | 0.01 | 0.03 |
| stock_returns | 2.09 | 2.07 | 0.05 | 0.13 | 0.04 | 0.04 | 0.12 | 0.26 |
| electricity | 0.26 | 0.26 | 0.01 | 0.03 | 0.01 | 0.02 | 0.04 | 0.07 |
| clinical_trial | 1.36 | 1.36 | 0.87 | 0.30 | 0.23 | 0.06 | 0.09 | 0.48 |
| health_records | 0.79 | 0.80 | 0.28 | 0.12 | 0.07 | 0.03 | 0.04 | 0.23 |
| bike_trips | 0.55 | 0.55 | 0.10 | 0.07 | 0.03 | 0.03 | 0.03 | 0.09 |
| commutes | 0.62 | 0.62 | 0.18 | 0.08 | 0.04 | 0.02 | 0.03 | 0.22 |
| covid | 0.58 | 0.58 | 0.13 | 0.06 | 0.03 | 0.02 | 0.05 | 0.21 |
| email_network | 0.32 | 0.32 | 0.03 | 0.02 | 0.01 | 0.01 | 0.02 | 0.10 |
| growth_panel | 0.36 | 0.36 | 0.01 | 0.02 | 0.01 | 0.01 | 0.02 | 0.12 |
| baseball | 0.91 | 0.91 | 0.07 | 0.07 | 0.02 | 0.03 | 0.07 | 0.39 |
| digits | 1.59 | 1.58 | 0.10 | 0.13 | 0.04 | 0.11 | 0.12 | 0.30 |
| census_income | 1.05 | 1.05 | 0.05 | 0.06 | 0.02 | 0.04 | 0.23 | 0.33 |
| github_events | 0.65 | 0.65 | 0.24 | 0.13 | 0.07 | 0.05 | 0.05 | 0.12 |
| hospital_events | 0.73 | 0.72 | 0.38 | 0.12 | 0.09 | 0.03 | 0.04 | 0.24 |
| exchange_rates | 0.05 | 0.05 | 0.00 | 0.00 | 0.00 | 0.00 | 0.01 | 0.01 |
| transit_ridership | 0.10 | 0.10 | 0.00 | 0.01 | 0.00 | 0.00 | 0.01 | 0.05 |
| livestock | 0.03 | 0.03 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.01 |

### Load time (s)

``` r

by_workspace("load", \(x) sprintf("%.2f", x))
```

| Workspace | save() | saveRDS() | saveRDS(compress = FALSE) | qs_save() | qs_save(nthreads = 4) | rws_save(compress = “fast”) | rws_save(compress = “balanced”) | rws_save(compress = “compact”) |
|:---|---:|---:|---:|---:|---:|---:|---:|---:|
| flights | 1.29 | 1.30 | 1.08 | 0.51 | 0.33 | 0.07 | 0.05 | 0.14 |
| flight_models | 0.84 | 0.84 | 0.66 | 0.34 | 0.20 | 0.09 | 0.05 | 0.15 |
| flight_tables | 0.31 | 0.31 | 0.29 | 0.12 | 0.07 | 0.03 | 0.02 | 0.13 |
| diamonds | 0.07 | 0.07 | 0.03 | 0.04 | 0.01 | 0.03 | 0.03 | 0.03 |
| air_temperature | 0.10 | 0.09 | 0.03 | 0.05 | 0.02 | 0.03 | 0.02 | 0.02 |
| shakespeare | 0.34 | 0.34 | 0.27 | 0.14 | 0.11 | 0.06 | 0.07 | 0.08 |
| portfolio | 0.07 | 0.07 | 0.01 | 0.01 | 0.01 | 0.01 | 0.01 | 0.01 |
| rna_seq | 0.61 | 0.61 | 0.48 | 0.33 | 0.26 | 0.11 | 0.11 | 0.11 |
| microarray | 0.13 | 0.14 | 0.04 | 0.03 | 0.01 | 0.01 | 0.01 | 0.01 |
| single_cell | 0.14 | 0.14 | 0.07 | 0.06 | 0.02 | 0.05 | 0.06 | 0.04 |
| health_survey | 0.04 | 0.04 | 0.02 | 0.02 | 0.01 | 0.01 | 0.01 | 0.05 |
| storm_tracks | 0.04 | 0.04 | 0.04 | 0.01 | 0.01 | 0.00 | 0.00 | 0.01 |
| stock_returns | 0.10 | 0.10 | 0.04 | 0.04 | 0.01 | 0.01 | 0.02 | 0.02 |
| electricity | 0.02 | 0.02 | 0.01 | 0.01 | 0.00 | 0.01 | 0.00 | 0.01 |
| clinical_trial | 0.86 | 0.89 | 0.92 | 0.29 | 0.26 | 0.04 | 0.04 | 0.09 |
| health_records | 0.31 | 0.31 | 0.28 | 0.12 | 0.10 | 0.02 | 0.02 | 0.07 |
| bike_trips | 0.13 | 0.13 | 0.11 | 0.05 | 0.04 | 0.02 | 0.01 | 0.02 |
| commutes | 0.19 | 0.20 | 0.20 | 0.07 | 0.06 | 0.01 | 0.01 | 0.07 |
| covid | 0.13 | 0.13 | 0.12 | 0.04 | 0.04 | 0.01 | 0.01 | 0.04 |
| email_network | 0.03 | 0.03 | 0.03 | 0.01 | 0.01 | 0.00 | 0.00 | 0.01 |
| growth_panel | 0.02 | 0.02 | 0.01 | 0.01 | 0.00 | 0.00 | 0.00 | 0.00 |
| baseball | 0.10 | 0.10 | 0.07 | 0.04 | 0.02 | 0.02 | 0.01 | 0.08 |
| digits | 0.12 | 0.12 | 0.07 | 0.05 | 0.02 | 0.03 | 0.03 | 0.05 |
| census_income | 0.07 | 0.07 | 0.04 | 0.03 | 0.01 | 0.01 | 0.01 | 0.02 |
| github_events | 0.31 | 0.32 | 0.27 | 0.13 | 0.11 | 0.05 | 0.05 | 0.05 |
| hospital_events | 0.35 | 0.36 | 0.36 | 0.11 | 0.09 | 0.03 | 0.03 | 0.04 |
| exchange_rates | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| transit_ridership | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |
| livestock | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 | 0.00 |

### Peak memory while saving

``` r

by_workspace("save_memory", scales::label_bytes())
```

| Workspace | save() | saveRDS() | saveRDS(compress = FALSE) | qs_save() | qs_save(nthreads = 4) | rws_save(compress = “fast”) | rws_save(compress = “balanced”) | rws_save(compress = “compact”) |
|:---|---:|---:|---:|---:|---:|---:|---:|---:|
| flights | 9 MB | 9 MB | 9 MB | 13 MB | 113 MB | 17 MB | 44 MB | 82 MB |
| flight_models | 1 MB | 1 MB | 672 kB | 6 MB | 148 MB | 5 MB | 53 MB | 110 MB |
| flight_tables | 279 kB | 262 kB | 0 B | 4 MB | 51 MB | 3 MB | 15 MB | 57 MB |
| diamonds | 115 kB | 98 kB | 0 B | 4 MB | 76 MB | 2 MB | 13 MB | 18 MB |
| air_temperature | 524 kB | 492 kB | 49 kB | 4 MB | 100 MB | 1 MB | 2 MB | 2 MB |
| shakespeare | 508 kB | 492 kB | 33 kB | 2 MB | 13 MB | 24 MB | 24 MB | 49 MB |
| portfolio | 229 kB | 180 kB | 0 B | 4 MB | 55 MB | 590 kB | 639 kB | 1 MB |
| rna_seq | 4 MB | 4 MB | 4 MB | 6 MB | 29 MB | 55 MB | 60 MB | 67 MB |
| microarray | 147 kB | 164 kB | 0 B | 1 MB | 33 MB | 16 kB | 311 kB | 23 MB |
| single_cell | 0 B | 0 B | 0 B | 786 kB | 143 MB | 0 B | 1 MB | 26 MB |
| health_survey | 246 kB | 197 kB | 0 B | 4 MB | 54 MB | 524 kB | 4 MB | 13 MB |
| storm_tracks | 573 kB | 541 kB | 98 kB | 2 MB | 6 MB | 410 kB | 2 MB | 10 MB |
| stock_returns | 492 kB | 459 kB | 16 kB | 5 MB | 106 MB | 2 MB | 9 MB | 9 MB |
| electricity | 82 kB | 66 kB | 0 B | 4 MB | 25 MB | 2 MB | 15 MB | 30 MB |
| clinical_trial | 344 kB | 344 kB | 0 B | 3 MB | 16 MB | 8 MB | 12 MB | 51 MB |
| health_records | 229 kB | 197 kB | 0 B | 3 MB | 15 MB | 5 MB | 15 MB | 47 MB |
| bike_trips | 508 kB | 475 kB | 49 kB | 3 MB | 12 MB | 14 MB | 16 MB | 38 MB |
| commutes | 180 kB | 197 kB | 0 B | 2 MB | 23 MB | 3 MB | 17 MB | 58 MB |
| covid | 164 kB | 180 kB | 0 B | 4 MB | 23 MB | 2 MB | 14 MB | 66 MB |
| email_network | 213 kB | 180 kB | 0 B | 4 MB | 21 MB | 4 MB | 13 MB | 44 MB |
| growth_panel | 82 kB | 82 kB | 0 B | 4 MB | 18 MB | 754 kB | 1 MB | 9 MB |
| baseball | 213 kB | 197 kB | 0 B | 4 MB | 28 MB | 8 MB | 31 MB | 60 MB |
| digits | 213 kB | 197 kB | 0 B | 4 MB | 157 MB | 3 MB | 3 MB | 4 MB |
| census_income | 82 kB | 82 kB | 0 B | 4 MB | 54 MB | 1 MB | 24 MB | 25 MB |
| github_events | 590 kB | 557 kB | 98 kB | 3 MB | 10 MB | 13 MB | 14 MB | 37 MB |
| hospital_events | 213 kB | 213 kB | 0 B | 3 MB | 25 MB | 8 MB | 12 MB | 44 MB |
| exchange_rates | 475 kB | 475 kB | 33 kB | 3 MB | 5 MB | 2 MB | 4 MB | 5 MB |
| transit_ridership | 246 kB | 197 kB | 0 B | 3 MB | 10 MB | 721 kB | 1 MB | 7 MB |
| livestock | 66 kB | 49 kB | 0 B | 3 MB | 5 MB | 1 MB | 3 MB | 10 MB |

### Peak memory while loading

``` r

by_workspace("load_memory", scales::label_bytes())
```

| Workspace | save() | saveRDS() | saveRDS(compress = FALSE) | qs_save() | qs_save(nthreads = 4) | rws_save(compress = “fast”) | rws_save(compress = “balanced”) | rws_save(compress = “compact”) |
|:---|---:|---:|---:|---:|---:|---:|---:|---:|
| flights | 371 MB | 371 MB | 371 MB | 374 MB | 740 MB | 194 MB | 196 MB | 213 MB |
| flight_models | 311 MB | 314 MB | 311 MB | 315 MB | 607 MB | 250 MB | 254 MB | 268 MB |
| flight_tables | 118 MB | 118 MB | 118 MB | 121 MB | 231 MB | 120 MB | 123 MB | 136 MB |
| diamonds | 37 MB | 37 MB | 37 MB | 41 MB | 68 MB | 39 MB | 46 MB | 46 MB |
| air_temperature | 67 MB | 67 MB | 67 MB | 70 MB | 108 MB | 68 MB | 68 MB | 68 MB |
| shakespeare | 53 MB | 54 MB | 54 MB | 56 MB | 92 MB | 61 MB | 59 MB | 65 MB |
| portfolio | 33 MB | 33 MB | 33 MB | 36 MB | 42 MB | 33 MB | 33 MB | 33 MB |
| rna_seq | 113 MB | 97 MB | 107 MB | 100 MB | 203 MB | 89 MB | 93 MB | 95 MB |
| microarray | 51 MB | 51 MB | 51 MB | 51 MB | 78 MB | 47 MB | 43 MB | 43 MB |
| single_cell | 125 MB | 123 MB | 123 MB | 124 MB | 224 MB | 114 MB | 120 MB | 115 MB |
| health_survey | 37 MB | 37 MB | 37 MB | 39 MB | 52 MB | 34 MB | 36 MB | 38 MB |
| storm_tracks | 8 MB | 8 MB | 8 MB | 9 MB | 20 MB | 3 MB | 3 MB | 3 MB |
| stock_returns | 82 MB | 82 MB | 82 MB | 85 MB | 154 MB | 83 MB | 83 MB | 83 MB |
| electricity | 14 MB | 14 MB | 14 MB | 17 MB | 25 MB | 15 MB | 16 MB | 17 MB |
| clinical_trial | 138 MB | 138 MB | 138 MB | 140 MB | 339 MB | 139 MB | 141 MB | 150 MB |
| health_records | 35 MB | 35 MB | 35 MB | 37 MB | 123 MB | 37 MB | 39 MB | 51 MB |
| bike_trips | 28 MB | 28 MB | 28 MB | 31 MB | 58 MB | 31 MB | 32 MB | 36 MB |
| commutes | 30 MB | 30 MB | 30 MB | 33 MB | 85 MB | 32 MB | 40 MB | 65 MB |
| covid | 33 MB | 33 MB | 32 MB | 36 MB | 77 MB | 34 MB | 36 MB | 61 MB |
| email_network | 12 MB | 12 MB | 12 MB | 15 MB | 32 MB | 12 MB | 12 MB | 15 MB |
| growth_panel | 9 MB | 9 MB | 9 MB | 12 MB | 17 MB | 11 MB | 11 MB | 12 MB |
| baseball | 34 MB | 34 MB | 34 MB | 37 MB | 67 MB | 37 MB | 38 MB | 43 MB |
| digits | 161 MB | 161 MB | 161 MB | 164 MB | 319 MB | 162 MB | 162 MB | 162 MB |
| census_income | 34 MB | 47 MB | 34 MB | 38 MB | 65 MB | 21 MB | 22 MB | 22 MB |
| github_events | 83 MB | 83 MB | 83 MB | 84 MB | 135 MB | 66 MB | 66 MB | 70 MB |
| hospital_events | 136 MB | 137 MB | 136 MB | 139 MB | 286 MB | 139 MB | 141 MB | 143 MB |
| exchange_rates | 868 kB | 885 kB | 868 kB | 3 MB | 3 MB | 2 MB | 2 MB | 2 MB |
| transit_ridership | 3 MB | 4 MB | 3 MB | 5 MB | 9 MB | 3 MB | 3 MB | 3 MB |
| livestock | 410 kB | 410 kB | 410 kB | 3 MB | 5 MB | 1 MB | 1 MB | 2 MB |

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
Disabling row maps removes replayed predictions. Disabling prediction
also removes group lookup in compact mode. Disabling derived columns
removes missing terms, logarithms, scattered changes and context
differences, disabling contexts removes steps, differences and column
order, disabling records removes adjacent columns, and disabling float32
removes its strides and decimals. Savings for overlapping trials cannot
be added. Fast mode honors `RWS_STRING_DELTAS`, `RWS_DEDUP_PAYLOADS` and
`RWS_TRANSPOSE`. The report marks opt-in encodings as off. The outlier
plan and subdivision have no switch. The [encodings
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
| Integer differences | RWS_DELTA | off | 5 of 29, 31 kB (0.02%) | 13 of 29, 3 kB (0.00%) |
| Byte alignment | RWS_ALIGN | off | 9 of 29, 258 kB (0.16%) | 9 of 29, 24 kB (0.02%) |
| Prediction | RWS_PREDICT | off | 16 of 29, 8 MB (4.68%) | 24 of 29, 7 MB (5.54%) |
| Decimal prediction | RWS_DECIMAL_PREDICTION | off | 8 of 29, 3 MB (1.69%) | 3 of 29, 3 MB (1.95%) |
| Ordered doubles | RWS_ORDERED | off | off | 16 of 29, 566 kB (0.45%) |
| Float32 values | RWS_FLOAT32 | off | 2 of 29, 5 MB (2.98%) | 2 of 29, 5 MB (3.60%) |
| Float32 strides | RWS_FLOAT32_STRIDES | off | 1 of 29, 1 MB (0.69%) | 1 of 29, 1 MB (0.89%) |
| Float32 decimals | RWS_FLOAT32_LATTICE | off | 1 of 29, 2 MB (1.44%) | 1 of 29, 2 MB (1.84%) |
| Grid of products and ratios | RWS_GRID | off | 5 of 29, 155 kB (0.10%) | 6 of 29, 33 kB (0.03%) |
| Per-element scales | RWS_SCALES | off | off | 3 of 29, 3 kB (0.00%) |
| Palette | RWS_PALETTE | off | off | 3 of 29, 92 kB (0.07%) |
| Patches | RWS_PATCHES | off | off | 7 of 29, 44 kB (0.03%) |
| Dominant values | RWS_DOMINANT | off | off | 18 of 29, 833 kB (0.66%) |
| Numeric runs | RWS_RLE | off | off | 15 of 29, 32 kB (0.03%) |
| Linear prediction | RWS_LINEAR | off | off | 15 of 29, 1 MB (0.84%) |
| Mixed radix | RWS_RADIX | off | off | 4 of 29, 180 kB (0.14%) |
| Derived columns | RWS_DERIVED | off | 20 of 29, 41 MB (20.24%) | 20 of 29, 39 MB (23.42%) |
| Missing terms | RWS_MISSING_TERMS | off | 5 of 29, 166 kB (0.10%) | 5 of 29, 100 kB (0.08%) |
| Scattered changes | RWS_CHANGES | off | 9 of 29, 123 kB (0.08%) | 5 of 29, 2 kB (0.00%) |
| Logarithms | RWS_LOG | off | 5 of 29, 7 MB (4.04%) | 5 of 29, 7 MB (5.06%) |
| Group lookup | RWS_GROUP_LOOKUP | off | off | 1 of 29, -1 kB (-0.00%) |
| Missing masks | RWS_MISSING_MASKS | off | off | 3 of 29, 121 kB (0.10%) |
| Row maps | RWS_ROW_MAPS | off | 12 of 29, 25 MB (13.19%) | 12 of 29, 12 MB (8.96%) |
| Character row maps | RWS_STRING_ROW_MAPS | off | 8 of 29, 5 MB (2.80%) | 7 of 29, 2 MB (1.43%) |
| Column contexts | RWS_CONTEXTS | off | off | 22 of 29, 8 MB (6.09%) |
| Column steps and differences | RWS_CONTEXT_STEPS | off | off | 11 of 29, 626 kB (0.49%) |
| Column order | RWS_COLUMN_ORDER | off | off | 4 of 29, 314 kB (0.25%) |
| Large dictionaries | RWS_LARGE_DICTIONARIES | off | off | 5 of 29, 61 kB (0.05%) |
| String deltas | RWS_STRING_DELTAS | 12 of 29, 3 MB (0.74%) | 11 of 29, 2 MB (1.04%) | 11 of 29, 2 MB (1.32%) |
| Timestamp strings | RWS_TIMESTAMPS | off | 1 of 29, 503 kB (0.31%) | 1 of 29, 475 kB (0.38%) |
| Date strings | RWS_DATES | off | off | 1 of 29, 61 kB (0.05%) |
| Digit strings | RWS_DIGITS | off | 6 of 29, 841 kB (0.52%) | 7 of 29, 603 kB (0.48%) |
| String planes | RWS_STRING_PLANES | off | 6 of 29, 114 kB (0.07%) | 5 of 29, 95 kB (0.08%) |
| Hexadecimal keys | RWS_HEX | off | 1 of 29, 122 kB (0.08%) | 1 of 29, 205 kB (0.16%) |
| Zstandard level 6 for text | RWS_TEXT_ZSTD | off | off | 20 of 29, 136 kB (0.11%) |
| Text prefix | RWS_TEXT_PREFIX | off | off | 12 of 29, 1 MB (1.06%) |
| Records | RWS_RECORDS | off | 1 of 29, 52 kB (0.03%) | 2 of 29, 387 kB (0.31%) |
| Adjacent columns | RWS_ADJACENT | off | off | 1 of 29, 336 kB (0.27%) |
| Equal payloads | RWS_DEDUP_PAYLOADS | 16 of 29, 9 MB (2.35%) | 18 of 29, 7 MB (4.01%) | 18 of 29, 7 MB (4.95%) |
| Transposed matrices | RWS_TRANSPOSE | 1 of 29, 7 MB (1.82%) | 1 of 29, 7 MB (3.90%) | 1 of 29, 6 MB (4.85%) |
| Matrix row dictionaries | RWS_MATRIX_ROWS | off | 18 of 29, 5 MB (3.15%) | 15 of 29, 14 MB (10.13%) |
| Shared numeric dictionaries | RWS_SHARED_DICTIONARIES | off | 5 of 29, 707 kB (0.43%) | 3 of 29, 644 kB (0.51%) |
| Matrix selections | RWS_MATRIX_SELECTIONS | 3 of 29, 18 MB (4.76%) | 4 of 29, 18 MB (9.87%) | 4 of 29, 16 MB (11.49%) |
| Replayed QR matrices | RWS_QR | off | 7 of 29, 32 MB (16.42%) | 7 of 29, 31 MB (19.70%) |
| Model matrix lookups | RWS_QR_LOOKUPS | off | 6 of 29, 643 kB (0.40%) | 6 of 29, 584 kB (0.46%) |
| Replayed fit vectors | RWS_FIT | off | 5 of 29, 8 MB (4.77%) | 5 of 29, 8 MB (5.88%) |
| Computed vectors of glm fits | RWS_GLM | off | 4 of 29, 4 MB (2.24%) | 4 of 29, 4 MB (2.75%) |
| Matrix products | RWS_PRODUCTS | off | off | 1 of 29, 3 MB (2.18%) |
| Replayed predictions | RWS_PREDICTIONS | off | off | 1 of 29, 156 kB (0.12%) |
| Lists of row numbers | RWS_PARTITIONS | off | 2 of 29, 72 kB (0.04%) | 1 of 29, 72 kB (0.06%) |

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
| String deltas | 0.1 |  | 0.1 |  |  |  |  | 6.9 |  | 0.1 |  |  |  |  | 0.0 | 0.2 | 10.7 |  | 0.1 | 19.7 | 0.6 | 2.1 |  |  |  | 5.8 |  |  |  |
| Transposed matrices |  |  |  |  |  |  |  |  | 34.6 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| balanced | flights | flight_models | flight_tables | diamonds | air_temperature | shakespeare | portfolio | rna_seq | microarray | single_cell | health_survey | storm_tracks | stock_returns | electricity | clinical_trial | health_records | bike_trips | commutes | covid | email_network | growth_panel | baseball | digits | census_income | github_events | hospital_events | exchange_rates | transit_ridership | livestock |
| Derived columns | 48.2 | 36.6 | 11.2 | 3.2 | 89.1 |  |  | 7.7 |  | 0.1 | 4.3 |  | 54.9 | 33.5 | 21.7 |  | 19.0 | 1.6 |  | 1.3 | 5.2 | 14.4 |  | 10.2 |  | 0.3 | 33.8 | 2.6 |  |
| Replayed QR matrices | 75.8 | 47.3 |  | 1.0 |  |  |  |  |  |  | 4.6 |  |  | 63.2 |  |  |  |  |  |  |  | 44.4 |  | 84.0 |  |  |  |  |  |
| Row maps | 71.3 | 56.8 | 44.1 |  |  |  |  |  |  |  | 2.0 | 0.6 |  | 44.9 | 2.2 |  | 39.2 |  |  |  | 24.1 | 15.1 |  | 10.8 |  | 2.0 |  |  |  |
| Replayed fit vectors | 58.8 | 15.3 |  | 6.8 |  |  |  |  |  |  |  |  |  | 49.2 |  |  |  |  |  |  |  | 6.7 |  |  |  |  |  |  |  |
| Matrix selections | 0.0 |  |  |  |  |  |  |  | 34.9 |  |  |  | 54.9 |  |  |  |  |  |  |  |  |  | 31.0 |  |  |  |  |  |  |
| Prediction | 25.3 | 17.6 | 21.6 |  |  | 0.6 |  | 5.3 |  | 8.8 | 0.7 |  | 1.0 |  | 2.6 | 8.4 |  |  | 6.8 | 3.6 |  | 0.3 |  | 0.6 |  | 10.9 | 4.9 |  |  |
| Logarithms |  |  |  | 1.5 |  |  |  |  |  |  |  |  | 54.9 |  |  |  |  |  |  |  | 2.5 | 1.0 |  |  |  |  | 33.8 |  |  |
| Matrix row dictionaries | 0.7 | 27.2 |  | 10.3 |  |  |  | 1.3 |  | 0.0 | 6.6 |  | 7.0 | 2.8 | 1.0 | 0.0 |  | 19.0 | 2.1 | 2.0 |  | 7.2 |  | 3.2 | 0.2 |  | 0.3 | 1.4 |  |
| Character row maps | 32.4 | 20.5 | 17.5 |  |  |  |  |  |  |  |  | 0.6 |  |  | 1.7 |  | 9.0 |  |  |  |  | 0.5 |  |  |  | 1.4 |  |  |  |
| Float32 values |  |  |  |  | 63.5 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 10.7 |  |  |  |  |  |  |  |  |
| Computed vectors of glm fits |  | 30.2 |  |  |  |  |  | 0.0 |  |  | 2.5 |  |  |  |  |  |  |  |  |  |  |  |  | 25.8 |  |  |  |  |  |
| Decimal prediction |  |  | 0.1 | 0.6 |  |  |  |  |  |  |  |  | 33.3 | 4.4 | 0.1 |  |  |  | 0.2 |  |  |  |  |  |  |  | 10.7 | 1.4 |  |
| Float32 decimals |  |  |  |  | 46.4 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Lists of row numbers |  |  |  |  |  |  |  |  |  |  |  |  |  | 0.0 |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 44.6 |
| Equal payloads |  | 0.0 | 0.0 | 0.0 |  |  |  | 0.0 | 34.6 | 0.0 | 4.8 | 0.0 | 0.0 | 0.0 | 1.8 | 0.0 |  |  |  |  | 0.0 | 0.0 |  | 0.0 |  | -4.6 | 0.0 | 0.0 |  |
| Digit strings | 1.7 |  |  |  |  |  |  | 2.0 |  |  |  |  |  |  |  | 0.1 |  | 20.5 |  | 1.7 |  |  |  |  |  | 8.7 |  |  |  |
| Transposed matrices |  |  |  |  |  |  |  |  | 34.6 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Float32 strides |  |  |  |  | 29.3 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Timestamp strings |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 27.7 |  |  |  |  |  |  |  |  |  |  |  |  |
| Model matrix lookups | 6.5 | 2.8 |  | 1.0 |  |  |  |  |  |  |  |  |  | 0.8 |  |  |  |  |  |  |  | 0.5 |  | 3.7 |  |  |  |  |  |
| Byte alignment |  |  | 2.9 |  |  |  |  | 0.0 |  |  | 0.7 | 0.3 |  |  | 2.3 |  |  |  |  | 0.1 |  |  |  | 0.1 |  | 8.5 |  | 0.0 |  |
| String deltas | 0.0 |  | 0.2 |  |  |  |  | 7.7 |  | 0.1 |  |  |  |  | 0.0 | 0.2 |  |  | 0.1 | 0.0 | 0.9 | 4.8 |  |  |  | -0.1 |  |  |  |
| Shared numeric dictionaries |  |  |  | 4.8 |  |  |  |  |  |  | 4.9 |  |  |  | 0.2 |  |  |  |  |  |  | 2.5 |  |  |  |  |  | 0.6 |  |
| Records |  |  |  |  |  |  |  |  |  |  |  | 7.8 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Grid of products and ratios |  |  |  |  |  |  |  |  |  |  | 0.5 |  |  |  |  |  | 3.0 |  | 2.0 |  | 1.2 |  |  |  |  | 0.1 |  |  |  |
| String planes |  |  |  |  |  |  |  |  |  | 0.0 |  |  |  |  |  | 0.0 | 5.7 |  |  |  | 0.4 | 0.6 |  |  | 0.0 |  |  |  |  |
| Missing terms |  |  | 1.2 |  |  |  |  |  |  |  | 0.4 |  |  |  | 4.4 |  |  |  |  |  | 0.0 |  |  |  |  | 0.2 |  |  |  |
| Hexadecimal keys |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 3.8 |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Scattered changes |  |  |  | 0.2 |  |  |  | 0.0 |  |  | 2.4 |  |  |  | 0.0 |  |  |  |  |  | 0.0 | 0.4 |  | 0.0 |  | 0.1 |  | 0.2 |  |
| Integer differences |  |  |  |  |  |  |  |  |  | 0.0 | 0.1 |  |  | 0.0 |  |  |  |  |  | 1.8 |  |  |  |  | 0.0 |  |  |  |  |
| compact | flights | flight_models | flight_tables | diamonds | air_temperature | shakespeare | portfolio | rna_seq | microarray | single_cell | health_survey | storm_tracks | stock_returns | electricity | clinical_trial | health_records | bike_trips | commutes | covid | email_network | growth_panel | baseball | digits | census_income | github_events | hospital_events | exchange_rates | transit_ridership | livestock |
| Derived columns | 64.1 | 42.0 | 11.5 | 2.2 | 89.1 |  |  | 7.6 |  | 0.2 | 0.7 |  | 55.2 | 37.1 | 14.6 | 3.3 | 20.1 |  |  | 0.0 | 5.3 | 16.1 |  | 9.1 |  | 0.2 | 37.6 | 1.1 |  |
| Column contexts | 48.3 | 27.1 | 40.0 | 0.7 |  | 0.1 |  |  |  | 0.2 | 12.1 | 1.4 |  | 13.7 | 57.2 | 26.9 | 19.3 | 20.5 | 7.4 | 0.6 | 0.2 | 13.6 |  | 1.1 | 0.2 | 52.9 |  | 10.0 | 11.6 |
| Replayed QR matrices | 87.2 | 56.7 |  | 1.3 |  |  |  |  |  |  | 5.6 |  |  | 68.7 |  |  |  |  |  |  |  | 51.3 |  | 85.9 |  |  |  |  |  |
| Row maps | 76.6 | 50.3 | 2.3 |  |  |  |  |  |  |  | 1.7 | 0.4 |  | 49.0 | 4.9 |  | 33.8 |  |  |  | 23.7 | 16.5 |  | 9.7 |  | -4.0 |  |  |  |
| Replayed fit vectors | 76.3 | 19.9 |  | 8.4 |  |  |  |  |  |  |  |  |  | 56.2 |  |  |  |  |  |  |  | 8.6 |  |  |  |  |  |  |  |
| Matrix selections | 0.0 |  |  |  |  |  |  |  | 34.8 |  |  |  | 54.8 |  |  |  |  |  |  |  |  |  | 52.1 |  |  |  |  |  |  |
| Matrix row dictionaries |  | 35.1 |  | 16.5 |  |  |  | 0.7 |  | 41.5 | 10.4 |  | 7.8 |  | 0.1 |  |  | 10.3 | -0.8 |  | 0.0 | 3.7 | 0.1 | 3.6 | 0.3 |  | 0.4 |  |  |
| Prediction | 1.5 | 3.2 | 2.3 | 8.9 |  | 0.8 |  | 5.9 |  | 14.3 | 0.3 | 0.0 | 1.3 | 0.1 | -0.3 | 1.3 | 0.3 | 1.5 | -0.8 | -2.4 | 0.0 | 0.0 | 48.8 | 4.7 |  | 1.3 | 15.5 |  | 13.9 |
| Logarithms |  |  |  | 0.8 |  |  |  |  |  |  |  |  | 55.2 |  |  |  |  |  |  |  | 2.6 | 0.6 |  |  |  |  | 37.6 |  |  |
| Float32 values |  |  |  |  | 62.3 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 9.1 |  |  |  |  |  |  |  |  |
| Computed vectors of glm fits |  | 38.0 |  |  |  |  |  | 0.0 |  |  | 2.7 |  |  |  |  |  |  |  |  |  |  |  |  | 29.0 |  |  |  |  |  |
| Character row maps | 36.0 | 14.0 | 0.8 |  |  |  |  |  |  |  |  | 0.4 |  |  | 3.8 |  | 6.9 |  |  |  |  | 0.7 |  |  |  |  |  |  |  |
| Lists of row numbers |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 54.2 |
| Matrix products |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 47.3 |  |  |  |  |  |  |
| Float32 decimals |  |  |  |  | 46.4 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Decimal prediction |  |  |  | 0.0 |  |  |  |  |  |  |  |  | 32.2 |  |  |  |  |  |  |  |  |  |  |  |  |  | 9.3 |  |  |
| Equal payloads |  | 0.0 | 0.0 | 0.0 |  |  |  | 0.0 | 34.2 | 0.0 | 5.1 | 0.0 | 0.0 | 0.0 | 1.1 | 0.0 |  |  |  |  | 0.0 | 0.0 |  | 0.0 |  | -2.9 | 0.0 | 0.0 |  |
| Digit strings | 3.5 |  |  |  |  |  |  | 2.0 |  |  |  |  |  |  |  | 0.2 |  | 13.9 |  | 1.9 |  |  |  |  | 0.2 | 14.1 |  |  |  |
| Column steps and differences | 7.2 | 2.7 | 3.0 | 0.1 |  |  |  |  |  |  | 0.0 | 0.2 |  |  |  | 12.0 |  | 1.0 |  |  |  |  |  |  | 0.2 | 7.9 |  |  | 0.1 |
| Transposed matrices |  |  |  |  |  |  |  |  | 34.2 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Timestamp strings |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 33.4 |  |  |  |  |  |  |  |  |  |  |  |  |
| Linear prediction | 1.8 | 0.7 | -0.4 | 10.2 |  |  |  | 0.6 |  | 0.0 | 0.0 |  |  |  | 0.7 |  | 6.1 |  | 0.0 | 0.0 |  | 0.1 |  | 4.9 |  | 0.8 |  | 5.6 |  |
| Float32 strides |  |  |  |  | 29.3 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Text prefix | 1.6 | 0.3 |  |  |  | 8.9 |  | 0.5 | 0.0 |  |  |  |  |  | 0.1 |  |  | 0.0 | 0.0 | 1.0 |  | 0.2 |  |  | 15.2 | 0.0 |  |  |  |
| Column order | 6.0 | 2.2 | 3.0 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 16.3 |  |  |  |
| Model matrix lookups | 12.6 | 3.6 |  | 1.3 |  |  |  |  |  |  |  |  |  | 0.6 |  |  |  |  |  |  |  | 0.5 |  | 4.2 |  |  |  |  |  |
| Ordered doubles |  | 2.3 |  |  |  |  |  | 0.1 | 0.1 | 0.1 | 5.9 | 0.2 | 0.9 | 0.0 | 0.1 |  |  | 0.5 | 4.2 |  | 2.0 | 0.8 | 0.2 | 1.1 |  |  | 4.2 |  |  |
| Records |  |  |  |  |  |  |  |  |  |  |  | 8.1 |  |  |  |  |  |  | 10.6 |  |  |  |  |  |  |  |  |  |  |
| Shared numeric dictionaries |  |  |  | 5.6 |  |  |  |  |  |  | 7.1 |  |  |  |  |  |  |  |  |  |  | 3.0 |  |  |  |  |  |  |  |
| String deltas | 0.0 |  | 0.3 |  |  |  |  | 7.9 |  | 0.2 |  |  |  |  | -0.1 | 0.3 |  |  | 0.2 | 0.1 | 0.9 | 5.9 |  |  |  | -0.3 |  |  |  |
| Adjacent columns |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 10.6 |  |  |  |  |  |  |  |  |  |  |
| Hexadecimal keys |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 9.6 |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Patches |  |  |  |  |  |  |  |  |  |  | 0.0 |  |  | 8.4 |  | 0.0 | 1.1 |  |  |  |  | 0.0 | 0.0 |  |  |  |  | -0.5 |  |
| Replayed predictions | 8.5 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Missing terms |  |  | 2.2 |  |  |  |  |  |  |  | 0.4 |  |  |  | 5.7 |  |  |  |  |  | 0.0 |  |  |  |  | 0.1 |  |  |  |
| String planes |  |  |  |  |  |  |  |  |  | 0.0 |  |  |  |  |  | 0.1 | 6.9 |  |  |  | 0.5 | 0.5 |  |  |  |  |  |  |  |
| Dominant values |  | 0.0 | 0.0 | 0.4 |  |  |  | 0.0 |  | 5.0 | 0.0 |  |  | 0.0 | -0.3 | 0.0 | 0.0 | -2.0 |  | 0.0 | 0.1 | 0.0 | 3.9 | -0.1 |  | 0.7 |  | 0.0 |  |
| Mixed radix | 4.0 | 1.5 | 1.9 |  |  |  |  |  |  |  |  |  |  |  | 0.0 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Missing masks |  |  |  |  |  |  |  |  |  |  | 2.7 |  |  |  |  |  |  |  |  |  | 2.5 | 0.3 |  |  |  |  |  |  |  |
| Zstandard level 6 for text | 0.1 | 0.2 | 0.1 | 0.0 |  | 0.5 |  | 0.1 | 0.0 | 0.1 | 0.0 |  |  | 0.0 | 0.3 | 1.9 | 0.0 | 0.0 | 0.1 | 0.0 |  | 0.5 |  | 0.0 | 0.0 | 0.2 |  |  |  |
| Per-element scales |  |  |  |  |  |  |  |  |  |  | 0.0 |  |  |  | 0.1 |  |  |  |  |  |  |  |  |  |  |  |  |  | 3.6 |
| Grid of products and ratios |  |  |  |  |  |  |  |  |  |  | 0.1 |  |  | 1.0 |  |  | 0.3 |  | 0.2 |  | 1.0 |  |  |  |  | 0.4 |  |  |  |
| Palette |  |  |  |  |  |  |  | 0.0 |  | 0.6 |  |  |  | 1.8 |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |
| Large dictionaries |  |  |  |  |  | -0.1 |  |  |  | 0.0 |  |  |  |  |  | 0.0 |  |  |  |  |  | 2.1 |  |  | 0.4 |  |  |  |  |
| Date strings |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | 2.4 |  |  |  |  |  |  |  |
| Byte alignment |  | 0.1 | -0.3 |  |  |  |  | 0.0 |  |  | 0.6 |  |  |  | 0.3 |  |  |  |  | 0.4 | 0.0 |  |  | 0.1 |  | 0.8 |  |  |  |
| Numeric runs | 0.0 | 0.0 | 0.3 |  |  |  |  |  | 0.0 | 0.0 |  | 0.0 |  |  | 1.1 | 0.1 |  | 0.0 | 0.2 | 0.6 | 0.0 | 0.2 |  |  |  | -0.7 |  |  | 0.2 |
| Integer differences | 0.0 | 0.0 |  |  |  |  |  | 0.0 |  | 0.0 | 0.0 |  |  | 0.0 |  | 0.0 |  |  |  | 0.2 |  |  |  | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 |  |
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

Of the 50 switches enabled by default in compact mode on this build, 15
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
| Lists of row numbers | RWS_PARTITIONS | 1 | 72 kB | 0.06% |
| Per-element scales | RWS_SCALES | 3 | 3 kB | 0.00% |
| Palette | RWS_PALETTE | 3 | 92 kB | 0.07% |
| Missing masks | RWS_MISSING_MASKS | 3 | 121 kB | 0.10% |
| Scattered changes | RWS_CHANGES | 5 | 2 kB | 0.00% |
| Large dictionaries | RWS_LARGE_DICTIONARIES | 5 | 61 kB | 0.05% |
| String planes | RWS_STRING_PLANES | 5 | 95 kB | 0.08% |
| Missing terms | RWS_MISSING_TERMS | 5 | 100 kB | 0.08% |
| Grid of products and ratios | RWS_GRID | 6 | 33 kB | 0.03% |
| Patches | RWS_PATCHES | 7 | 44 kB | 0.03% |
| Byte alignment | RWS_ALIGN | 9 | 24 kB | 0.02% |
| Integer differences | RWS_DELTA | 13 | 3 kB | 0.00% |
| Numeric runs | RWS_RLE | 15 | 32 kB | 0.03% |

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
| RWS_ADJACENT | covid (10.6%) | 1 | — | 28 | -0.0% |
| RWS_ALIGN | hospital_events (0.788%) | 0 | flight_tables (0.265%) | 20 | +0.0% |
| RWS_CHANGES | hospital_events (0.0774%) | 0 | transit_ridership (0.0484%) | 24 | +0.4% |
| RWS_COLUMN_ORDER | hospital_events (16.3%) | 4 | — | 25 | -0.0% |
| RWS_CONTEXT_STEPS | health_records (12%) | 6 | — | 18 | +0.8% |
| RWS_CONTEXTS | clinical_trial (57.2%) | 16 | — | 7 | +0.5% |
| RWS_DATES | baseball (2.41%) | 1 | — | 28 | +0.0% |
| RWS_DECIMAL_PREDICTION | stock_returns (32.2%) | 2 | diamonds (0.0332%) | 26 | +0.2% |
| RWS_DEDUP_PAYLOADS | microarray (34.2%) | 3 | hospital_events (2.91%) | 11 | +0.5% |
| RWS_DELTA | email_network (0.187%) | 0 | — | 16 | +0.1% |
| RWS_DERIVED | air_temperature (89.1%) | 16 | — | 9 | +0.7% |
| RWS_DIGITS | hospital_events (14.1%) | 5 | — | 22 | +0.2% |
| RWS_DOMINANT | single_cell (5.04%) | 2 | commutes (1.97%) | 11 | +0.2% |
| RWS_FIT | flights (76.3%) | 5 | — | 24 | -0.0% |
| RWS_FLOAT32 | air_temperature (62.3%) | 2 | — | 27 | +0.1% |
| RWS_FLOAT32_LATTICE | air_temperature (46.4%) | 1 | — | 28 | +0.1% |
| RWS_FLOAT32_STRIDES | air_temperature (29.3%) | 1 | — | 28 | +0.1% |
| RWS_GLM | flight_models (38%) | 3 | — | 25 | -0.0% |
| RWS_GRID | growth_panel (0.991%) | 0 | — | 23 | -0.0% |
| RWS_GROUP_LOOKUP | — | 0 | health_records (0.064%) | 28 | +0.1% |
| RWS_HEX | health_records (9.58%) | 1 | — | 28 | +0.1% |
| RWS_LARGE_DICTIONARIES | baseball (2.12%) | 1 | shakespeare (0.0512%) | 24 | +0.1% |
| RWS_LINEAR | diamonds (10.2%) | 5 | flight_tables (0.449%) | 14 | +0.5% |
| RWS_LOG | stock_returns (55.2%) | 3 | — | 24 | +0.1% |
| RWS_MATRIX_ROWS | single_cell (41.5%) | 8 | covid (0.763%) | 14 | +0.7% |
| RWS_MATRIX_SELECTIONS | stock_returns (54.8%) | 3 | — | 25 | -0.1% |
| RWS_MISSING_MASKS | health_survey (2.68%) | 2 | — | 26 | +0.5% |
| RWS_MISSING_TERMS | clinical_trial (5.73%) | 2 | — | 24 | +0.1% |
| RWS_ORDERED | health_survey (5.93%) | 6 | — | 13 | +0.6% |
| RWS_PALETTE | electricity (1.81%) | 1 | — | 26 | +0.7% |
| RWS_PARTITIONS | livestock (54.2%) | 1 | — | 28 | +0.1% |
| RWS_PATCHES | electricity (8.42%) | 2 | transit_ridership (0.55%) | 22 | +0.4% |
| RWS_PREDICT | digits (48.8%) | 14 | email_network (2.36%) | 5 | +0.1% |
| RWS_PREDICTIONS | flights (8.49%) | 1 | — | 28 | +0.1% |
| RWS_PRODUCTS | digits (47.3%) | 1 | — | 28 | -0.1% |
| RWS_QR | flights (87.2%) | 7 | — | 22 | +0.1% |
| RWS_QR_LOOKUPS | flights (12.6%) | 4 | — | 23 | -0.1% |
| RWS_RADIX | flights (4%) | 3 | clinical_trial (0.00621%) | 25 | +0.2% |
| RWS_RECORDS | covid (10.6%) | 2 | — | 27 | +0.1% |
| RWS_RLE | clinical_trial (1.08%) | 1 | hospital_events (0.742%) | 14 | +0.2% |
| RWS_ROW_MAPS | flights (76.6%) | 10 | hospital_events (3.98%) | 17 | +0.1% |
| RWS_SCALES | livestock (3.56%) | 1 | — | 26 | +0.1% |
| RWS_SHARED_DICTIONARIES | health_survey (7.13%) | 3 | — | 26 | +0.1% |
| RWS_STRING_DELTAS | rna_seq (7.9%) | 2 | hospital_events (0.333%) | 18 | +0.0% |
| RWS_STRING_PLANES | bike_trips (6.91%) | 1 | — | 24 | +0.1% |
| RWS_STRING_ROW_MAPS | flights (36%) | 4 | — | 22 | +0.1% |
| RWS_TEXT_PREFIX | github_events (15.2%) | 4 | — | 17 | +0.3% |
| RWS_TEXT_ZSTD | health_records (1.87%) | 1 | — | 9 | +0.6% |
| RWS_TIMESTAMPS | bike_trips (33.4%) | 1 | — | 28 | -0.1% |
| RWS_TRANSPOSE | microarray (34.2%) | 1 | — | 28 | +0.0% |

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
| Defaults vs. defaults | 0% | — | — | 2.64% | -0.70% | control |
| Matrix selections | 4.76% | microarray 34.88% (6,639,422 B) | -6.09 | 3.26% | -2.71% | Fail save |
| Equal payloads | 2.35% | microarray 34.64% (6,567,758 B) | -3.07 | 2.79% | -1.03% | Fail save |
| Transposed matrices | 1.82% | microarray 34.64% (6,567,633 B) | -0.07 | 4.37% | -0.20% | Fail save |
| String deltas | 0.738% | email_network 19.66% (339,737 B) | -0.25 | 1.27% | 0.31% | Fail save |

### balanced

| Encoding | Saved | Example | ms/MiB | Save p95 | Load | Result |
|:---|:---|:---|:---|:---|:---|:---|
| Defaults vs. defaults | 0% | — | — | 1.93% | -1.55% | control |
| Prediction | 4.68% | flights 25.30% (1,306,997 B) | 14.62 | 2.51% | 1.80% | pass |
| Logarithms | 4.04% | stock_returns 54.90% (6,443,165 B) | 2.02 | 2.54% | 0.45% | pass |
| Equal payloads | 4.01% | microarray 34.64% (6,567,758 B) | -8.44 | 2.62% | -0.99% | pass |
| Transposed matrices | 3.9% | microarray 34.64% (6,567,633 B) | -0.69 | 1.08% | -0.19% | pass |
| Float32 values | 2.98% | air_temperature 63.46% (4,730,560 B) | 4.95 | 1.39% | -0.95% | pass |
| Computed vectors of glm fits | 2.24% | flight_models 30.17% (2,964,534 B) | -0.53 | 2.75% | 0.32% | pass |
| Decimal prediction | 1.69% | stock_returns 33.33% (2,646,106 B) | 3.47 | 2.91% | 1.09% | pass |
| Float32 decimals | 1.44% | air_temperature 46.41% (2,358,584 B) | 5.67 | 2.90% | -0.24% | pass |
| String deltas | 1.04% | rna_seq 7.73% (1,482,674 B) | -17.96 | 2.27% | -1.94% | pass |
| Digit strings | 0.517% | commutes 20.54% (340,174 B) | -2.81 | 1.70% | -1.06% | pass |
| Model matrix lookups | 0.396% | flights 6.48% (267,263 B) | -254 | 2.03% | -0.92% | pass |
| Timestamp strings | 0.31% | bike_trips 27.70% (503,341 B) | 5.04 | 2.23% | -0.25% | pass |
| Hexadecimal keys | 0.0751% | health_records 3.78% (121,630 B) | 20.36 | 1.91% | -0.09% | pass |
| Derived columns | 20.2% | air_temperature 89.14% (22,351,924 B) | 1.69 | 5.71% | -2.24% | Fail save |
| Replayed QR matrices | 16.4% | census_income 83.96% (9,860,690 B) | 10.55 | 3.04% | 1.66% | Fail save |
| Row maps | 13.2% | flights 71.31% (9,594,739 B) | -5.12 | 7.78% | -6.14% | Fail save |
| Matrix selections | 9.87% | stock_returns 54.90% (6,441,329 B) | -7.95 | 4.03% | -3.69% | Fail save |
| Replayed fit vectors | 4.77% | flights 58.77% (5,502,249 B) | -3.82 | 4.20% | -2.33% | Fail save |
| Matrix row dictionaries | 3.15% | flight_models 27.19% (2,562,026 B) | 45.11 | 51.91% | -1.83% | Fail cost, save |
| Character row maps | 2.8% | flights 32.36% (1,846,291 B) | -7.29 | 3.13% | -1.75% | Fail save |
| Float32 strides | 0.694% | air_temperature 29.35% (1,131,537 B) | 9.77 | 3.59% | -0.02% | Fail save |
| Shared numeric dictionaries | 0.435% | health_survey 4.88% (170,253 B) | 23.74 | 3.63% | -0.30% | Fail save |
| Byte alignment | 0.159% | hospital_events 8.50% (51,376 B) | 37.44 | 3.69% | -0.89% | Fail cost, save |
| Missing terms | 0.102% | clinical_trial 4.37% (103,941 B) | 69.87 | 2.19% | 0.13% | Fail cost |
| Grid of products and ratios | 0.0956% | bike_trips 3.01% (40,819 B) | 32.64 | 2.61% | -0.26% | Fail cost |
| Scattered changes | 0.0756% | health_survey 2.42% (82,298 B) | 109 | 1.70% | -0.65% | Fail cost |
| String planes | 0.0707% | bike_trips 5.73% (79,906 B) | 157 | 3.12% | -0.04% | Fail cost, save |
| Lists of row numbers | 0.0444% | livestock 44.59% (71,824 B) | 79.29 | 2.56% | -0.02% | Fail cost |
| Records | 0.032% | storm_tracks 7.85% (51,863 B) | 42.36 | 1.47% | -0.04% | Fail cost |
| Integer differences | 0.019% | email_network 1.85% (22,339 B) | 86.59 | 2.03% | -0.16% | Fail size, cost |

### compact

| Encoding | Saved | Example | ms/MiB | Save p95 | Load | Result |
|:---|:---|:---|:---|:---|:---|:---|
| Defaults vs. defaults | 0% | — | — | 0.88% | -0.16% | control |
| Replayed QR matrices | 19.7% | flights 87.15% (11,398,533 B) | 8.82 | 1.96% | 0.39% | pass |
| Matrix selections | 11.5% | stock_returns 54.85% (6,352,632 B) | -16.36 | 1.68% | -0.78% | pass |
| Replayed fit vectors | 5.88% | flights 76.30% (5,410,807 B) | -7.42 | 2.89% | -0.43% | pass |
| Logarithms | 5.06% | stock_returns 55.20% (6,443,165 B) | 1.90 | 2.09% | 0.21% | pass |
| Equal payloads | 4.95% | microarray 34.20% (6,431,561 B) | -29.22 | 2.25% | -0.91% | pass |
| Transposed matrices | 4.85% | microarray 34.20% (6,431,464 B) | -3.46 | 0.73% | -0.16% | pass |
| Float32 values | 3.6% | air_temperature 62.35% (4,510,842 B) | 12.35 | 1.07% | 0.02% | pass |
| Computed vectors of glm fits | 2.75% | flight_models 37.99% (2,830,405 B) | -3.60 | 1.50% | 0.23% | pass |
| Matrix products | 2.18% | digits 47.33% (2,813,405 B) | 14.99 | 1.06% | 1.80% | pass |
| Decimal prediction | 1.95% | stock_returns 32.22% (2,485,864 B) | -17.47 | 0.96% | 0.40% | pass |
| Float32 decimals | 1.84% | air_temperature 46.41% (2,358,584 B) | 1.25 | 1.92% | -0.15% | pass |
| Character row maps | 1.43% | flights 35.99% (944,993 B) | -209 | 2.86% | -7.99% | pass |
| String deltas | 1.32% | rna_seq 7.90% (1,484,350 B) | -18.87 | 0.82% | -0.77% | pass |
| Text prefix | 1.06% | github_events 15.15% (523,584 B) | 94.87 | 2.98% | 1.20% | pass |
| Float32 strides | 0.889% | air_temperature 29.35% (1,131,537 B) | 3.68 | 1.66% | -0.02% | pass |
| Linear prediction | 0.839% | diamonds 10.24% (742,427 B) | 15.53 | 4.41% | -4.07% | pass |
| Dominant values | 0.656% | single_cell 5.04% (699,525 B) | 114 | 1.97% | -3.13% | pass |
| Shared numeric dictionaries | 0.508% | health_survey 7.13% (183,280 B) | 32.94 | 1.32% | -0.08% | pass |
| Digit strings | 0.476% | commutes 13.88% (136,588 B) | -131 | 1.03% | 1.58% | pass |
| Model matrix lookups | 0.461% | flights 12.57% (241,600 B) | -849 | 1.60% | -0.01% | pass |
| Timestamp strings | 0.375% | bike_trips 33.41% (474,797 B) | -40.55 | 1.05% | -0.27% | pass |
| Records | 0.306% | covid 10.55% (335,535 B) | 53.13 | 1.59% | -0.08% | pass |
| Adjacent columns | 0.265% | covid 10.55% (335,535 B) | 38.20 | 0.87% | -0.22% | pass |
| Column order | 0.248% | hospital_events 16.29% (37,158 B) | 142 | 0.93% | -0.36% | pass |
| Hexadecimal keys | 0.162% | health_records 9.58% (204,821 B) | -46.16 | 1.20% | -0.13% | pass |
| Mixed radix | 0.143% | flights 4.00% (70,054 B) | 220 | 2.71% | -1.42% | pass |
| Replayed predictions | 0.124% | flights 8.49% (155,935 B) | -6.63 | 0.66% | -0.06% | pass |
| Missing terms | 0.0793% | clinical_trial 5.73% (43,028 B) | -83.70 | 3.06% | -0.09% | pass |
| String planes | 0.0751% | bike_trips 6.91% (70,273 B) | 6.25 | 1.29% | 0.01% | pass |
| Lists of row numbers | 0.057% | livestock 54.16% (71,945 B) | 44.51 | 0.91% | 0.01% | pass |
| Date strings | 0.048% | baseball 2.41% (60,585 B) | 147 | 1.68% | 0.08% | pass |
| Derived columns | 23.4% | air_temperature 89.14% (22,351,924 B) | 1.24 | 6.77% | -5.62% | Fail save |
| Matrix row dictionaries | 10.1% | single_cell 41.51% (9,348,114 B) | 34.98 | 22.48% | -3.62% | Fail save |
| Row maps | 8.96% | flights 76.64% (5,514,711 B) | -127 | 6.34% | -22.30% | Fail save |
| Column contexts | 6.09% | clinical_trial 57.24% (947,877 B) | 318 | 45.50% | 86.91% | Fail cost, save, load |
| Prediction | 5.54% | digits 48.76% (2,980,291 B) | 79.64 | 13.19% | -4.98% | Fail save |
| Column steps and differences | 0.494% | health_records 12.02% (264,146 B) | 480 | 11.06% | 3.05% | Fail cost, save |
| Ordered doubles | 0.447% | health_survey 5.93% (150,287 B) | 333 | 9.80% | 0.82% | Fail cost, save |
| Zstandard level 6 for text | 0.108% | health_records 1.87% (36,768 B) | 817 | 8.00% | -0.40% | Fail cost, save |
| Missing masks | 0.0957% | health_survey 2.68% (65,821 B) | 917 | 3.05% | -0.21% | Fail cost |
| Palette | 0.0731% | electricity 1.81% (6,964 B) | 660 | 5.04% | 0.08% | Fail size, cost, save |
| Large dictionaries | 0.0484% | baseball 2.12% (53,032 B) | 893 | 3.29% | 0.01% | Fail cost |
| Patches | 0.035% | electricity 8.42% (34,734 B) | 648 | 1.50% | 0.11% | Fail cost |
| Grid of products and ratios | 0.026% | growth_panel 0.99% (19,163 B) | 273 | 3.33% | 0.13% | Fail size, cost |
| Numeric runs | 0.0257% | clinical_trial 1.08% (7,696 B) | 459 | 2.13% | -1.93% | Fail size, cost |
| Byte alignment | 0.0192% | hospital_events 0.79% (1,516 B) | 1,789 | 2.11% | -0.42% | Fail size, cost |
| Per-element scales | 0.00265% | livestock 3.56% (2,249 B) | 4,575 | 1.60% | -0.09% | Fail size, cost |
| Integer differences | 0.0024% | email_network 0.19% (1,999 B) | 5,807 | 1.69% | -0.32% | Fail size, cost |
| Scattered changes | 0.0013% | hospital_events 0.08% (148 B) | 19,106 | 2.66% | 0.06% | Fail size, cost |
| Group lookup | -0.000981% | — | — | 3.38% | 0.00% | Fail size |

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
| Commit of the checkout     | 7e2239ac                     |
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
    ##  [69] systemfonts_1.3.6           foreach_1.5.2              
    ##  [71] ALL_1.56.0                  tools_4.6.1                
    ##  [73] ragg_1.6.0                  ica_1.0-3                  
    ##  [75] Rcpp_1.1.2                  glue_1.8.1                 
    ##  [77] gridExtra_2.3.1             SparseArray_1.14.0         
    ##  [79] xfun_0.64                   ranger_0.18.0              
    ##  [81] DESeq2_1.54.2               MatrixGenerics_1.26.0      
    ##  [83] numDeriv_2016.8-1.1         withr_3.0.3                
    ##  [85] fastmap_1.2.0               mitools_2.7                
    ##  [87] boot_1.3-32                 spData_2.3.5               
    ##  [89] eventdataR_0.3.1            callr_3.8.0                
    ##  [91] digest_0.6.39               timechange_0.4.0           
    ##  [93] R6_2.6.1                    textshaping_1.1.0          
    ##  [95] scattermore_1.2             airway_1.34.0              
    ##  [97] generics_0.1.4              pls_2.9-0                  
    ##  [99] data.table_1.18.6.1         class_7.3-23               
    ## [101] httr_1.4.9                  S4Arrays_1.14.3            
    ## [103] uwot_0.2.5                  pkgconfig_2.0.3            
    ## [105] gtable_0.3.6                S7_1.0.1                   
    ## [107] XVector_0.54.0              furrr_0.4.0                
    ## [109] htmltools_0.5.9             dotCall64_1.2              
    ## [111] nycflights13_1.0.2          SeuratObject_5.4.0         
    ## [113] scales_1.4.0                Biobase_2.74.1             
    ## [115] png_0.1-9                   reformulas_0.4.4           
    ## [117] tsibble_1.2.0               knitr_1.53                 
    ## [119] tzdb_0.5.0                  reshape2_1.4.5             
    ## [121] nlme_3.1-169                nloptr_2.2.1               
    ## [123] proxy_0.4-29                cachem_1.1.0               
    ## [125] zoo_1.9-1                   rsample_1.3.2              
    ## [127] stringr_1.6.0               KernSmooth_2.23-26         
    ## [129] parallel_4.6.1              stringmagic_1.3.0          
    ## [131] pillar_1.11.1               grid_4.6.1                 
    ## [133] vctrs_0.7.4                 RANN_2.6.3                 
    ## [135] fixest_0.14.2               cluster_2.1.8.2            
    ## [137] evaluate_1.0.5              readr_2.2.0                
    ## [139] cli_3.6.6                   locfit_1.5-9.12            
    ## [141] compiler_4.6.1              rlang_1.3.0                
    ## [143] future.apply_1.21.0         labeling_0.4.3             
    ## [145] classInt_0.4-11             ps_1.9.3                   
    ## [147] plyr_1.8.9                  stringi_1.8.9              
    ## [149] pharmaverseadam_1.4.0       viridisLite_0.4.3          
    ## [151] BiocParallel_1.48.1         glmnet_5.2                 
    ## [153] Matrix_1.7-5                Lahman_14.0-0              
    ## [155] RcppHNSW_0.7.0              hms_1.1.4                  
    ## [157] patchwork_1.3.2             future_1.83.0              
    ## [159] tsibbledata_0.4.1           statmod_1.5.3              
    ## [161] SummarizedExperiment_1.44.0 haven_2.6.1                
    ## [163] rbibutils_2.4.1             igraph_2.3.4               
    ## [165] RcppParallel_6.2.2          bslib_0.12.0
