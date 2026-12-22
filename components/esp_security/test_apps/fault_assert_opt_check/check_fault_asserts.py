# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0

"""Post-build regression guard for ESP_FAULT_ASSERT().

ESP_FAULT_ASSERT() evaluates its condition in a separate function (a nested function in
C built with GCC, a lambda in C++) and calls it three times. Each call reloads the
condition's inputs from memory and resets the chip if the condition is false, so a
fault that skips the normal check before the assert is detected. If the condition were
evaluated inline, the compiler could replace it with a constant and the checks would
always pass.

For every test function this script checks that it calls an evaluation function at
least three times per assert, and that each evaluation function it calls contains a
reset path (a reference to ``esp_rom_software_reset_system``). The reset must directly
follow a conditional branch, with no return, jump or other call in between. Only the
last branch of the condition is checked.

On Xtensa the script checks only the number of calls and the reset path.

On RISC-V it also checks what the evaluation function reloads. A GCC nested function
reads the caller's variables through the static chain register t2. A lambda reads them
through the pointers stored in its closure, which is passed in a0. If the normal check
fully determines a variable, the caller may store the value it proved, and the
evaluations then reload a constant. The script finds the caller's stack slots that each
evaluation function reads, and fails if the caller stored a constant into one of them
before the first call. A register holds a constant after ``li``, ``lui`` or ``addi`` on
a constant, and keeps it where paths join if every path into the join sets the same
value. The script follows stack addresses through registers (for example
``addi s0,sp,N; mv t2,s0``) and through the stack, and fails if it cannot find the
stack address passed in t2 or a0, or if the evaluation function reads no stack slot of
the caller.

Before checking the ELF file, the script checks itself against short listings in this
file, some of which must pass and some of which must fail.

C code built with Clang evaluates the condition inline (no nested functions). For C
functions built with Clang, the script only checks for three reset paths in the
function itself, each directly after a conditional branch.

Usage: check_fault_asserts.py <app.elf> <objdump> <C compiler id>
"""

import os
import re
import subprocess
import sys

RESET_SYM = 'esp_rom_software_reset_system'

# Calls to the condition-evaluation functions: GCC nested functions are named
# esp_fault_assert_eval.N (RISC-V) or esp_fault_assert_eval$N (Xtensa), C++ lambdas
# are local classes whose call operator is mangled as _ZZ<enclosing function>...clEv.
EVAL_CALL_RE = re.compile(r'\b([0-9a-fA-F]+) <(esp_fault_assert_eval[.$][\w$.]*|_ZZ[\w$.]*clEv)>')

# function name -> (number of ESP_FAULT_ASSERT calls, source language)
EXPECTED = {
    'test_fa_guarded_flag': (1, 'c'),
    'test_fa_guarded_status': (1, 'c'),
    'test_fa_guarded_inverted': (1, 'c'),
    'test_fa_guarded_and': (1, 'c'),
    'test_fa_inline_helper': (1, 'c'),
    'test_fa_static_helper': (1, 'c'),
    'test_fa_compare': (1, 'c'),
    'test_fa_cpp_guarded_flag': (1, 'cpp'),
    'test_fa_cpp_inline_helper': (1, 'cpp'),
    'test_fa_cpp_member': (1, 'cpp'),
}

FUNC_RE = re.compile(r'^([0-9a-fA-F]+) <(.+)>:$')
INSN_RE = re.compile(r'^\s*([0-9a-fA-F]+):\s+(\S+)\s*(.*)$')


def parse_listing(dis: str) -> tuple:
    """Return ({name: [start addresses]}, {start address: [(address, mnemonic, operands), ...]})."""
    by_name: dict = {}
    funcs: dict = {}
    cur = None
    for line in dis.splitlines():
        m = FUNC_RE.match(line)
        if m:
            cur = int(m.group(1), 16)
            by_name.setdefault(m.group(2), []).append(cur)
            funcs[cur] = []
            continue
        m = INSN_RE.match(line)
        if m and cur is not None:
            funcs[cur].append((int(m.group(1), 16), m.group(2), m.group(3)))
    return by_name, funcs


