# Workspaces for comparing two builds of rws: see tools/compare-builds.R.
#
# Each workspace is what a plausible analysis session leaves in the global
# environment. Add one because people keep sessions like it, ideally before
# the change it might favour, and never because a change that is still
# being decided does well on it. An encoding that is kept for a kind of
# data the others lack may get a workspace with that data, so that
# something here measures it: exchange_rates, transit_ridership and
# livestock are those (#433), and their descriptions say what in the data
# it is.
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
# - packages: every package it needs besides base R, recommended ones too.
#   compare-builds.R installs the missing ones from CRAN, or as
#   tools/packages.R specifies them;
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
  ),

  rna_seq = list(
    description = paste(
      "Differential expression in the airway RNA-seq experiment with DESeq2:",
      "the counts as a SummarizedExperiment, the fitted data set, its results",
      "table and significant genes, normalized and variance-stabilized counts,",
      "and a PCA of the samples and the distances between them."
    ),
    data = "The airway package of Bioconductor: read counts for 8 samples.",
    packages = c("airway", "DESeq2", "SummarizedExperiment"),
    downloads = character(),
    code = quote({
      load(system.file("data", "airway.RData", package = "airway"))
      dds <- DESeq2::DESeqDataSet(airway, design = ~ cell + dex)
      dds <- dds[rowSums(DESeq2::counts(dds)) >= 10, ]
      dds <- DESeq2::DESeq(dds, quiet = TRUE)
      res <- DESeq2::results(dds)
      significant <- as.data.frame(res[which(res$padj < 0.05), ])
      significant <- significant[order(significant$padj), ]

      norm_counts <- DESeq2::counts(dds, normalized = TRUE)
      vsd <- DESeq2::vst(dds, blind = FALSE)
      pca <- prcomp(t(SummarizedExperiment::assay(vsd)))
      sample_dists <- dist(t(SummarizedExperiment::assay(vsd)))
    })
  ),

  microarray = list(
    description = paste(
      "The B-cell samples of the ALL leukemia microarrays: expression values,",
      "a limma fit of BCR/ABL against no fusion with its table of genes, and",
      "a cross-validated lasso classifier on the transposed matrix."
    ),
    data = "The ALL package of Bioconductor: an ExpressionSet of 12,625 probes by 128 samples.",
    packages = c("ALL", "Biobase", "glmnet", "limma"),
    downloads = character(),
    code = quote({
      load(system.file("data", "ALL.rda", package = "ALL"))
      bcell <- ALL[, grepl("^B", ALL$BT) & ALL$mol.biol %in% c("BCR/ABL", "NEG")]
      bcell$mol.biol <- factor(bcell$mol.biol)

      expr <- Biobase::exprs(bcell)
      design <- model.matrix(~ mol.biol, Biobase::pData(bcell))
      fit <- limma::eBayes(limma::lmFit(expr, design))
      top <- limma::topTable(fit, coef = 2, number = Inf)

      x <- t(expr)
      y <- bcell$mol.biol
      set.seed(1)
      cv_fit <- glmnet::cv.glmnet(x, y, family = "binomial")
    })
  ),

  single_cell = list(
    description = paste(
      "The Seurat tutorial on 2,700 blood cells: sparse counts, the object",
      "after normalization, scaling, PCA, clustering and UMAP, and the",
      "marker genes of each cluster."
    ),
    data = "10x Genomics, pbmc3k filtered gene-barcode matrices.",
    packages = c("Seurat", "uwot"),
    downloads = c(
      "pbmc3k_filtered_gene_bc_matrices.tar.gz" =
        "https://cf.10xgenomics.com/samples/cell/pbmc3k/pbmc3k_filtered_gene_bc_matrices.tar.gz"
    ),
    code = quote({
      untar("pbmc3k_filtered_gene_bc_matrices.tar.gz", exdir = tempdir())
      counts <- Seurat::Read10X(file.path(tempdir(), "filtered_gene_bc_matrices", "hg19"))
      pbmc <- Seurat::CreateSeuratObject(counts, project = "pbmc3k", min.cells = 3, min.features = 200)
      pbmc[["percent.mt"]] <- Seurat::PercentageFeatureSet(pbmc, pattern = "^MT-")
      pbmc <- subset(pbmc, subset = nFeature_RNA > 200 & nFeature_RNA < 2500 & percent.mt < 5)
      pbmc <- Seurat::NormalizeData(pbmc, verbose = FALSE)
      pbmc <- Seurat::FindVariableFeatures(pbmc, verbose = FALSE)
      pbmc <- Seurat::ScaleData(pbmc, verbose = FALSE)
      pbmc <- Seurat::RunPCA(pbmc, verbose = FALSE)
      pbmc <- Seurat::FindNeighbors(pbmc, dims = 1:10, verbose = FALSE)
      pbmc <- Seurat::FindClusters(pbmc, resolution = 0.5, verbose = FALSE)
      pbmc <- Seurat::RunUMAP(pbmc, dims = 1:10, verbose = FALSE)
      markers <- Seurat::FindAllMarkers(pbmc, only.pos = TRUE, verbose = FALSE)
    })
  ),

  health_survey = list(
    description = paste(
      "NHANES 2017-2018 read from SAS transport files: demographics, body",
      "measures, blood pressure, cholesterol and a day of dietary recall,",
      "joined by respondent, with a survey design, adults' weighted mean",
      "body mass index by age group and sex and a weighted regression of",
      "their systolic pressure."
    ),
    data = "CDC National Health and Nutrition Examination Survey, 2017-2018 public files.",
    packages = c("dplyr", "haven", "survey"),
    downloads = c(
      "DEMO_J.xpt" = "https://wwwn.cdc.gov/Nchs/Data/Nhanes/Public/2017/DataFiles/DEMO_J.xpt",
      "BMX_J.xpt" = "https://wwwn.cdc.gov/Nchs/Data/Nhanes/Public/2017/DataFiles/BMX_J.xpt",
      "BPX_J.xpt" = "https://wwwn.cdc.gov/Nchs/Data/Nhanes/Public/2017/DataFiles/BPX_J.xpt",
      "TCHOL_J.xpt" = "https://wwwn.cdc.gov/Nchs/Data/Nhanes/Public/2017/DataFiles/TCHOL_J.xpt",
      "DR1TOT_J.xpt" = "https://wwwn.cdc.gov/Nchs/Data/Nhanes/Public/2017/DataFiles/DR1TOT_J.xpt"
    ),
    code = quote({
      demo <- haven::read_xpt("DEMO_J.xpt")
      body <- haven::read_xpt("BMX_J.xpt")
      pressure <- haven::read_xpt("BPX_J.xpt")
      cholesterol <- haven::read_xpt("TCHOL_J.xpt")
      diet <- haven::read_xpt("DR1TOT_J.xpt")

      nhanes <- demo |>
        dplyr::left_join(body, by = "SEQN") |>
        dplyr::left_join(pressure, by = "SEQN") |>
        dplyr::left_join(cholesterol, by = "SEQN") |>
        dplyr::left_join(dplyr::select(diet, SEQN, DR1TKCAL, DR1TSODI, DR1TSUGR), by = "SEQN") |>
        dplyr::mutate(
          age_group = cut(RIDAGEYR, c(0, 19, 39, 59, Inf), c("0-19", "20-39", "40-59", "60+"), include.lowest = TRUE),
          sex = factor(RIAGENDR, 1:2, c("Male", "Female")),
          systolic = rowMeans(cbind(BPXSY1, BPXSY2, BPXSY3), na.rm = TRUE),
          diastolic = rowMeans(cbind(BPXDI1, BPXDI2, BPXDI3), na.rm = TRUE),
          obese = BMXBMI >= 30
        )

      design <- survey::svydesign(
        ids = ~SDMVPSU,
        strata = ~SDMVSTRA,
        weights = ~WTMEC2YR,
        nest = TRUE,
        data = dplyr::filter(nhanes, RIDSTATR == 2)
      )
      adults <- subset(design, RIDAGEYR >= 20)
      bmi_by_group <- survey::svyby(~BMXBMI, ~ age_group + sex, adults, survey::svymean, na.rm = TRUE)
      pressure_fit <- survey::svyglm(systolic ~ RIDAGEYR + sex + BMXBMI, design = adults)
    })
  ),

  storm_tracks = list(
    description = paste(
      "Atlantic storm positions as simple features: one point per",
      "observation, one line per storm, the countries of the world, the",
      "country each position lies in, positions by country and storm status,",
      "and the points in another projection."
    ),
    data = "dplyr::storms (NOAA HURDAT2) and spData::world (Natural Earth).",
    packages = c("dplyr", "sf", "spData"),
    downloads = character(),
    code = quote({
      storms <- sf::st_as_sf(dplyr::storms, coords = c("long", "lat"), crs = 4326)
      tracks <- storms |>
        dplyr::group_by(name, year) |>
        dplyr::summarise(wind = max(wind), observations = dplyr::n(), do_union = FALSE, .groups = "drop") |>
        dplyr::filter(observations > 1) |>
        sf::st_cast("LINESTRING")

      world <- spData::world
      over_land <- sf::st_join(storms, world["name_long"])
      by_country <- over_land |>
        sf::st_drop_geometry() |>
        dplyr::filter(!is.na(name_long)) |>
        dplyr::count(name_long, status, sort = TRUE)
      storms_projected <- sf::st_transform(storms, "ESRI:54009")
    })
  ),

  stock_returns = list(
    description = paste(
      "Daily prices of the S&P 500 constituents from 2007 to 2015 as an xts",
      "matrix, their log returns, a training and a test period, each stock's",
      "market beta, the correlations of the stocks, and the index's returns",
      "and rolling volatility."
    ),
    data = "qrmdata::SP500_const and qrmdata::SP500, adjusted closing prices.",
    packages = c("qrmdata", "xts", "zoo"),
    downloads = character(),
    code = quote({
      load(system.file("data", "SP500_const.rda", package = "qrmdata"))
      load(system.file("data", "SP500.rda", package = "qrmdata"))

      prices <- xts::as.xts(SP500_const)["2007/2015"]
      prices <- prices[, colSums(is.na(prices)) == 0]
      returns <- diff(log(prices))[-1, ]
      index_returns <- diff(log(SP500["2007/2015"]))[-1]

      train <- returns["/2013"]
      test <- returns["2014/"]
      market <- as.numeric(index_returns[zoo::index(train)])
      betas <- apply(train, 2, function(r) cov(r, market) / var(market))
      volatility <- zoo::rollapply(index_returns, 21, sd, fill = NA, align = "right") * sqrt(252)
      correlation <- cor(train)
    })
  ),

  electricity = list(
    description = paste(
      "Half-hourly electricity demand in Victoria, Australia, as a tsibble:",
      "two years to train on and one to test, daily totals, a regression on",
      "temperature, hour and holidays, and its forecast errors."
    ),
    data = "tsibbledata::vic_elec.",
    packages = c("dplyr", "lubridate", "tsibble", "tsibbledata"),
    downloads = character(),
    code = quote({
      elec <- tsibbledata::vic_elec
      daily <- elec |>
        tsibble::index_by(Date) |>
        dplyr::summarise(Demand = sum(Demand), Temperature = max(Temperature), Holiday = any(Holiday))

      train <- dplyr::filter(elec, lubridate::year(Time) < 2014)
      test <- dplyr::filter(elec, lubridate::year(Time) == 2014)

      demand_fit <- lm(
        Demand ~ Temperature + I(Temperature^2) + factor(lubridate::hour(Time)) + Holiday,
        data = train
      )
      forecast <- test |>
        dplyr::mutate(
          predicted = predict(demand_fit, newdata = test),
          error = Demand - predicted
        )
    })
  ),

  clinical_trial = list(
    description = paste(
      "Analysis data sets of a clinical trial in CDISC ADaM form: subjects,",
      "adverse events, laboratory results and vital signs, with the number",
      "of subjects who had each treatment-emergent adverse event by arm, mean",
      "laboratory changes by arm, test and visit, and baseline vitals."
    ),
    data = "The pharmaverseadam package: ADaM data sets derived from the CDISC pilot study.",
    packages = c("dplyr", "pharmaverseadam"),
    downloads = character(),
    code = quote({
      adsl <- pharmaverseadam::adsl
      adae <- pharmaverseadam::adae
      adlb <- pharmaverseadam::adlb
      advs <- pharmaverseadam::advs

      safety <- dplyr::filter(adsl, SAFFL == "Y")
      ae_counts <- adae |>
        dplyr::filter(TRTEMFL == "Y") |>
        dplyr::distinct(USUBJID, TRT01A, AEBODSYS, AEDECOD) |>
        dplyr::count(TRT01A, AEBODSYS, AEDECOD, name = "subjects")
      lab_changes <- adlb |>
        dplyr::filter(!is.na(CHG), !is.na(AVISIT)) |>
        dplyr::summarise(
          n = dplyr::n(),
          mean = mean(CHG),
          sd = sd(CHG),
          .by = c(TRT01A, PARAMCD, AVISIT)
        )
      baseline_vitals <- dplyr::filter(advs, ABLFL == "Y")
    })
  ),

  health_records = list(
    description = paste(
      "Synthetic electronic health records read from CSV files: patients,",
      "encounters, conditions, observations and medications keyed by UUIDs,",
      "with the diabetic patients and their HbA1c results, and every",
      "patient's visit counts and medication costs."
    ),
    data = "Synthea sample data, CSV export of April 2020 (about 1,000 patients).",
    packages = c("dplyr", "readr"),
    downloads = c(
      "synthea_sample_data_csv_apr2020.zip" =
        "https://synthetichealth.github.io/synthea-sample-data/downloads/synthea_sample_data_csv_apr2020.zip"
    ),
    code = quote({
      patients <- readr::read_csv(unz("synthea_sample_data_csv_apr2020.zip", "csv/patients.csv"), show_col_types = FALSE)
      encounters <- readr::read_csv(unz("synthea_sample_data_csv_apr2020.zip", "csv/encounters.csv"), show_col_types = FALSE)
      conditions <- readr::read_csv(unz("synthea_sample_data_csv_apr2020.zip", "csv/conditions.csv"), show_col_types = FALSE)
      observations <- readr::read_csv(unz("synthea_sample_data_csv_apr2020.zip", "csv/observations.csv"), show_col_types = FALSE)
      medications <- readr::read_csv(unz("synthea_sample_data_csv_apr2020.zip", "csv/medications.csv"), show_col_types = FALSE)

      diabetics <- conditions |>
        dplyr::filter(grepl("Diabetes", DESCRIPTION)) |>
        dplyr::summarise(diagnosed = min(START), .by = PATIENT) |>
        dplyr::inner_join(patients, by = c(PATIENT = "Id"))
      hba1c <- observations |>
        dplyr::filter(CODE == "4548-4") |>
        dplyr::semi_join(diabetics, by = "PATIENT") |>
        dplyr::mutate(VALUE = as.numeric(VALUE))
      visits <- encounters |>
        dplyr::count(PATIENT, ENCOUNTERCLASS, name = "encounters")
      costs <- medications |>
        dplyr::summarise(total = sum(TOTALCOST), .by = c(PATIENT, DESCRIPTION))
    })
  ),

  bike_trips = list(
    description = paste(
      "A month of bike share trips read with read.csv(): ride identifiers",
      "and timestamps as text, parsed times, trip minutes, the trips of 1 to",
      "120 minutes, their number and median length by start station and",
      "rider type, and their number by weekday and hour."
    ),
    data = "Citi Bike trip data for Jersey City, January 2023.",
    packages = character(),
    downloads = c(
      "JC-202301-citibike-tripdata.csv.zip" =
        "https://s3.amazonaws.com/tripdata/JC-202301-citibike-tripdata.csv.zip"
    ),
    code = quote({
      trips <- read.csv(unz("JC-202301-citibike-tripdata.csv.zip", "JC-202301-citibike-tripdata.csv"))
      trips$started <- as.POSIXct(trips$started_at, tz = "America/New_York")
      trips$ended <- as.POSIXct(trips$ended_at, tz = "America/New_York")
      trips$minutes <- as.numeric(difftime(trips$ended, trips$started, units = "mins"))

      short <- trips[!is.na(trips$minutes) & trips$minutes > 1 & trips$minutes < 120, ]
      departures <- aggregate(
        minutes ~ start_station_name + member_casual,
        data = short,
        FUN = function(m) c(trips = length(m), median = median(m))
      )
      by_hour <- table(
        weekday = weekdays(short$started),
        hour = as.integer(format(short$started, "%H"))
      )
    })
  ),

  commutes = list(
    description = paste(
      "Home-to-work job counts between census blocks of Rhode Island, with",
      "block identifiers as 15-digit strings, summed to census tracts and",
      "to the share of each home tract's jobs in the state that are in the",
      "same tract."
    ),
    data = "US Census Bureau LEHD Origin-Destination Employment Statistics (LODES8), Rhode Island, 2021.",
    packages = character(),
    downloads = c(
      "ri_od_main_JT00_2021.csv.gz" =
        "https://lehd.ces.census.gov/data/lodes/LODES8/ri/od/ri_od_main_JT00_2021.csv.gz"
    ),
    code = quote({
      od <- read.csv(
        gzfile("ri_od_main_JT00_2021.csv.gz"),
        colClasses = c(w_geocode = "character", h_geocode = "character", createdate = "character")
      )
      od$w_tract <- substr(od$w_geocode, 1, 11)
      od$h_tract <- substr(od$h_geocode, 1, 11)

      tract_flows <- aggregate(S000 ~ h_tract + w_tract, data = od, FUN = sum)
      workers <- aggregate(S000 ~ h_tract, data = od, FUN = sum)
      stay <- tract_flows[tract_flows$h_tract == tract_flows$w_tract, ]
      stay_share <- merge(workers, stay[c("h_tract", "S000")], by = "h_tract", suffixes = c("", "_same"))
      stay_share$share <- stay_share$S000_same / stay_share$S000
    })
  ),

  covid = list(
    description = paste(
      "Cumulative COVID-19 cases and deaths by day: the wide tables as",
      "published, with a row per country or province, the same in long form,",
      "a table by country and day with daily counts, seven-day averages and",
      "new cases per 100,000 people, and each country's last day."
    ),
    data = "Johns Hopkins CSSE COVID-19 time series, at the repository's last commit of March 2023.",
    packages = c("dplyr", "tidyr", "zoo"),
    downloads = c(
      "time_series_covid19_confirmed_global.csv" =
        "https://raw.githubusercontent.com/CSSEGISandData/COVID-19/4360e50239b4eb6b22f3a1759323748f36752177/csse_covid_19_data/csse_covid_19_time_series/time_series_covid19_confirmed_global.csv",
      "time_series_covid19_deaths_global.csv" =
        "https://raw.githubusercontent.com/CSSEGISandData/COVID-19/4360e50239b4eb6b22f3a1759323748f36752177/csse_covid_19_data/csse_covid_19_time_series/time_series_covid19_deaths_global.csv",
      "UID_ISO_FIPS_LookUp_Table.csv" =
        "https://raw.githubusercontent.com/CSSEGISandData/COVID-19/4360e50239b4eb6b22f3a1759323748f36752177/csse_covid_19_data/UID_ISO_FIPS_LookUp_Table.csv"
    ),
    code = quote({
      confirmed <- read.csv("time_series_covid19_confirmed_global.csv", check.names = FALSE)
      deaths <- read.csv("time_series_covid19_deaths_global.csv", check.names = FALSE)
      lookup <- read.csv("UID_ISO_FIPS_LookUp_Table.csv")
      population <- lookup |>
        dplyr::filter(Province_State == "") |>
        dplyr::select(country = Country_Region, population = Population)

      by_day <- dplyr::inner_join(
        tidyr::pivot_longer(confirmed, -(1:4), names_to = "date", values_to = "cases"),
        tidyr::pivot_longer(deaths, -(1:4), names_to = "date", values_to = "deaths"),
        by = c("Province/State", "Country/Region", "Lat", "Long", "date")
      )
      countries <- by_day |>
        dplyr::mutate(country = `Country/Region`, date = as.Date(date, "%m/%d/%y")) |>
        dplyr::summarise(cases = sum(cases), deaths = sum(deaths), .by = c(country, date)) |>
        dplyr::arrange(country, date) |>
        dplyr::mutate(
          new_cases = cases - dplyr::lag(cases, default = 0),
          new_deaths = deaths - dplyr::lag(deaths, default = 0),
          cases_7d = zoo::rollmean(new_cases, 7, fill = NA, align = "right"),
          deaths_7d = zoo::rollmean(new_deaths, 7, fill = NA, align = "right"),
          .by = country
        ) |>
        dplyr::left_join(population, by = "country") |>
        dplyr::mutate(cases_per_100k = 1e5 * cases_7d / population)
      latest <- dplyr::slice_max(countries, date, by = country)
    })
  ),

  email_network = list(
    description = paste(
      "The Enron email network: the edge list as read, the graph, each",
      "node's degree, PageRank, component and Louvain community, and the",
      "distances from the node of highest degree."
    ),
    data = "SNAP email-Enron: 36,692 addresses and 183,831 undirected edges.",
    packages = "igraph",
    downloads = c("email-Enron.txt.gz" = "https://snap.stanford.edu/data/email-Enron.txt.gz"),
    code = quote({
      edges <- read.table(gzfile("email-Enron.txt.gz"), col.names = c("from", "to"))
      graph <- igraph::simplify(igraph::graph_from_data_frame(edges, directed = FALSE))

      set.seed(1)
      communities <- igraph::cluster_louvain(graph)
      nodes <- data.frame(
        name = igraph::V(graph)$name,
        degree = igraph::degree(graph),
        pagerank = igraph::page_rank(graph)$vector,
        component = igraph::components(graph)$membership,
        community = as.integer(igraph::membership(communities))
      )
      distances <- igraph::distances(graph, v = which.max(nodes$degree))
    })
  ),

  growth_panel = list(
    description = paste(
      "A country-year panel from the Penn World Table: the table as",
      "published, GDP per person and its growth since 1970, a regression",
      "of growth with country and year fixed effects, and mean growth by",
      "country and decade."
    ),
    data = "pwt10::pwt10.01, Penn World Table 10.01.",
    packages = c("dplyr", "fixest", "pwt10"),
    downloads = character(),
    code = quote({
      pwt <- pwt10::pwt10.01
      panel <- pwt |>
        dplyr::filter(year >= 1970, !is.na(rgdpna), !is.na(pop)) |>
        dplyr::arrange(country, year) |>
        dplyr::mutate(
          gdp_per_person = rgdpna / pop,
          growth = log(gdp_per_person) - dplyr::lag(log(gdp_per_person)),
          initial = dplyr::lag(log(gdp_per_person)),
          .by = country
        )
      growth_fit <- fixest::feols(growth ~ initial + csh_i + hc + pop | country + year, data = panel)
      effects <- fixest::fixef(growth_fit)
      decades <- panel |>
        dplyr::mutate(decade = 10 * year %/% 10) |>
        dplyr::summarise(growth = mean(growth, na.rm = TRUE), .by = c(country, decade))
    })
  ),

  baseball = list(
    description = paste(
      "Season batting lines, players and salaries from the Lahman baseball",
      "database, with batting, on-base and slugging averages for seasons of",
      "100 at bats or more, career totals and a regression of salary on",
      "performance."
    ),
    data = "The Lahman package: Batting, People and Salaries.",
    packages = c("dplyr", "Lahman"),
    downloads = character(),
    code = quote({
      batting <- Lahman::Batting
      people <- Lahman::People
      salaries <- Lahman::Salaries

      seasons <- batting |>
        dplyr::filter(AB >= 100) |>
        dplyr::mutate(
          average = H / AB,
          on_base = (H + BB + HBP) / (AB + BB + HBP + SF),
          slugging = (H + X2B + 2 * X3B + 3 * HR) / AB
        )
      careers <- batting |>
        dplyr::summarise(
          seasons = dplyr::n_distinct(yearID),
          dplyr::across(c(G, AB, H, HR, BB, SO), sum),
          .by = playerID
        ) |>
        dplyr::mutate(average = H / AB) |>
        dplyr::inner_join(dplyr::select(people, playerID, nameFirst, nameLast, birthYear, debut), by = "playerID")
      paid <- dplyr::inner_join(seasons, salaries, by = c("playerID", "yearID", "teamID", "lgID"))
      salary_fit <- lm(log(salary) ~ on_base + slugging + factor(yearID), data = paid)
    })
  ),

  digits = list(
    description = paste(
      "10,000 handwritten digits as a matrix of pixel intensities, the",
      "same scaled to [0, 1], a training and a test split, the first 50",
      "principal components of the training rows, and a 5-nearest-neighbour",
      "classifier on them with its confusion table."
    ),
    data = "MNIST test set, read from the IDX files.",
    packages = "class",
    downloads = c(
      "t10k-images-idx3-ubyte.gz" = "https://storage.googleapis.com/cvdf-datasets/mnist/t10k-images-idx3-ubyte.gz",
      "t10k-labels-idx1-ubyte.gz" = "https://storage.googleapis.com/cvdf-datasets/mnist/t10k-labels-idx1-ubyte.gz"
    ),
    code = quote({
      connection <- gzfile("t10k-images-idx3-ubyte.gz", "rb")
      header <- readBin(connection, "integer", 4, endian = "big")
      images <- matrix(
        readBin(connection, "integer", prod(header[-1]), size = 1, signed = FALSE),
        nrow = header[[2]],
        byrow = TRUE
      )
      close(connection)
      connection <- gzfile("t10k-labels-idx1-ubyte.gz", "rb")
      readBin(connection, "integer", 2, endian = "big")
      labels <- factor(readBin(connection, "integer", nrow(images), size = 1, signed = FALSE))
      close(connection)
      rm(connection, header)

      x <- images / 255
      set.seed(1)
      in_train <- sample(nrow(x), 8000)
      x_train <- x[in_train, ]
      x_test <- x[-in_train, ]

      pca <- prcomp(x_train, rank. = 50)
      test_scores <- predict(pca, x_test)
      predicted <- class::knn(pca$x, test_scores, labels[in_train], k = 5)
      confusion <- table(predicted, actual = labels[-in_train])
    })
  ),

  census_income = list(
    description = paste(
      "The adult census income data with a stratified split, ten",
      "cross-validation folds of the training rows, a logistic regression",
      "and a random forest, and the forest's test predictions."
    ),
    data = "UCI Machine Learning Repository, Adult data set.",
    packages = c("ranger", "rsample"),
    downloads = c(
      "adult.data" = "https://archive.ics.uci.edu/ml/machine-learning-databases/adult/adult.data"
    ),
    code = quote({
      adult <- read.csv(
        "adult.data",
        header = FALSE,
        strip.white = TRUE,
        na.strings = "?",
        stringsAsFactors = TRUE,
        col.names = c(
          "age", "workclass", "fnlwgt", "education", "education_num",
          "marital_status", "occupation", "relationship", "race", "sex",
          "capital_gain", "capital_loss", "hours_per_week", "native_country",
          "income"
        )
      )
      adult <- adult[complete.cases(adult), ]

      set.seed(1)
      split <- rsample::initial_split(adult, prop = 0.8, strata = income)
      train <- rsample::training(split)
      test <- rsample::testing(split)
      folds <- rsample::vfold_cv(train, v = 10, strata = income)

      income_glm <- glm(income ~ . - native_country, family = binomial, data = train)
      income_forest <- ranger::ranger(income ~ ., data = train, num.trees = 50, probability = TRUE, seed = 1)
      test$probability <- predict(income_forest, test)$predictions[, ">50K"]
    })
  ),

  github_events = list(
    description = paste(
      "An hour of public GitHub events: the parsed JSON as a list of",
      "records, a table with one row per event, the pushed commits, and",
      "events by type and for the 100 busiest repositories."
    ),
    data = "GH Archive, 2015-01-01 15:00 UTC.",
    packages = "jsonlite",
    downloads = c("2015-01-01-15.json.gz" = "https://data.gharchive.org/2015-01-01-15.json.gz"),
    code = quote({
      raw <- lapply(readLines(gzfile("2015-01-01-15.json.gz"), warn = FALSE), jsonlite::fromJSON, simplifyVector = FALSE)
      events <- data.frame(
        id = vapply(raw, function(e) e$id, ""),
        type = vapply(raw, function(e) e$type, ""),
        actor = vapply(raw, function(e) e$actor$login, ""),
        actor_id = vapply(raw, function(e) e$actor$id, 0L),
        repo = vapply(raw, function(e) e$repo$name, ""),
        repo_id = vapply(raw, function(e) e$repo$id, 0L),
        created_at = as.POSIXct(vapply(raw, function(e) e$created_at, ""), format = "%Y-%m-%dT%H:%M:%SZ", tz = "UTC")
      )

      pushes <- raw[events$type == "PushEvent"]
      commits <- do.call(rbind, lapply(pushes, function(e) {
        if (length(e$payload$commits) == 0)
          return(NULL)
        data.frame(
          repo = e$repo$name,
          sha = vapply(e$payload$commits, function(commit) commit$sha, ""),
          author = vapply(e$payload$commits, function(commit) commit$author$name, ""),
          message = vapply(e$payload$commits, function(commit) commit$message, "")
        )
      }))
      by_type <- as.data.frame(table(type = events$type), responseName = "events")
      by_repo <- sort(table(events$repo), decreasing = TRUE)[1:100]
    })
  ),

  hospital_events = list(
    description = paste(
      "The event log of a Dutch academic hospital: one row for each",
      "activity done for a patient over three years, in 98 columns of",
      "codes, with the attributes of a case repeated on each of its events.",
      "The log, its cases, how often each activity occurs, how often work",
      "passes from one department to another, events by month and",
      "department, and the events of the most common diagnosis."
    ),
    data = "eventdataR::hospital, the log of the Business Process Intelligence Challenge 2011.",
    packages = c("dplyr", "eventdataR"),
    downloads = character(),
    code = quote({
      hospital <- eventdataR::hospital

      cases <- hospital |>
        dplyr::summarise(
          events = dplyr::n(),
          first = min(timestamp),
          last = max(timestamp),
          age = dplyr::first(CASE_age),
          diagnosis = dplyr::first(CASE_diagnosis),
          .by = case_id
        ) |>
        dplyr::mutate(days = as.numeric(difftime(last, first, units = "days")))
      activities <- hospital |>
        dplyr::summarise(events = dplyr::n(), cases = dplyr::n_distinct(case_id), .by = activity) |>
        dplyr::arrange(dplyr::desc(events))
      handovers <- hospital |>
        dplyr::mutate(to = dplyr::lead(group), .by = case_id) |>
        dplyr::filter(!is.na(to), group != to) |>
        dplyr::count(from = group, to, name = "handovers")
      monthly <- hospital |>
        dplyr::count(month = format(timestamp, "%Y-%m"), group, name = "events")
      cervix <- dplyr::filter(hospital, CASE_diagnosis_code == "M13")
    })
  ),

  exchange_rates = list(
    description = paste(
      "Daily exchange rates against the US dollar from 2000 to 2015 as an",
      "xts matrix, two stock indices, oil and gold prices, and the rates' log",
      "returns, monthly means, rolling volatility and correlations. The",
      "quoted prices have two to four decimal places and change little",
      "from one day to the next."
    ),
    data = "qrmdata: EUR_USD, GBP_USD, CHF_USD, CAD_USD, CNY_USD, EURSTOXX, OIL_Brent, GOLD and SP500.",
    packages = c("qrmdata", "xts", "zoo"),
    downloads = character(),
    code = quote({
      series <- c("EUR_USD", "GBP_USD", "CHF_USD", "CAD_USD", "CNY_USD", "EURSTOXX", "OIL_Brent", "GOLD", "SP500")
      for (name in series)
        load(system.file("data", paste0(name, ".rda"), package = "qrmdata"))

      rates <- xts::merge.xts(EUR_USD, GBP_USD, CHF_USD, CAD_USD, CNY_USD)["2000/2015"]
      rates <- zoo::na.locf(rates)
      index_level <- EURSTOXX
      oil <- OIL_Brent
      gold <- GOLD
      sp500 <- SP500["1990/"]

      returns <- diff(log(rates))[-1, ]
      monthly <- xts::apply.monthly(rates, colMeans)
      volatility <- zoo::rollapply(returns, 21, sd, fill = NA, align = "right") * sqrt(252)
      correlation <- cor(returns)
      rm(list = c(series, "series", "name"))
    })
  ),

  transit_ridership = list(
    description = paste(
      "Daily entries at Chicago rail stations from 2001 to 2016, in",
      "thousands and nearly all to three decimal places, with the weather",
      "and games of each day: the table, its station and weather columns,",
      "weekly totals and weekday means. A weekend day has about a quarter",
      "of a weekday's entries, and 3% of weekdays under half the usual."
    ),
    data = "modeldata::Chicago.",
    packages = c("dplyr", "modeldata"),
    downloads = character(),
    code = quote({
      rides <- modeldata::Chicago
      stations <- rides[, 2:21]
      weather <- rides[, c("date", "temp_min", "temp", "temp_max", "dew", "humidity", "pressure", "wind", "gust", "percip")]
      weekly <- rides |>
        dplyr::mutate(week = as.Date(cut(date, "week"))) |>
        dplyr::summarise(dplyr::across(Austin:California, sum), .by = week)
      by_weekday <- rides |>
        dplyr::mutate(weekday = weekdays(date)) |>
        dplyr::summarise(ridership = mean(ridership), .by = weekday)
    })
  ),

  livestock = list(
    description = paste(
      "Monthly counts of animals slaughtered in Australia by kind and state",
      "from 1972 to 2018, as published: all but 1% are exact multiples of",
      "100. The tsibble, a plain table of it, monthly totals by kind and by",
      "state, and yearly totals."
    ),
    data = "tsibbledata::aus_livestock.",
    packages = c("dplyr", "tidyr", "tsibble", "tsibbledata"),
    downloads = character(),
    code = quote({
      livestock <- tsibbledata::aus_livestock
      slaughter <- tsibble::as_tibble(livestock)
      by_animal <- slaughter |>
        dplyr::summarise(Count = sum(Count), .by = c(Month, Animal)) |>
        tidyr::pivot_wider(names_from = Animal, values_from = Count)
      by_state <- slaughter |>
        dplyr::summarise(Count = sum(Count), .by = c(Month, State)) |>
        tidyr::pivot_wider(names_from = State, values_from = Count)
      yearly <- slaughter |>
        dplyr::mutate(Year = as.integer(format(as.Date(Month), "%Y"))) |>
        dplyr::summarise(Count = sum(Count), .by = c(Year, Animal, State))
    })
  )
)
