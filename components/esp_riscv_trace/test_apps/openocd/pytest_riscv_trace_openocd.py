# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: CC0-1.0
import hashlib
import os
import struct
import time
import typing
from collections.abc import Iterator
from dataclasses import dataclass

import pytest
from pytest_embedded_idf import IdfDut
from pytest_embedded_idf.utils import idf_parametrize
from pytest_embedded_idf.utils import soc_filtered_targets

if typing.TYPE_CHECKING:
    from conftest import OpenOCD


FLASH_PORT = '/dev/serial_ports/ttyUSB-esp32'
TRACE_TARGETS = soc_filtered_targets('SOC_RISCV_TRACE_SUPPORTED == 1')
READY = 'riscv_trace_ocd: ready'
LOG_TIMEOUT_S = 10
WRAP_WAIT_S = 1
STREAM_CAPTURE_S = 5
# The branchy workload fills both banks of a core within milliseconds
BACKPRESSURE_WAIT_MS = 1000
COHERENCE_BANKS = 20
COHERENCE_TIMEOUT_S = 120
# The branchy workload fills many banks in this time if the encoder runs
TAG_CLEAR_SETTLE_S = 0.5

# .esptrace v1 and v2 layout, mirrors esp_riscv_trace_file.c in openocd-esp32
ESPT_MAGIC = b'ESPT'
ESPT_VERSION = 1
ESPT_STREAM_VERSION = 2
ESPT_HDR = struct.Struct('<4sHH')
ESPT_HDR_SIZE = 100
ESPT_OFF_SNAPSHOT = 8
RVTS_DESC_SIZE = 32
RVTS_PARAMS_SIZE = 28
ESPT_OFF_SHA256 = ESPT_OFF_SNAPSHOT + RVTS_DESC_SIZE + RVTS_PARAMS_SIZE
SHA256_SIZE = 32
REC_HDR = struct.Struct('<BBHI')
REC_CORE_DESC = 1
REC_DATA = 2
REC_END = 3
REC_EPOCH = 4
REC_TERMINAL = 5
END_OK = 0
SEQ = struct.Struct('<I')
TERMINAL_HDR = struct.Struct('<II')
TERMINAL_CORE = struct.Struct('<BBBxI')
TERMINAL_STOP = 0
TERMINAL_PANIC = 1

# RVOC layout and values, mirrors esp_riscv_trace_ocd.h
RVOC_ABI = 2
RVOC_HDR_SIZE = 20
RVOC_OFF_TAG = 6
RVOC_CORE = struct.Struct('<9I4B')
RVOC_OFF_ACK_SEQ = 32
RVOC_INFO_ADDR = f'(RVOC) ABI {RVOC_ABI} @ '
RVOC_BANK_COUNT = 2
RVOC_STATE_STREAMING = 1
RVOC_STATE_STOPPED = 3
RVOC_ERR_NONE = 0
WORD_SIZE = 4

# RVTS root and core descriptor fields, mirrors esp_riscv_trace_snapshot.h
RVTS_OFF_CAPTURE_REASON = 29
RVTS_CORE_DESC_SIZE = 36
RVTS_CORE_DESC = struct.Struct('<IIIIII' + 'B' * 12)
RVTS_STATE_STOPPED = 3
RVTS_STATE_FROZEN = 4
RVTS_MEMORY_MODE_LOOP = 2
RVTS_REASON_EXPLICIT_STOP = 1
RVTS_REASON_PANIC = 2

TestFunc = typing.TypeVar('TestFunc', bound=typing.Callable[..., None])


def trace_ocd_test(config: str) -> typing.Callable[[TestFunc], TestFunc]:
    """Applies the marker and the parameters of every test in this file."""

    def decorate(test: TestFunc) -> TestFunc:
        test = idf_parametrize('port', [FLASH_PORT], indirect=['port'])(test)
        test = idf_parametrize('target', TRACE_TARGETS, indirect=['target'])(test)
        test = idf_parametrize('config', [config], indirect=['config'])(test)
        # TODO remove once the OpenOCD release with RVOC ABI 2 is in tools.json
        test = pytest.mark.disable_test(
            targets=TRACE_TARGETS, reason='needs an OpenOCD release with RISC-V trace streaming'
        )(test)
        return typing.cast(TestFunc, pytest.mark.usb_serial_jtag(test))

    return decorate