def parse(elf: str, objdump: str) -> tuple:
    dis = subprocess.run([objdump, '-d', '--no-show-raw-insn', elf], capture_output=True, text=True, check=True).stdout
    return parse_listing(dis)


def resets(insns: list) -> int:
    return sum(RESET_SYM in ops for _, _, ops in insns)


# RISC-V and Xtensa conditional branches, instructions that end a path, and calls
COND_BRANCH_RE = re.compile(r'b(eq|ne|lt|ge|le|gt|any|none|all|nall|bc|bs)[\w.]*$')
PATH_END = set('j jr jx ret ret.n retw retw.n mret unimp ill ill.n'.split())
ANY_CALL = set('jal jalr call tail call0 call4 call8 call12 callx0 callx4 callx8 callx12'.split())


def resets_not_after_branch(insns: list) -> list:
    """Return the addresses of reset references that do not directly follow a conditional
    branch: going back from the reference, a path end or another call comes first."""
    found = []
    for i, (pc, _, ops) in enumerate(insns):
        if RESET_SYM not in ops:
            continue
        for _, op, _ in reversed(insns[:i]):
            if COND_BRANCH_RE.match(op):
                break
            if op in PATH_END or op in ANY_CALL:
                found.append(pc)
                break
        else:
            found.append(pc)
    return found


def eval_calls(insns: list) -> list:
    """Return [(index, target address, target name)] for each call to an evaluation function."""
    calls = []
    for i, (_, _, ops) in enumerate(insns):
        m = EVAL_CALL_RE.search(ops)
        if m:
            calls.append((i, int(m.group(1), 16), m.group(2)))
    return calls


# RISC-V instructions that do not write their first operand
BRANCHES = set('beq bne blt bge bltu bgeu beqz bnez blez bgez bltz bgtz bgt ble bgtu bleu'.split())
NO_DEST = BRANCHES | set(
    'j jr ret nop unimp fence fence.i ecall ebreak mret wfi csrw csrs csrc csrwi csrsi csrci'.split()
)
# instructions after which execution does not continue at the next address
NO_FALLTHROUGH = set('j jr ret tail unimp mret'.split())
CALLS = {'jal', 'jalr', 'call', 'tail'}
CALLER_SAVED = {'ra'} | {f't{i}' for i in range(7)} | {f'a{i}' for i in range(8)}
STORE_SIZE = {'sb': 1, 'sh': 2, 'sw': 4}
MEM_RE = re.compile(r'(\w+),\s*(-?\d+)\((\w+)\)$')
TARGET_RE = re.compile(r'([0-9a-fA-F]+) <')


def merge(states: list) -> dict:
    """Keep the entries that all states agree on."""
    first, rest = states[0], states[1:]
    return {k: v for k, v in first.items() if all(s.get(k) == v for s in rest)}


def branch_target(op: str, ops: str) -> int | None:
    t = TARGET_RE.search(ops)
    return int(t.group(1), 16) if t and (op in BRANCHES or op == 'j') else None


