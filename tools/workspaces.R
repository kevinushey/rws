# Workspaces for comparing two builds of rws: see tools/compare-builds.R.
#
# Each workspace is what a plausible analysis session leaves in the global
# environment. Add one because people keep sessions like it, ideally before
# the change it might favour, and never because a change does well on it.
# Once a workspace is here, leave its code alone so that numbers stay
# comparable across pull requests; a different session gets a new name.
# Keep out objects that rws saves through class-specific methods, such as
# terra's SpatRaster: compare-builds.R does not load the rws package,
# which registers them. Assign values rather than calling data(), whose
# delayed bindings compare-builds.R measures as values, though rws_save()
# would write the ones never used unforced.
#
# tools/benchmark.Rmd also saves each workspace with save(), saveRDS() and
# qs2, and measures what each encoding saves on them. tools/encodings.R
# keeps one synthetic input per encoding.
#
# Each workspace has
#
# - description: what the session does;
# - data: where its data comes from;
# - packages: every package it needs besides base R, recommended ones too;
# - downloads: URLs named by the file each is saved as;
# - code: the session. compare-builds.R evaluates it in the global
#   environment, with the folder of the downloads as the working directory,
#   and measures every variable it leaves there. It refers to functions of
#   packages with `::`, so that one session does not change what the next
#   one finds attached.