def read_records(path: str, version: int) -> tuple[bytes, list[tuple[int, int, bytes]]]:
    """Returns the file header and the (type, core, payload) records of an .esptrace file."""
    with open(path, 'rb') as f:
        blob = f.read()
    header = ESPT_HDR.unpack_from(blob)
    assert header == (ESPT_MAGIC, version, ESPT_HDR_SIZE), f'{path}: header {header}'
    records = []
    pos = ESPT_HDR_SIZE
    while pos < len(blob):
        rec_type, core, _flags, length = REC_HDR.unpack_from(blob, pos)
        payload = blob[pos + REC_HDR.size : pos + REC_HDR.size + length]
        assert len(payload) == length, f'{path}: truncated record at {pos}'
        records.append((rec_type, core, payload))
        pos += REC_HDR.size + length
    return blob[:ESPT_HDR_SIZE], records


def check_elf_sha(dut: IdfDut, path: str, header: bytes) -> None:
    with open(dut.app.elf_file, 'rb') as elf:
        sha256 = hashlib.sha256(elf.read()).digest()
    assert header[ESPT_OFF_SHA256 : ESPT_OFF_SHA256 + SHA256_SIZE] == sha256, f'{path}: app ELF SHA-256 mismatch'


@dataclass
class TraceCore:
    core_id: int
    state: int
    memory_mode: int
    capacity: int
    head_offset: int
    head_valid: int
    fifo_empty: int
    desc: bytes
    data: bytes = b''


@dataclass
class TraceFile:
    capture_reason: int
    cores: dict[int, TraceCore]
    end_status: int | None


def read_esptrace(dut: IdfDut, path: str) -> TraceFile:
    header, records = read_records(path, ESPT_VERSION)
    check_elf_sha(dut, path, header)
    trace = TraceFile(header[ESPT_OFF_SNAPSHOT + RVTS_OFF_CAPTURE_REASON], {}, None)
    for rec_type, core, payload in records:
        if rec_type == REC_CORE_DESC:
            assert len(payload) == RVTS_CORE_DESC_SIZE, f'{path}: core descriptor size {len(payload)}'
            fields = RVTS_CORE_DESC.unpack(payload)
            capacity, head_offset = fields[1:3]
            core_id, state, memory_mode = fields[6:9]
            head_valid, fifo_empty = fields[13:15]
            trace.cores[core] = TraceCore(
                core_id, state, memory_mode, capacity, head_offset, head_valid, fifo_empty, payload
            )
        elif rec_type == REC_DATA:
            trace.cores[core].data = payload
        elif rec_type == REC_END:
            trace.end_status = struct.unpack('<I', payload)[0]
    return trace


@dataclass
class StreamFile:
    epochs: dict[int, list[tuple[int, bytes]]]
    capacity: dict[int, int]
    terminal: tuple[int, list[tuple[int, int, int, int]]] | None


def read_stream(dut: IdfDut, path: str) -> StreamFile:
    """Reads an .esptrace v2 stream file into its epochs as (seq, bank data) per core and its TERMINAL record."""
    header, records = read_records(path, ESPT_STREAM_VERSION)
    check_elf_sha(dut, path, header)
    stream = StreamFile(epochs={}, capacity={}, terminal=None)
    for rec_type, core, payload in records:
        assert stream.terminal is None, f'{path}: record after TERMINAL'
        if rec_type == REC_CORE_DESC:
            stream.capacity[core] = RVTS_CORE_DESC.unpack(payload)[1]
            stream.epochs[core] = []
        elif rec_type == REC_EPOCH:
            stream.epochs[core].append((SEQ.unpack_from(payload)[0], payload[SEQ.size :]))
        elif rec_type == REC_TERMINAL:
            status, count = TERMINAL_HDR.unpack_from(payload)
            entries = list(TERMINAL_CORE.iter_unpack(payload[TERMINAL_HDR.size :]))
            assert len(entries) == count, f'{path}: TERMINAL count {count}'
            stream.terminal = (status, entries)
        else:
            raise AssertionError(f'{path}: unknown stream record type {rec_type}')
    return stream