def track(insns: list, base: dict, end: int = -1) -> tuple:
    """Scan insns[:end] (all of insns if end < 0) in address order.

    base maps a register to the address it holds, as (anchor, offset); the anchor is 'sp'
    in a caller and 't2' or 'a0' in an evaluation function. A word loaded from (anchor,
    offset) that is not a known stack address gets the anchor ('*', anchor, offset), so
    that loads through a pointer read from memory can be traced back to it. Addresses are
    followed through mv, addi and stack spills. At a branch target the register state is
    the part that all paths into it agree on; constants are dropped at the target of a
    backward branch. Return (register map, stores, loads, spills): a store is (position,
    size, constant or None), a load is a position, spills maps a position to the address
    stored there, and a position is (anchor, offset)."""
    addr = dict(base)
    const = {'zero': 0}
    spills: dict = {}
    stores, loads = [], []
    incoming: dict = {}  # forward branch target -> [(addr, const) at each branch to it]
    backward = set()
    for pc, op, ops in insns:
        t = branch_target(op, ops)
        if t is not None and t <= pc:
            backward.add(t)
    prev = None
    for pc, op, ops in insns[:end] if end >= 0 else insns:
        if pc in incoming or pc in backward:
            states = incoming.pop(pc, [])
            if prev is not None and prev not in NO_FALLTHROUGH:
                states.append((addr, const))
            if states:
                addr = merge([a for a, _ in states])
                const = merge([c for _, c in states])
            if pc in backward:
                const = {'zero': 0}
        prev = op
        t = branch_target(op, ops)
        if t is not None and t > pc:
            incoming.setdefault(t, []).append((dict(addr), dict(const)))
        operands = re.split(r'[#<]', ops)[0].strip()  # drop objdump comments and symbol names
        args = [a.strip() for a in operands.split(',')] if operands else []
        m = MEM_RE.match(operands) if operands else None
        if op in STORE_SIZE:
            if m and m.group(3) in addr:
                anchor, off = addr[m.group(3)]
                pos = (anchor, off + int(m.group(2)))
                stores.append((pos, STORE_SIZE[op], const.get(m.group(1))))
                if m.group(1) in addr:
                    spills[pos] = addr[m.group(1)]
                else:
                    spills.pop(pos, None)
            continue
        if op in NO_DEST:
            continue
        if op in CALLS:
            for r in CALLER_SAVED:
                addr.pop(r, None)
                const.pop(r, None)
            continue
        if not args or args[0] == 'sp':
            continue
        rd = args[0]
        src_addr = None
        src_const = None
        try:
            if re.match(r'l[bhw]u?$', op) and m and m.group(3) in addr:
                anchor, off = addr[m.group(3)]
                pos = (anchor, off + int(m.group(2)))
                loads.append(pos)
                if op == 'lw':
                    src_addr = spills.get(pos, (('*',) + pos, 0))
            elif op == 'li' and len(args) == 2:
                src_const = int(args[1], 0)
            elif op == 'lui' and len(args) == 2:
                src_const = int(args[1], 0) << 12
            elif op == 'mv' and len(args) == 2:
                src_addr = addr.get(args[1])
                src_const = const.get(args[1])
            elif op == 'addi' and len(args) == 3 and args[1] in addr:
                anchor, off = addr[args[1]]
                src_addr = (anchor, off + int(args[2], 0))
            elif op == 'addi' and len(args) == 3 and args[1] in const:
                src_const = const[args[1]] + int(args[2], 0)
        except ValueError:
            pass
        addr.pop(rd, None)
        const.pop(rd, None)
        if src_addr is not None:
            addr[rd] = src_addr
        if src_const is not None:
            const[rd] = (src_const + 2**31) % 2**32 - 2**31
    return addr, stores, loads, spills


def root_of(anchor: object) -> object:
    while isinstance(anchor, tuple):
        anchor = anchor[1]
    return anchor


def resolve(anchor: object, addr: dict, spills: dict) -> int | None:
    """Return the caller's stack offset that an anchor of the evaluation function stands for,
    or None if it is not a stack address of the caller."""
    if isinstance(anchor, tuple):
        inner = resolve(anchor[1], addr, spills)
        target = spills.get(('sp', inner + anchor[2])) if inner is not None else None
    else:
        target = addr.get(anchor)
    return target[1] if target and target[0] == 'sp' else None


def reloaded_slots(insns: list, call_index: int, eval_insns: list, root: str) -> tuple | None:
    """RISC-V: return (slots, constants) for the call at call_index. slots are the caller's
    stack slots that the evaluation function reads. constants describe the slots it reads
    as values (not as pointers to follow) that the caller filled with a constant before the
    call. Return None if the stack address passed in root cannot be found."""
    _, _, loads, _ = track(eval_insns, {root: (root, 0), 'sp': ('sp', 0)})
    addr, stores, _, spills = track(insns, {'sp': ('sp', 0)}, call_index)
    if resolve(root, addr, spills) is None:
        return None
    pointers = {(a[1], a[2]) for a, _ in loads if isinstance(a, tuple)}
    slots, values = set(), set()
    for anchor, off in loads:
        if root_of(anchor) != root:
            continue
        base = resolve(anchor, addr, spills)
        if base is not None:
            slots.add(base + off)
            if (anchor, off) not in pointers:
                values.add(base + off)
    found = []
    for slot in sorted(values):
        for (anchor, start), size, value in reversed(stores):
            if anchor == 'sp' and start <= slot < start + size:
                if value is not None:
                    found.append(f'slot {slot} = {value}')
                break
    return sorted(slots), found


