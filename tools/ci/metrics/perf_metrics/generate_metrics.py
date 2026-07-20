#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""
ESP-IDF Performance Metrics Generator

Runs once in the `performance-metrics` deploy job after all target test jobs
have finished. It reads the performance metrics recorded by the `log_performance`
pytest fixture from the target tests' JUnit reports and writes metrics.json next
to schema.yaml, ready for `esp-metrics-cli upload`.

Every recorded metric is published; a test opts out with
`log_performance(..., publish=False)`. Metric names must match
METRIC_NAME_PATTERN, so that a value accidentally formatted into a name does
not create a new series on every run.

This step does not need a build environment or test hardware.
"""

import argparse
import json
import os
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))  # tools/ci
from idf_pytest.constants import PERF_METRIC_PROPERTY_PREFIX  # noqa: E402

# Lowercase identifier, e.g. `startup_time` or `tcp_rx_throughput`
METRIC_NAME_PATTERN = re.compile(r'[a-z][a-z0-9_]*')


def find_junit_reports(root_dir: Path) -> list[Path]:
    """Find target-test JUnit reports downloaded from S3."""
    return sorted(root_dir.rglob('XUNIT_RESULT_*.xml'))


# Fields identifying one series in the database; only one value per key is published per run
METRIC_KEY_FIELDS = ('app', 'target', 'config', 'test_case', 'metric')


def add_test_case(metrics: dict[tuple[str, ...], dict[str, Any]], test_case: ET.Element) -> None:
    """Extract the performance metrics recorded by one JUnit test case.

    If the same metric is recorded more than once (logged twice by a test, or the
    same case present in several reports), the first value is kept.
    """
    properties = test_case.find('properties')
    if properties is None:
        return

    for prop in properties.findall('property'):
        name = prop.get('name', '')
        if not name.startswith(PERF_METRIC_PROPERTY_PREFIX):
            continue

        metric_name = name[len(PERF_METRIC_PROPERTY_PREFIX) :]
        if not METRIC_NAME_PATTERN.fullmatch(metric_name):
            print(
                f'Warning: skipping metric with invalid name {metric_name!r} (must match {METRIC_NAME_PATTERN.pattern})'
            )
            continue

        try:
            recorded = json.loads(prop.get('value', ''))
            metric = {
                'app': str(recorded['app']),
                'target': str(recorded['target']),
                'config': str(recorded['config']),
                'test_case': test_case.get('name', ''),
                'metric': metric_name,
                'value': float(recorded['value']),
                'unit': str(recorded.get('unit', '')),
            }
        except (KeyError, TypeError, ValueError) as e:
            print(f'Warning: skipping malformed metric {name}={prop.get("value", "")!r}: {e}')
            continue

        key = tuple(str(metric[field]) for field in METRIC_KEY_FIELDS)
        if key in metrics:
            print(
                f'Warning: duplicate metric {dict(zip(METRIC_KEY_FIELDS, key))}: '
                f'keeping {metrics[key]["value"]}, dropping {metric["value"]}'
            )
            continue

        metrics[key] = metric


def aggregate_junit_reports(reports: list[Path]) -> dict[str, Any]:
    """Extract JUnit reports into the esp-metrics document structure (see schema.yaml)."""
    metrics: dict[tuple[str, ...], dict[str, Any]] = {}

    for report in reports:
        try:
            root = ET.parse(report).getroot()
        except (OSError, ET.ParseError) as e:
            print(f'Warning: skipping unreadable JUnit report {report}: {e}')
            continue

        for test_case in root.iter('testcase'):
            add_test_case(metrics, test_case)

    return {'performance': {'data': list(metrics.values())}}


def main() -> None:
    """CLI to extract performance metrics from JUnit reports."""
    parser = argparse.ArgumentParser(description='Extract performance metrics from JUnit reports')
    parser.add_argument(
        '--root',
        default=os.environ.get('IDF_PATH', os.getcwd()),
        help='Root directory to search for XUNIT_RESULT_*.xml reports (default: IDF_PATH or cwd)',
    )
    parser.add_argument(
        '--output',
        default='metrics.json',
        help='Output metrics file (default: metrics.json, next to schema.yaml)',
    )
    args = parser.parse_args()

    root_dir = Path(args.root)
    print(f'Searching for JUnit reports under {root_dir}...')

    reports = find_junit_reports(root_dir)
    print(f'Found {len(reports)} JUnit report(s)')

    metrics = aggregate_junit_reports(reports)

    output_file = Path(args.output)
    output_file.write_text(json.dumps(metrics, indent=2))

    count = len(metrics['performance']['data'])
    print(f'\n✓ Aggregated {count} performance metric(s) into {output_file}')
    if not count:
        # Nothing to upload; keep the (empty) file so the upload step is a no-op.
        print('Note: no metrics collected - no test recorded a log_performance() value')


if __name__ == '__main__':
    main()