def full_bank_len(capacity: int) -> int:
    """Returns the length of a full stream bank, which leaves out the last word the encoder overwrites."""
    return capacity // RVOC_BANK_COUNT // WORD_SIZE * WORD_SIZE - WORD_SIZE


def check_stream_file(dut: IdfDut, path: str, cores: list[int], status: int = TERMINAL_STOP) -> StreamFile:
    stream = read_stream(dut, path)
    assert sorted(stream.epochs) == cores, path
    assert stream.terminal is not None, f'{path}: no TERMINAL record'
    end_status, entries = stream.terminal
    assert end_status == status, path
    assert [entry[0] for entry in entries] == cores, path
    for core, state, error, last_seq in entries:
        name = f'{path} core {core}'
        epochs = stream.epochs[core]
        seqs = [seq for seq, _ in epochs]
        assert seqs == list(range(1, len(seqs) + 1)), name
        assert (state, error) == (RVOC_STATE_STOPPED, RVOC_ERR_NONE), name
        assert seqs and last_seq == seqs[-1], name
        # A bank switch publishes a full bank. Stop or a panic publishes the bank in use, which can be partial.
        full = full_bank_len(stream.capacity[core])
        for seq, data in epochs[:-1]:
            assert len(data) == full and any(data), f'{name}: epoch {seq} holds {len(data)} bytes'
        tail = len(epochs[-1][1])
        assert tail <= full and tail % WORD_SIZE == 0, f'{name}: last epoch holds {tail} bytes'
    return stream


def check_trace_file(dut: IdfDut, path: str, state: int, reason: int, cores: list[int]) -> TraceFile:
    trace = read_esptrace(dut, path)
    assert trace.capture_reason == reason, f'{path}: capture reason {trace.capture_reason}'
    assert trace.end_status == END_OK, f'{path}: END status {trace.end_status}'
    assert sorted(trace.cores) == cores, f'{path}: cores {sorted(trace.cores)}'
    for core in cores:
        c = trace.cores[core]
        assert c.core_id == core
        assert c.state == state, f'{path} core {core}: state {c.state}'
        assert c.memory_mode == RVTS_MEMORY_MODE_LOOP, f'{path} core {core}: memory mode {c.memory_mode}'
        assert c.head_valid and c.fifo_empty, f'{path} core {core}: head_valid {c.head_valid} fifo_empty {c.fifo_empty}'
        assert len(c.data) == c.capacity, f'{path} core {core}: {len(c.data)} data bytes, capacity {c.capacity}'
        # Start clears the buffer, so data after the head means the loop buffer wrapped
        wrapped = c.head_offset == c.capacity or any(c.data[c.head_offset :])
        assert wrapped, f'{path} core {core}: buffer did not wrap'
    return trace


@dataclass
class RvocCore:
    bank_addr: tuple[int, ...]
    bank_len: tuple[int, ...]
    bank_seq: tuple[int, ...]
    seq: int
    ack_seq: int
    state: int
    error: int


def parse_word_reply(reply: str, count: int) -> bytes:
    for line in reversed(reply.splitlines()):
        words = line.split()
        if len(words) == count and all(word.startswith('0x') for word in words):
            return struct.pack(f'<{count}I', *(int(word, 16) for word in words))
    raise AssertionError(f'Expected {count} memory words in OpenOCD reply:\n{reply}')


def ocd_read_words(ocd: 'OpenOCD', addr: int, count: int) -> bytes:
    if count == 0:
        return b''
    return parse_word_reply(ocd.write_cmd(f'read_memory 0x{addr:x} 32 {count}'), count)