workspaces <- list(
  flights = list(
    description = paste(
      "The flight delay analysis of tools/benchmark.Rmd as of #393:",
      "training and test sets, two plots, two regressions and their",
      "December forecasts."
    ),
    data = "nycflights13::flights",
    packages = c("dplyr", "forcats", "ggplot2", "nycflights13", "tidyr"),
    downloads = character(),
    code = quote({
      flights <- nycflights13::flights
      completed <- flights |>
        tidyr::drop_na(dep_delay, arr_delay) |>
        dplyr::mutate(gain = dep_delay - arr_delay)
      train <- completed |> dplyr::filter(month < 12)
      test <- completed |> dplyr::filter(month == 12)

      delay_plot <- ggplot2::ggplot(train, ggplot2::aes(dep_delay, arr_delay)) +
        ggplot2::geom_bin_2d(binwidth = c(5, 5)) +
        ggplot2::geom_abline(slope = 1, intercept = 0, linetype = "dashed") +
        ggplot2::coord_cartesian(xlim = c(-30, 120), ylim = c(-60, 150)) +
        ggplot2::scale_fill_viridis_c(transform = "log10", name = "Flights") +
        ggplot2::labs(x = "Departure delay (min)", y = "Arrival delay (min)")
      carrier_plot <- ggplot2::ggplot(train, ggplot2::aes(gain, forcats::fct_reorder(carrier, gain))) +
        ggplot2::geom_vline(xintercept = 0, linetype = "dashed") +
        ggplot2::geom_boxplot(outliers = FALSE) +
        ggplot2::labs(x = "Minutes made up between departure and arrival", y = "Carrier")

      simple_fit <- lm(arr_delay ~ dep_delay, data = train)
      adjusted_fit <- lm(
        arr_delay ~ dep_delay + distance + hour + carrier + origin,
        data = train
      )

      predictions <- test |>
        dplyr::mutate(
          simple = predict(simple_fit, newdata = test),
          adjusted = predict(adjusted_fit, newdata = test)
        )
      scores <- predictions |>
        dplyr::select(arr_delay, unchanged = dep_delay, simple, adjusted) |>
        tidyr::pivot_longer(-arr_delay, names_to = "forecast", values_to = "estimate") |>
        dplyr::mutate(error = estimate - arr_delay) |>
        dplyr::summarise(
          mae = mean(abs(error)),
          rmse = sqrt(mean(error^2)),
          .by = forecast
        )
    })
  ),

  flight_models = list(
    description = paste(
      "Models of arrival delay on the training flights of the flights",
      "workspace: a linear regression, a logistic regression for delays",
      "over 15 minutes and a mixed model with carrier and origin effects.",
      "The fits of #383 and #391."
    ),
    data = "nycflights13::flights",
    packages = c("dplyr", "lme4", "nycflights13", "tidyr"),
    downloads = character(),
    code = quote({
      flights <- nycflights13::flights
      completed <- flights |>
        tidyr::drop_na(dep_delay, arr_delay) |>
        dplyr::mutate(gain = dep_delay - arr_delay)
      train <- completed |> dplyr::filter(month < 12)

      delay_fit <- lm(arr_delay ~ dep_delay, data = train)
      late_fit <- glm(
        arr_delay > 15 ~ dep_delay + distance + carrier,
        family = binomial,
        data = train
      )
      mixed_fit <- lme4::lmer(
        arr_delay ~ dep_delay + distance + (1 | carrier / origin),
        data = train
      )
    })
  ),

  flight_tables = list(
    description = paste(
      "The flights, weather and planes of nycflights13 as data.tables:",
      "the flights joined with the weather at their origin and hour, mean",
      "delays by carrier and month and by origin and visibility, and each",
      "plane's mean delay and age."
    ),
    data = "nycflights13::flights, nycflights13::weather and nycflights13::planes",
    packages = c("data.table", "nycflights13"),
    downloads = character(),
    code = quote({
      flights <- data.table::as.data.table(nycflights13::flights)
      weather <- data.table::as.data.table(nycflights13::weather)
      planes <- data.table::as.data.table(nycflights13::planes)

      flights[, gain := dep_delay - arr_delay]
      data.table::setkey(flights, origin, time_hour)
      data.table::setkey(weather, origin, time_hour)
      flight_weather <- weather[flights]

      by_carrier <- flights[
        !is.na(arr_delay),
        .(flights = .N, dep_delay = mean(dep_delay), arr_delay = mean(arr_delay), gain = median(gain)),
        keyby = .(carrier, month)
      ]
      by_visibility <- flight_weather[
        !is.na(arr_delay) & !is.na(visib),
        .(flights = .N, arr_delay = mean(arr_delay)),
        keyby = .(origin, visib = round(visib))
      ]
      plane_delays <- planes[
        flights[!is.na(arr_delay), .(flights = .N, arr_delay = mean(arr_delay)), by = tailnum],
        on = "tailnum"
      ][, age := 2013L - year]
    })
  ),

  diamonds = list(
    description = paste(
      "Diamond prices: a log-linear regression on carat and cut, and a",
      "random forest of 50 trees on every column. The fits of #383 and #391."
    ),
    data = "ggplot2::diamonds",
    packages = c("ggplot2", "ranger"),
    downloads = character(),
    code = quote({
      diamonds <- ggplot2::diamonds
      price_fit <- lm(log(price) ~ log(carat) + cut, data = diamonds)
      price_forest <- ranger::ranger(
        price ~ .,
        data = diamonds,
        num.trees = 50,
        seed = 1
      )
    })
  ),

  air_temperature = list(
    description = paste(
      "Six-hourly air temperature near the surface for the first 100 days",
      "of 2023 on a 2.5 degree global grid, as an array of latitude by",
      "longitude by time, with the mean of each cell and the departures",
      "from it. The grid of #380."
    ),
    data = paste(
      "NCEP/NCAR Reanalysis 1 from NOAA PSL, air.sig995.2023.nc:",
      "float32 values, read with terra."
    ),
    packages = "terra",
    downloads = c(
      "air.sig995.2023.nc" =
        "https://downloads.psl.noaa.gov/Datasets/ncep.reanalysis/surface/air.sig995.2023.nc"
    ),
    code = quote({
      air_raster <- terra::rast("air.sig995.2023.nc")[[1:400]]
      air <- terra::as.array(air_raster)
      times <- terra::time(air_raster)
      rm(air_raster)

      cell_mean <- apply(air, c(1, 2), mean)
      anomaly <- sweep(air, c(1, 2), cell_mean)
    })
  ),

  shakespeare = list(
    description = paste(
      "Word and word pair counts in the complete works of Shakespeare,",
      "keeping the lines of text and every word in order."
    ),
    data = paste(
      "Project Gutenberg eBook 100, as plain text. Gutenberg regenerates",
      "its files from time to time, so the cached download can differ",
      "from a new one."
    ),
    packages = character(),
    downloads = c("pg100.txt" = "https://www.gutenberg.org/cache/epub/100/pg100.txt"),
    code = quote({
      lines <- readLines("pg100.txt", encoding = "UTF-8")
      lines <- lines[nzchar(trimws(lines))]

      words <- tolower(unlist(strsplit(lines, "[^[:alpha:]']+")))
      words <- words[nzchar(words)]
      word_counts <- as.data.frame(table(word = words), responseName = "n", stringsAsFactors = FALSE)
      word_counts <- word_counts[order(-word_counts$n, word_counts$word), ]

      pairs <- paste(words[-length(words)], words[-1])
      pair_counts <- as.data.frame(table(pair = pairs), responseName = "n", stringsAsFactors = FALSE)
      pair_counts <- pair_counts[pair_counts$n > 1, ]
    })
  ),

  portfolio = list(
    description = paste(
      "A Monte Carlo study of a portfolio of 40 assets: 100,000 draws of",
      "their annual returns from a three-factor model, the portfolio's",
      "return in each draw and its value at risk."
    ),
    data = "Simulated with set.seed(1).",
    packages = "MASS",
    downloads = character(),
    code = quote({
      set.seed(1)
      assets <- 40
      draws <- 100000
      loadings <- matrix(rnorm(assets * 3, mean = 0.1, sd = 0.05), assets)
      covariance <- tcrossprod(loadings) + diag(runif(assets, 0.01, 0.04))
      expected <- runif(assets, 0.02, 0.10)
      returns <- MASS::mvrnorm(draws, expected, covariance)
      colnames(returns) <- sprintf("asset_%02d", seq_len(assets))

      weights <- rep(1 / assets, assets)
      portfolio <- drop(returns %*% weights)
      value_at_risk <- -quantile(portfolio, c(0.01, 0.05))
      summary_table <- data.frame(
        asset = colnames(returns),
        mean = colMeans(returns),
        sd = apply(returns, 2, sd),
        beta = apply(returns, 2, function(r) cov(r, portfolio) / var(portfolio))
      )
    })
  )
)