def check(fn: str, n_asserts: int, lang: str, by_name: dict, funcs: dict, riscv: bool, compiler_id: str) -> tuple:
    """Return (passed, message) for one test function."""
    expected = 3 * n_asserts
    if fn not in by_name:
        return False, f'ERROR: {fn} not found (renamed/removed?)'
    insns = funcs[by_name[fn][0]]
    if not (lang == 'cpp' or compiler_id == 'GNU'):
        if resets(insns) < expected:
            return False, (
                f'ERROR: {fn}: {resets(insns)} reset paths, expected {expected}. '
                f'See components/esp_common/include/esp_fault.h'
            )
        late = resets_not_after_branch(insns)
        if late:
            return False, (
                f'ERROR: {fn}: the reset at {", ".join(hex(pc) for pc in late)} does not directly follow a '
                f'branch, so a fault that skips the branch passes the check. See _ESP_FAULT_FAILED() in '
                f'components/esp_common/include/esp_fault.h'
            )
        return True, f'OK: {fn} -> {resets(insns)} inline reset paths'

    calls = eval_calls(insns)
    if len(calls) < expected:
        return False, (
            f'ERROR: {fn}: {len(calls)} calls to the condition-evaluation function, expected '
            f'{expected}. The compiler may be testing a constant. '
            f'See components/esp_common/include/esp_fault.h'
        )
    targets = {t for _, t, _ in calls}
    no_reset = [hex(t) for t in targets if resets(funcs.get(t, [])) == 0]
    if no_reset:
        return False, f'ERROR: {fn}: evaluation function(s) at {", ".join(no_reset)} have no reset path'
    late = [hex(pc) for t in sorted(targets) for pc in resets_not_after_branch(funcs.get(t, []))]
    if late:
        return False, (
            f'ERROR: {fn}: the reset at {", ".join(late)} does not directly follow a branch, so a fault '
            f'that skips the branch passes the check. See _ESP_FAULT_FAILED() in '
            f'components/esp_common/include/esp_fault.h'
        )
    if riscv:
        first_call: dict = {}
        for i, t, name in calls:
            first_call.setdefault(t, (i, name))
        for t, (i, name) in first_call.items():
            root = 'a0' if name.startswith('_ZZ') else 't2'
            result = reloaded_slots(insns, i, funcs.get(t, []), root)
            if result is None:
                return False, (
                    f'ERROR: {fn}: cannot find the stack address passed in {root} to the evaluation '
                    f'function at {hex(t)}. Update track() in {os.path.basename(__file__)}'
                )
            slots, consts = result
            if not slots:
                return False, (
                    f'ERROR: {fn}: found no stack slot of the caller that the evaluation function at '
                    f'{hex(t)} reads. Update track() in {os.path.basename(__file__)}'
                )
            if consts:
                return False, (
                    f'ERROR: {fn}: stores a constant before the evaluation call ({", ".join(consts)}), so '
                    f'the assert re-checks a proven value. See components/esp_common/include/esp_fault.h'
                )
    return True, f'OK: {fn} -> {len(calls)} out-of-line condition evaluations'


