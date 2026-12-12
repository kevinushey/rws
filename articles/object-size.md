# Why is my saved object so large?

How much space does it take to save a linear model fitted to 32 cars? A
few kilobytes, or about eight megabytes, depending on where you called
[`lm()`](https://rdrr.io/r/stats/lm.html).

## Two fits to the same data

Suppose a function does some work with a large temporary vector and fits
a model. We’ll fit the model twice, once in the function itself and once
in a helper. We’ll define both functions in a fresh environment called
`examples` so we know exactly what else they can reach.

``` r

library(rws)

examples <- new.env(parent = globalenv())
evalq({
  fit <- function() lm(mpg ~ wt, data = mtcars)

  pipeline <- function() {
    scratch <- runif(1e6)
    list(
      inline = lm(mpg ~ wt, data = mtcars),
      helper = fit()
    )
  }
}, examples)

set.seed(1)
models <- examples$pipeline()
identical(coef(models$inline), coef(models$helper))
```

    ## [1] TRUE

To see the difference, compare what
[`object.size()`](https://rdrr.io/r/utils/object.size.html) reports with
the number of bytes rws writes. We’ll leave compression off so we can
account for the bytes directly. For a large object, you can use
[`rws_write()`](https://kevinushey.github.io/rws/reference/rws_write.md)
and [`file.size()`](https://rdrr.io/r/base/file.info.html) to make the
same measurement without holding all the serialized bytes in memory.

``` r

bytes <- function(x) length(rws_serialize(x))

rbind(
  object.size = vapply(models, object.size, numeric(1)),
  serialized = vapply(models, bytes, numeric(1))
)
```

    ##              inline helper
    ## object.size   25528  25528
    ## serialized  8003066   3059

The difference is almost exactly eight million bytes. That’s a million
doubles at eight bytes each. How did `scratch` get into the model?

## Follow the formula

An R formula carries an environment. When a variable in a formula is
missing from the data frame, R can look for it there. The fitted model
keeps that environment, even when the data frame supplied every
variable.

``` r

inline_env <- environment(formula(models$inline))
helper_env <- environment(formula(models$helper))

ls(inline_env, all.names = TRUE)
```

    ## [1] "scratch"

``` r

ls(helper_env, all.names = TRUE)
```

    ## character(0)

``` r

length(inline_env$scratch)
```

    ## [1] 1000000

The first formula was created in the call to `pipeline()`. As long as
the model is around, so is that call’s environment, including `scratch`.
[`object.size()`](https://rdrr.io/r/utils/object.size.html) doesn’t
count the contents of environments. When rws saves the model, it follows
the formula into that environment and saves its bindings too.

The second formula was created in the call to `fit()`. Its environment
is empty. Its parent is `examples`, where we defined `fit()`.

``` r

identical(parent.env(helper_env), examples)
```

    ## [1] TRUE

``` r

ls(examples)
```

    ## [1] "fit"      "pipeline"

Following that chain takes us straight from `examples` to the global
environment. We skip the call to `pipeline()` and its temporary vector.
Defining `fit()` *inside* `pipeline()` would put us back where we
started.

When saving a single object, rws records the global environment by name.
A reference to it will lead to the global environment of the session
that reads the file. Calling
[`rws_save()`](https://kevinushey.github.io/rws/reference/rws_save.md)
on the global environment explicitly saves its contents.

## Check the smaller fit

Moving the fit into a helper lets us control what the model keeps. We
can check the result by reading it back and making predictions for two
more cars.

``` r

restored <- rws_unserialize(rws_serialize(models$helper))
cars <- data.frame(wt = c(2.5, 3.5))
predict(restored, cars)
```

    ##        1        2 
    ## 23.92395 18.57948

``` r

identical(predict(restored, cars), predict(models$inline, cars))
```

    ## [1] TRUE

If your formula uses a local function, for example `mpg ~ adjust(wt)`,
the fitted model may need `adjust()` again at prediction time. Define it
in the helper or pass it in, and try the prediction in a fresh R
session. Replacing a formula’s environment by hand can leave the model
unable to find a name it needs.

## When the first call makes a function smaller

A helper can still keep its caller’s environment alive through an
unevaluated argument. Suppose we want a function that tests whether a
value exceeds the mean of a simulation.

``` r

evalq({
  above <- function(cutoff) {
    function(x) x > cutoff
  }

  simulate_test <- function() {
    draws <- runif(1e6)
    above(mean(draws))
  }
}, examples)

test <- examples$simulate_test()
ls(environment(test))
```

    ## [1] "cutoff"

``` r

bytes(test)
```

    ## [1] 8000407

Only `cutoff` appears in the list of names. R hasn’t computed the mean
yet. The binding for `cutoff` is a *promise* that holds both the
expression `mean(draws)` and the environment where R will evaluate it.
That’s the call to `simulate_test()`, with all one million draws. rws
saves the promise without evaluating it.

``` r

restored_test <- rws_unserialize(rws_serialize(test))
restored_test(c(0, 1))
```

    ## [1] FALSE  TRUE

``` r

bytes(restored_test)
```

    ## [1] 402

The first call computes the mean. R remembers the result and releases
the promise’s reference to the environment that held `draws`. Even
inspecting `environment(test)$cutoff` would have triggered the
computation. That’s why we used [`ls()`](https://rdrr.io/r/base/ls.html)
above.

If you want the mean computed before you save the function, use
[`force()`](https://rdrr.io/r/base/force.html) in the helper.

``` r

evalq({
  above <- function(cutoff) {
    force(cutoff)
    function(x) x > cutoff
  }
}, examples)

test <- examples$simulate_test()
bytes(test)
```

    ## [1] 421

Now the function is small from the start. This choice also determines
*when* the expression runs. If it reads a file or draws random numbers,
that timing can change the answer.
