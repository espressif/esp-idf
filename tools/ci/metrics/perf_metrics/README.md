# Performance Metrics

Numbers measured by target tests (startup time, throughput, binary size
savings, ...) are stored in the esp-metrics database, so they can be tracked
over time.

## Publishing a metric

Call `log_performance` in your pytest test:

```python
def test_my_feature(dut: Dut, log_performance: t.Callable[..., None]) -> None:
    log_performance('my_metric', measure_something(dut), 'ms')
```

That's all. The next CI pipeline publishes it, with no registration needed.

- The value must be a number.
- Use a fixed, lowercase name like `startup_time` or `tcp_rx_throughput`. Don't
  put measured values in the name, or every run starts a new series. Names that
  don't match `[a-z][a-z0-9_]*` are skipped.
- Each app/target/config gets its own series, so a test that runs on all
  targets gives one series per target.

To log a value without publishing it, pass `publish=False`:

```python
log_performance('my_noisy_metric', value, 'ms', publish=False)
```

## How it gets to the database

1. `log_performance` prints the value in the test log and saves it in the
   test's JUnit report.
2. Once all target tests have passed, the `performance-metrics` job
   (`.gitlab/ci/deploy.yml`) downloads the JUnit reports, collects the metrics
   with `generate_metrics.py` and uploads them with `esp-metrics-cli`.

The job runs in master pipelines (the baseline) and MR pipelines. It does not
run if any target test fails.

## Running locally

With JUnit reports (`XUNIT_RESULT_*.xml`) somewhere under a directory:

```bash
python3 generate_metrics.py --root path/to/reports  # writes metrics.json, no upload
```

## My metric is missing

- Does the test log show `[Performance][my_metric]`?
- Was it logged with `publish=False`?
- Is there a `Failed to record CI perf metric` warning in the test log, or an
  invalid name warning in the `performance-metrics` job log?
- Did all target tests in the pipeline pass?