# Listings for the self-test, in the format of riscv32-esp-elf-objdump -d --no-show-raw-insn.
# Each st_* function has one assert, and SELF_TEST says whether check() must pass it.
SELF_TEST_LISTING = """
00000100 <esp_fault_assert_eval.1>:
 100:	lbu	a5,0(t2)
 104:	bnez	a5,10c <esp_fault_assert_eval.1+0xc>
 108:	jal	40000090 <esp_rom_software_reset_system>
 10c:	ret
00000120 <esp_fault_assert_eval.2>:
 120:	lw	a5,0(t2)
 124:	bnez	a5,12c <esp_fault_assert_eval.2+0xc>
 128:	jal	40000090 <esp_rom_software_reset_system>
 12c:	ret
00000140 <esp_fault_assert_eval.3>:
 140:	lbu	a5,-100(gp)
 144:	bnez	a5,14c <esp_fault_assert_eval.3+0xc>
 148:	jal	40000090 <esp_rom_software_reset_system>
 14c:	ret
00000160 <_ZZ6st_cppENKUlvE_clEv>:
 160:	lw	a5,0(a0)
 164:	lbu	a5,0(a5)
 168:	bnez	a5,170 <_ZZ6st_cppENKUlvE_clEv+0x10>
 16c:	jal	40000090 <esp_rom_software_reset_system>
 170:	ret
00000180 <esp_fault_assert_eval.4>:
 180:	lbu	a5,0(t2)
 184:	beqz	a5,18c <esp_fault_assert_eval.4+0xc>
 188:	ret
 18c:	jal	40000090 <esp_rom_software_reset_system>
000001c0 <esp_fault_assert_eval.5>:
 1c0:	lw	a0,0(t2)
 1c4:	bltu	a0,a4,1d4 <esp_fault_assert_eval.5+0x14>
 1c8:	jal	40000090 <esp_rom_software_reset_system>
 1cc:	unimp
 1d0:	ret
 1d4:	jal	1f0 <st_ext_check>
 1d8:	beqz	a0,1c8 <esp_fault_assert_eval.5+0x8>
 1dc:	j	1d0 <esp_fault_assert_eval.5+0x10>
00000200 <st_loaded>:
 200:	lbu	a5,-100(gp)
 204:	sb	a5,12(sp)
 208:	addi	t2,sp,12
 20c:	jal	100 <esp_fault_assert_eval.1>
 210:	addi	t2,sp,12
 214:	jal	100 <esp_fault_assert_eval.1>
 218:	addi	t2,sp,12
 21c:	jal	100 <esp_fault_assert_eval.1>
00000300 <st_li>:
 300:	li	a5,1
 304:	sb	a5,12(sp)
 308:	addi	t2,sp,12
 30c:	jal	100 <esp_fault_assert_eval.1>
 310:	addi	t2,sp,12
 314:	jal	100 <esp_fault_assert_eval.1>
 318:	addi	t2,sp,12
 31c:	jal	100 <esp_fault_assert_eval.1>
00000400 <st_lui>:
 400:	lui	a5,0x10
 404:	addi	a5,a5,-1
 408:	sw	a5,12(sp)
 40c:	addi	t2,sp,12
 410:	jal	120 <esp_fault_assert_eval.2>
 414:	addi	t2,sp,12
 418:	jal	120 <esp_fault_assert_eval.2>
 41c:	addi	t2,sp,12
 420:	jal	120 <esp_fault_assert_eval.2>
00000500 <st_join>:
 500:	li	a5,1
 504:	lbu	a4,-100(gp)
 508:	beqz	a4,510 <st_join+0x10>
 50c:	nop
 510:	sb	a5,12(sp)
 514:	addi	t2,sp,12
 518:	jal	100 <esp_fault_assert_eval.1>
 51c:	addi	t2,sp,12
 520:	jal	100 <esp_fault_assert_eval.1>
 524:	addi	t2,sp,12
 528:	jal	100 <esp_fault_assert_eval.1>
00000600 <st_join_mixed>:
 600:	li	a5,1
 604:	lbu	a4,-100(gp)
 608:	beqz	a4,610 <st_join_mixed+0x10>
 60c:	lbu	a5,-101(gp)
 610:	sb	a5,12(sp)
 614:	addi	t2,sp,12
 618:	jal	100 <esp_fault_assert_eval.1>
 61c:	addi	t2,sp,12
 620:	jal	100 <esp_fault_assert_eval.1>
 624:	addi	t2,sp,12
 628:	jal	100 <esp_fault_assert_eval.1>
00000700 <st_cpp_loaded>:
 700:	lbu	a5,-100(gp)
 704:	sb	a5,11(sp)
 708:	addi	a5,sp,11
 70c:	sw	a5,12(sp)
 710:	addi	a0,sp,12
 714:	jal	160 <_ZZ6st_cppENKUlvE_clEv>
 718:	addi	a0,sp,12
 71c:	jal	160 <_ZZ6st_cppENKUlvE_clEv>
 720:	addi	a0,sp,12
 724:	jal	160 <_ZZ6st_cppENKUlvE_clEv>
00000800 <st_cpp_li>:
 800:	li	a5,1
 804:	sb	a5,11(sp)
 808:	addi	a5,sp,11
 80c:	sw	a5,12(sp)
 810:	addi	a0,sp,12
 814:	jal	160 <_ZZ6st_cppENKUlvE_clEv>
 818:	addi	a0,sp,12
 81c:	jal	160 <_ZZ6st_cppENKUlvE_clEv>
 820:	addi	a0,sp,12
 824:	jal	160 <_ZZ6st_cppENKUlvE_clEv>
00000900 <st_no_reload>:
 900:	addi	t2,sp,12
 904:	jal	140 <esp_fault_assert_eval.3>
 908:	addi	t2,sp,12
 90c:	jal	140 <esp_fault_assert_eval.3>
 910:	addi	t2,sp,12
 914:	jal	140 <esp_fault_assert_eval.3>
00000a00 <st_inline>:
 a00:	li	a5,1
 a04:	bnez	a5,a0c <st_inline+0xc>
 a08:	jal	40000090 <esp_rom_software_reset_system>
 a0c:	ret
00000c00 <st_jump_to_reset>:
 c00:	lw	a5,-100(gp)
 c04:	sw	a5,12(sp)
 c08:	addi	t2,sp,12
 c0c:	jal	1c0 <esp_fault_assert_eval.5>
 c10:	addi	t2,sp,12
 c14:	jal	1c0 <esp_fault_assert_eval.5>
 c18:	addi	t2,sp,12
 c1c:	jal	1c0 <esp_fault_assert_eval.5>
00000b00 <st_return_first>:
 b00:	lbu	a5,-100(gp)
 b04:	sb	a5,12(sp)
 b08:	addi	t2,sp,12
 b0c:	jal	180 <esp_fault_assert_eval.4>
 b10:	addi	t2,sp,12
 b14:	jal	180 <esp_fault_assert_eval.4>
 b18:	addi	t2,sp,12
 b1c:	jal	180 <esp_fault_assert_eval.4>
"""
SELF_TEST = {
    'st_loaded': True,
    'st_li': False,
    'st_lui': False,
    'st_join': False,
    'st_join_mixed': True,
    'st_cpp_loaded': True,
    'st_cpp_li': False,
    'st_no_reload': False,
    'st_inline': False,
    'st_return_first': False,
    # A second branch to the reset block is accepted.
    'st_jump_to_reset': True,
}