def rvoc_core_offset(core: int) -> int:
    return RVOC_HDR_SIZE + core * RVOC_CORE.size


def rvoc_words(cores: list[int]) -> int:
    return rvoc_core_offset(max(cores) + 1) // WORD_SIZE


def ocd_rvoc_addr(ocd: 'OpenOCD') -> int:
    info = ocd.write_cmd('esp riscv_trace info', RVOC_INFO_ADDR)
    return int(info.split(RVOC_INFO_ADDR)[1].split(',')[0], 16)


def parse_rvoc(blob: bytes, cores: list[int]) -> dict[int, RvocCore]:
    entries = {}
    for core in cores:
        f = RVOC_CORE.unpack_from(blob, rvoc_core_offset(core))
        entries[core] = RvocCore(f[0:2], f[3:5], f[5:7], f[7], f[8], f[10], f[11])
    return entries


def ocd_read_rvoc(ocd: 'OpenOCD', addr: int, cores: list[int]) -> dict[int, RvocCore]:
    return parse_rvoc(ocd_read_words(ocd, addr, rvoc_words(cores)), cores)


def ocd_wait_rvoc(
    ocd: 'OpenOCD', addr: int, cores: list[int], done: typing.Callable[[RvocCore], bool], what: str
) -> dict[int, RvocCore]:
    """Reads the RVOC entries of cores until done holds for every one of them."""
    end = time.time() + LOG_TIMEOUT_S
    while True:
        entries = ocd_read_rvoc(ocd, addr, cores)
        if all(done(entry) for entry in entries.values()):
            return entries
        assert time.time() < end, f'{what}: {entries}'
        time.sleep(0.2)


