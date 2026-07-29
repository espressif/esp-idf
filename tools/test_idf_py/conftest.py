# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import os
import typing

import pytest
from _pytest.config import Config
from _pytest.nodes import Item


def _round_robin_reorder(items: list[Item], group_count: int) -> list[Item]:
    """Interleave ``items`` round-robin across ``group_count`` groups.

    pytest-embedded's ``--parallel-count``/``--parallel-index`` splits the collected
    item list into N *contiguous* equal-sized chunks, in whatever order ``items`` is
    in by the time its (hookwrapper) ``pytest_collection_modifyitems`` resumes after
    yielding to hooks like this one. Test files/functions vary a lot in cost, and
    pytest collects tests file-by-file, so a plain contiguous slice tends to cluster
    the expensive ones into the same shard - this is especially bad on Windows,
    where per-test overhead is higher and amplifies the imbalance (some CI shards
    finished in a few minutes while others took over half an hour for the exact
    same job). Reordering into `item[i] -> group[i % group_count]` before that
    slice runs spreads consecutive (often similarly-themed/costed) tests across
    every shard instead of concentrating them in one.
    """
    if group_count <= 1:
        return items

    groups: list[list[Item]] = [[] for _ in range(group_count)]
    for i, item in enumerate(items):
        groups[i % group_count].append(item)
    return [item for group in groups for item in group]


def pytest_collection_modifyitems(config: Config, items: list[Item]) -> None:
    items[:] = _round_robin_reorder(items, config.getoption('parallel_count', 1))


@pytest.fixture(autouse=True, scope='session')
def idf_py_terminal_env() -> typing.Generator[None, None, None]:
    """Set terminal env so idf.py subprocesses produce consistent output.

    COLUMNS=200 raises Rich's non-TTY default of 80, preventing most line wrapping.
    NO_COLOR=1 strips ANSI escape codes.
    """
    keys = ('COLUMNS', 'LINES', 'NO_COLOR', 'FORCE_COLOR', 'PY_COLORS', 'TERM')
    saved = {k: os.environ.get(k) for k in keys}
    os.environ['COLUMNS'] = '200'
    os.environ['LINES'] = '40'
    os.environ['NO_COLOR'] = '1'
    for k in ('FORCE_COLOR', 'PY_COLORS'):
        os.environ.pop(k, None)
    yield
    for k, v in saved.items():
        if v is None:
            os.environ.pop(k, None)
        else:
            os.environ[k] = v