def self_test() -> list:
    """Return a message for each self-test listing that check() did not judge as expected."""
    by_name, funcs = parse_listing(SELF_TEST_LISTING)
    wrong = []
    for fn, should_pass in SELF_TEST.items():
        passed, msg = check(fn, 1, 'c', by_name, funcs, True, 'GNU')
        if passed != should_pass:
            wrong.append(f'{fn} should {"pass" if should_pass else "fail"}: {msg}')
    return wrong


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    elf, objdump, compiler_id = sys.argv[1:4]

    wrong = self_test()
    for msg in wrong:
        print(f'ERROR: self-test: {msg}')
    if wrong:
        print('FAILED: check_fault_asserts.py self-test')
        return 1

    riscv = 'riscv' in os.path.basename(objdump)
    by_name, funcs = parse(elf, objdump)
    failed = False
    for fn, (n_asserts, lang) in EXPECTED.items():
        passed, msg = check(fn, n_asserts, lang, by_name, funcs, riscv, compiler_id)
        print(msg)
        failed |= not passed
    if failed:
        print('FAILED: ESP_FAULT_ASSERT regression check')
        return 1
    print('PASSED: ESP_FAULT_ASSERT checks survived optimization')
    return 0


if __name__ == '__main__':
    sys.exit(main())