def ocd_read_bank(ocd: 'OpenOCD', entry: RvocCore, bank: int) -> bytes:
    return ocd_read_words(ocd, entry.bank_addr[bank], entry.bank_len[bank] // WORD_SIZE)


def check_final_banks(ocd: 'OpenOCD', addr: int, stream: StreamFile, cores: list[int], path: str) -> None:
    """Checks that the last epoch of each bank holds the data still in that bank of the stopped target."""
    for core, entry in ocd_read_rvoc(ocd, addr, cores).items():
        epochs = dict(stream.epochs[core])
        assert entry.seq == stream.epochs[core][-1][0], f'{path} core {core}: last epoch, RVOC {entry}'
        for bank, seq in enumerate(entry.bank_seq):
            # The stream did not reach this bank
            if seq == 0:
                continue
            data = ocd_read_bank(ocd, entry, bank)
            assert epochs[seq] == data, f'{path} core {core}: epoch {seq} differs from bank {bank}'


def ocd_stop_held_stream(ocd: 'OpenOCD', addr: int, cores: list[int]) -> dict[int, RvocCore]:
    """Stops a stream after OpenOCD read no bank for BACKPRESSURE_WAIT_MS, and returns the RVOC entries read right
    before the stop."""
    words = rvoc_words(cores)
    # A busy sleep holds off the stream poll. OpenOCD still runs a due poll before each command, so the read and
    # the stop each follow a poll that reads the full banks.
    cmd = (
        f'sleep {BACKPRESSURE_WAIT_MS} busy; set rvoc [read_memory 0x{addr:x} 32 {words}]; '
        'esp riscv_trace stop; set rvoc'
    )
    reply = ocd.write_cmd(cmd, timeout=BACKPRESSURE_WAIT_MS // 1000 + LOG_TIMEOUT_S)
    return parse_rvoc(parse_word_reply(reply, words), cores)


def traced_cores(dut: IdfDut) -> list[int]:
    mask = int(dut.app.sdkconfig.get('ESP_RISCV_TRACE_CORE_MASK'))
    return [core for core in range(mask.bit_length()) if mask & (1 << core)]


def core_mask(cores: list[int]) -> int:
    return sum(1 << core for core in cores)


def ocd_log_mark(ocd: 'OpenOCD') -> int:
    return os.path.getsize(ocd.log_file)


def ocd_log_wait(ocd: 'OpenOCD', text: str, since: int, timeout: float = LOG_TIMEOUT_S) -> str:
    """Waits for text in the OpenOCD log written after the since offset and returns that part of the log."""
    end = time.time() + timeout
    while True:
        with open(ocd.log_file, encoding='utf-8', errors='ignore') as f:
            f.seek(since)
            log = f.read()
        if text in log:
            return log
        assert time.time() < end, f'"{text}" not in {ocd.log_file} within {timeout} s:\n{log}'
        ocd.consume_output(0.2)


def ocd_cmd_wait_log(ocd: 'OpenOCD', cmd: str, text: str) -> None:
    """Runs cmd and waits for text in the OpenOCD log written after it."""
    since = ocd_log_mark(ocd)
    ocd.write_cmd(cmd)
    ocd_log_wait(ocd, text, since)


def ocd_wait_reply(ocd: 'OpenOCD', cmd: str, text: str, timeout: float = LOG_TIMEOUT_S) -> str:
    """Repeats cmd until its reply contains text and returns that reply."""
    end = time.time() + timeout
    while True:
        out: str = ocd.write_cmd(cmd)
        if text in out:
            return out
        assert time.time() < end, f'"{text}" not in reply to "{cmd}" within {timeout} s:\n{out}'
        time.sleep(0.2)


def ocd_wait_panic(ocd: 'OpenOCD', cores: list[int]) -> None:
    # The early-break handler finalizes the snapshot right before the debugger halt
    info = ocd_wait_reply(ocd, 'esp riscv_trace info', 'frozen by panic')
    assert info.count('frozen by panic') == len(cores) and 'capture reason panic' in info, info


def trigger_panic(dut: IdfDut) -> None:
    dut.write('panic')
    dut.expect_exact('Setting breakpoint at 0x', timeout=LOG_TIMEOUT_S)


def set_workload(dut: IdfDut, workload: str) -> None:
    dut.write(workload)
    dut.expect_exact(f'workload: {workload}', timeout=LOG_TIMEOUT_S)


def start_openocd_session(ocd: 'OpenOCD', dut: IdfDut) -> None:
    ocd.write_cmd('reset run')
    dut.expect_exact(READY, timeout=LOG_TIMEOUT_S)


def start_app_stream(ocd: 'OpenOCD', dut: IdfDut, workload: str, cores: list[int]) -> None:
    """Starts a stream from the app without an OpenOCD session, so the test acks the banks itself."""
    # The halt disables the watchdogs, since a core waiting for the host has interrupts masked
    ocd.write_cmd('halt')
    ocd.write_cmd('resume')
    set_workload(dut, workload)
    # The reply can wait for the first ack, so it is not awaited
    dut.write(f'stream_start 0x{core_mask(cores):x}')


@pytest.fixture
def ocd(openocd_dut: 'OpenOCD', dut: IdfDut) -> Iterator['OpenOCD']:
    time.sleep(1)  # Wait for the USJ port to be ready
    dut.expect_exact(READY, timeout=LOG_TIMEOUT_S)
    with openocd_dut.run() as session:
        start_openocd_session(session, dut)
        yield session


@trace_ocd_test('ocd')
def test_riscv_trace_openocd_start_stop(ocd: 'OpenOCD', dut: IdfDut) -> None:
    cores = traced_cores(dut)
    mask = core_mask(cores)
    stop_file = os.path.join(dut.logdir, 'stop.esptrace')

    info = ocd.write_cmd('esp riscv_trace info', f'(RVOC) ABI {RVOC_ABI}')
    assert '(RVTS) ABI 1.0' in info and 'start/stop available' in info, info

    # Loop capture until the stop command
    ocd.write_cmd(f'esp riscv_trace start loop {stop_file}', f'loop capture started on cores 0x{mask:x}')
    info = ocd.write_cmd('esp riscv_trace info')
    assert 'state looping' in info, info
    dut.write('api_start')
    dut.expect_exact('api_start: ESP_ERR_INVALID_STATE', timeout=LOG_TIMEOUT_S)

    ocd.consume_output(WRAP_WAIT_S)
    ocd_cmd_wait_log(ocd, 'esp riscv_trace stop', f'Wrote cores 0x{mask:x}')
    check_trace_file(dut, stop_file, RVTS_STATE_STOPPED, RVTS_REASON_EXPLICIT_STOP, cores)

    # The encoder stays stopped after an OpenOCD stop
    dut.write('status')
    for core in cores:
        dut.expect_exact(f'status: core {core} err ESP_OK work 0', timeout=LOG_TIMEOUT_S)

    # The app can start the encoder again
    dut.write('api_start')
    dut.expect_exact('api_start: ESP_OK', timeout=LOG_TIMEOUT_S)
    dut.write('status')
    dut.expect(r'status: core 0 err ESP_OK work [12]', timeout=LOG_TIMEOUT_S)


@trace_ocd_test('ocd')
def test_riscv_trace_openocd_panic(ocd: 'OpenOCD', dut: IdfDut) -> None:
    cores = traced_cores(dut)
    mask = core_mask(cores)
    stop_file, after_reset_file = (
        os.path.join(dut.logdir, name) for name in ('panic_stop.esptrace', 'after_reset.esptrace')
    )

    # Panic during a capture that waits for the stop command
    ocd.write_cmd(f'esp riscv_trace start loop {stop_file}', f'loop capture started on cores 0x{mask:x}')
    ocd.consume_output(WRAP_WAIT_S)
    trigger_panic(dut)
    ocd_wait_panic(ocd, cores)
    ocd_cmd_wait_log(ocd, 'esp riscv_trace stop', f'Wrote cores 0x{mask:x}')
    check_trace_file(dut, stop_file, RVTS_STATE_FROZEN, RVTS_REASON_PANIC, cores)
    # The stop after the panic released the session before any reset
    info = ocd.write_cmd('esp riscv_trace info')
    assert 'OpenOCD capture' not in info, info

    # A new capture works after a reset
    start_openocd_session(ocd, dut)
    ocd.write_cmd(f'esp riscv_trace start loop {after_reset_file}', f'loop capture started on cores 0x{mask:x}')
    ocd.consume_output(WRAP_WAIT_S)
    ocd_cmd_wait_log(ocd, 'esp riscv_trace stop', f'Wrote cores 0x{mask:x}')
    check_trace_file(dut, after_reset_file, RVTS_STATE_STOPPED, RVTS_REASON_EXPLICIT_STOP, cores)


@trace_ocd_test('ocd_autostart')
def test_riscv_trace_openocd_autostart_panic(ocd: 'OpenOCD', dut: IdfDut) -> None:
    cores = traced_cores(dut)
    mask = core_mask(cores)
    dump_file = os.path.join(dut.logdir, 'autostart.esptrace')

    # Autostart owns the encoder, so OpenOCD can only read
    info = ocd.write_cmd('esp riscv_trace info', 'start/stop disabled in firmware')
    assert info.count(', capturing,') == len(cores), info

    # A panic stops the autostart capture, and dump reads it without core dump
    ocd.consume_output(WRAP_WAIT_S)
    trigger_panic(dut)
    ocd_wait_panic(ocd, cores)
    ocd_cmd_wait_log(ocd, f'esp riscv_trace dump {dump_file}', f'Wrote cores 0x{mask:x}')
    check_trace_file(dut, dump_file, RVTS_STATE_FROZEN, RVTS_REASON_PANIC, cores)


@trace_ocd_test('ocd')
def test_riscv_trace_openocd_stream(ocd: 'OpenOCD', dut: IdfDut) -> None:
    cores = traced_cores(dut)
    mask = core_mask(cores)
    rvoc = ocd_rvoc_addr(ocd)

    # The idle workload keeps up with OpenOCD, so the stop publishes the bank in use, which is never full
    path = os.path.join(dut.logdir, 'idle.esptrace')
    set_workload(dut, 'idle')
    ocd.write_cmd(f'esp riscv_trace start stream {path}', f'stream capture started on cores 0x{mask:x}')
    info = ocd.write_cmd('esp riscv_trace info')
    assert info.count('state streaming') == len(cores), info
    ocd.consume_output(STREAM_CAPTURE_S)
    ocd_cmd_wait_log(ocd, 'esp riscv_trace stop', 'ended (stop command)')
    stream = check_stream_file(dut, path, cores)
    check_final_banks(ocd, rvoc, stream, cores, path)
    for core in cores:
        # The bank is empty only if the core switched banks between the tag clear and the stop
        seq, data = stream.epochs[core][-1]
        assert len(data) < full_bank_len(stream.capacity[core]), f'{path} core {core}: last epoch {seq} is full'

    # The branchy workload fills a bank faster than OpenOCD reads one, so a core waits after each poll and stop
    # adds no bank
    set_workload(dut, 'branchy')
    path = os.path.join(dut.logdir, 'held.esptrace')
    ocd.write_cmd(f'esp riscv_trace start stream {path}', f'stream capture started on cores 0x{mask:x}')
    mark = ocd_log_mark(ocd)
    held = ocd_stop_held_stream(ocd, rvoc, cores)
    ocd_log_wait(ocd, 'ended (stop command)', mark)
    stream = check_stream_file(dut, path, cores)
    check_final_banks(ocd, rvoc, stream, cores, path)
    for core, entry in held.items():
        waiting = entry.state == RVOC_STATE_STREAMING and entry.seq - entry.ack_seq == RVOC_BANK_COUNT
        assert waiting, f'core {core} did not wait for OpenOCD: {entry}'
        seq, data = stream.epochs[core][-1]
        assert seq >= entry.seq and len(data) == full_bank_len(stream.capacity[core]), (
            f'{path} core {core}: last epoch {seq} holds {len(data)} bytes, RVOC before stop {entry}'
        )


@trace_ocd_test('ocd')
def test_riscv_trace_openocd_stream_panic(ocd: 'OpenOCD', dut: IdfDut) -> None:
    if 0 not in traced_cores(dut):
        pytest.skip('core 0 runs the panic command and is not traced')
    path = os.path.join(dut.logdir, 'stream_panic.esptrace')
    rvoc = ocd_rvoc_addr(ocd)

    # Core 0 runs the panic command, so it is filling a bank at the panic and not waiting for OpenOCD
    set_workload(dut, 'idle')
    ocd.write_cmd(f'esp riscv_trace start stream {path} -cores 0x1', 'stream capture started on cores 0x1')
    ocd.consume_output(STREAM_CAPTURE_S)
    mark = ocd_log_mark(ocd)
    trigger_panic(dut)
    ocd_log_wait(ocd, 'ended (panic)', mark)
    ocd_wait_panic(ocd, [0])

    # The panic published the bank in use before the debugger halt
    stream = check_stream_file(dut, path, [0], TERMINAL_PANIC)
    check_final_banks(ocd, rvoc, stream, [0], path)


@trace_ocd_test('ocd')
def test_riscv_trace_openocd_stream_panic_waiting(ocd: 'OpenOCD', dut: IdfDut) -> None:
    waiting = 1
    if waiting not in traced_cores(dut):
        pytest.skip('needs core 1 traced, to wait while core 0 runs the panic command')
    rvoc = ocd_rvoc_addr(ocd)

    # The test reads no bank, so core 1 fills both banks and waits. Core 0 does not stream.
    start_app_stream(ocd, dut, 'branchy', [waiting])
    held = ocd_wait_rvoc(ocd, rvoc, [waiting], lambda e: e.seq == RVOC_BANK_COUNT, 'core 1 banks')[waiting]
    banks = [ocd_read_bank(ocd, held, bank) for bank in range(RVOC_BANK_COUNT)]
    trigger_panic(dut)
    ocd_wait_reply(ocd, 'esp riscv_trace info', 'frozen by panic')

    # The panic ends the stream without a new bank, and both banks the host has not read stay as they were
    after = ocd_read_rvoc(ocd, rvoc, [waiting])[waiting]
    assert (after.state, after.error) == (RVOC_STATE_STOPPED, RVOC_ERR_NONE), after
    assert (after.seq, after.bank_seq, after.bank_len) == (held.seq, held.bank_seq, held.bank_len), f'{held} {after}'
    assert [ocd_read_bank(ocd, after, bank) for bank in range(RVOC_BANK_COUNT)] == banks, 'a bank changed at panic'


@trace_ocd_test('ocd')
def test_riscv_trace_openocd_stream_coherence(ocd: 'OpenOCD', dut: IdfDut) -> None:
    cores = traced_cores(dut)
    rvoc = ocd_rvoc_addr(ocd)
    start_app_stream(ocd, dut, 'idle', cores)
    ocd_wait_rvoc(ocd, rvoc, cores, lambda e: e.state == RVOC_STATE_STREAMING, 'stream_start')

    acked = dict.fromkeys(cores, 0)
    end = time.time() + COHERENCE_TIMEOUT_S
    # The idle workload fills the other bank slowly, the branchy one fills it at once
    for workload in ('idle', 'branchy'):
        if workload == 'branchy':
            # The reply can wait for the next ack, so it is not awaited
            dut.write(workload)
        goal = {core: acked[core] + COHERENCE_BANKS for core in cores}
        while any(acked[core] < goal[core] for core in cores):
            assert time.time() < end, f'{workload}: banks {acked} of {goal}'
            seen = ocd_read_rvoc(ocd, rvoc, cores)
            ready = [core for core in cores if seen[core].seq > acked[core]]
            if not ready:
                continue
            # Read the bank metadata after observing its publication sequence
            running = {}
            for core, entry in ocd_read_rvoc(ocd, rvoc, ready).items():
                seq = acked[core] + 1
                assert seq in entry.bank_seq, f'core {core} missing published bank {seq}: {entry}'
                bank = entry.bank_seq.index(seq)
                running[core] = (bank, entry.bank_len[bank], ocd_read_bank(ocd, entry, bank))
            ocd.write_cmd('halt')
            halted = ocd_read_rvoc(ocd, rvoc, cores)
            for core, (bank, length, data) in running.items():
                now = halted[core]
                published = (now.state, now.error, now.bank_seq[bank], now.bank_len[bank])
                assert published == (RVOC_STATE_STREAMING, RVOC_ERR_NONE, acked[core] + 1, length), (
                    f'core {core}: {now}'
                )
                assert any(data) and ocd_read_bank(ocd, now, bank) == data, f'core {core}: bank {bank} changed'
            ocd.write_cmd('resume')
            # The ack lands while the firmware writes the fields next to ack_seq
            for core in running:
                acked[core] += 1
                ack_addr = rvoc + rvoc_core_offset(core) + RVOC_OFF_ACK_SEQ
                ocd.write_cmd(f'mww 0x{ack_addr:x} {acked[core]}')

    dut.expect_exact('stream_start: ESP_OK', timeout=LOG_TIMEOUT_S)
    # Tag 0 ends the stream. A waiting core leaves the encoder off, and a filling core does so at its next switch.
    ocd.write_cmd(f'mwh 0x{rvoc + RVOC_OFF_TAG:x} 0')
    time.sleep(TAG_CLEAR_SETTLE_S)
    ended = ocd_read_rvoc(ocd, rvoc, cores)
    # With every bank acknowledged, a running encoder would publish more banks under the branchy workload
    for core, entry in ended.items():
        ocd.write_cmd(f'mww 0x{rvoc + rvoc_core_offset(core) + RVOC_OFF_ACK_SEQ:x} {entry.seq}')
    time.sleep(TAG_CLEAR_SETTLE_S)
    after = ocd_read_rvoc(ocd, rvoc, cores)
    for core in cores:
        assert after[core].seq == ended[core].seq, f'core {core} traced after tag 0: {ended[core]} {after[core]}'
