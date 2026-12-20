"""Function discovery and per-function control flow for SH-4 static recompilation.

Each function is an independent C function containing every instruction
reachable from its entry without passing through another function's entry.
Shared tails are therefore duplicated, which is what makes Ghidra's merged
"giant" functions harmless here.
"""
import struct
from dataclasses import dataclass, field

from sh4.decode import decode

BASE = 0x8C010000

# instructions whose 'n' field is NOT a destination register
_N_NOT_DEST = {
    "movb_s", "movw_s", "movl_s", "movb_s_r0", "movw_s_r0", "movl_s_r0",
    "movl_s_disp", "movb_s_disp", "movw_s_disp", "tst", "cmp_eq", "cmp_hs",
    "cmp_ge", "cmp_hi", "cmp_gt", "cmp_pz", "cmp_pl", "cmp_str", "div0s",
    "mul_l", "dmulu_l", "dmuls_l", "mulu_w", "muls_w", "jsr", "jmp", "braf",
    "bsrf", "pref", "ocbi", "ocbp", "ocbwb", "movca_l", "lds_mach", "lds_macl",
    "lds_pr", "lds_fpul", "lds_fpscr", "ldc_sr", "ldc_gbr", "ldc_vbr",
    "ldc_ssr", "ldc_spc", "ldc_dbr", "ldc_bank", "tas_b",
}
# instructions that write R0 implicitly
_WRITES_R0 = {
    "mova", "movb_l_disp", "movw_l_disp", "movb_l_gbr", "movw_l_gbr",
    "movl_l_gbr", "and_imm", "or_imm", "xor_imm",
}


class Image:
    def __init__(self, data, base=BASE):
        self.data, self.base = data, base
        self.end = base + len(data)

    def contains(self, a, size=2):
        return self.base <= a and a + size <= self.end

    def u16(self, a):
        return struct.unpack_from("<H", self.data, a - self.base)[0]

    def u32(self, a):
        return struct.unpack_from("<I", self.data, a - self.base)[0]

    def insn(self, a):
        return decode(self.u16(a)) if self.contains(a) else None

    @property
    def written_pool(self):
        """32-bit literal-pool words whose ADDRESS the program takes: the
        address is itself a constant in another pool word, so code can store
        through it at run time (e.g. Shinobi's syIntInit writes the master ISR
        address into the interrupt stub's pool word 0x8C1045D8).  Loads from
        these must not be constant-folded.  Over-approximate on purpose (any
        MOV.L @(disp,PC) shape in the image counts as a load): a false
        positive only costs a memory read."""
        if getattr(self, "_written_pool", None) is None:
            targets = set()
            for a in range(self.base, self.end - 1, 2):
                w = self.u16(a)
                if (w >> 12) == 0xD:
                    t = (a & ~3) + 4 + (w & 0xFF) * 4
                    if self.contains(t, 4):
                        targets.add(t)
            self._written_pool = {self.u32(t) for t in targets} & targets
        return self._written_pool


def pc_load_addr(insn, pc):
    if insn.name == "movl_pc":
        return (pc & ~3) + 4 + insn.imm * 4
    if insn.name == "movw_pc":
        return pc + 4 + insn.imm * 2
    return None


def const_value(img, insn, pc):
    """Value an instruction loads as a compile-time constant, or None."""
    if insn.name == "movl_pc":
        a = pc_load_addr(insn, pc)
        if not img.contains(a, 4) or a in img.written_pool:
            return None
        return img.u32(a)
    if insn.name == "movw_pc":
        a = pc_load_addr(insn, pc)
        if not img.contains(a, 2):
            return None
        v = img.u16(a)
        return (v - 0x10000 if v & 0x8000 else v) & 0xFFFFFFFF
    if insn.name == "mov_imm":
        return insn.simm8 & 0xFFFFFFFF
    if insn.name == "mova":
        return (pc & ~3) + 4 + insn.imm * 4
    return None


def update_consts(consts, img, insn, pc):
    """Very small register constant tracker (straight-line only)."""
    if insn is None:
        consts.clear()
        return
    v = const_value(img, insn, pc)
    if v is not None:
        consts[0 if insn.name == "mova" else insn.n] = v
        return
    if insn.name == "mov":
        if insn.m in consts:
            consts[insn.n] = consts[insn.m]
        else:
            consts.pop(insn.n, None)
        return
    if insn.name in _WRITES_R0:
        consts.pop(0, None)
    if insn.name.endswith("_inc") or insn.name.endswith("_dec"):
        consts.pop(insn.m, None)
        consts.pop(insn.n, None)
    if insn.name not in _N_NOT_DEST:
        consts.pop(insn.n, None)
    if insn.is_call:
        for r in range(8):
            consts.pop(r, None)


@dataclass
class Function:
    entry: int
    stream: dict = field(default_factory=dict)     # addr -> Insn, normally executed
    slots: dict = field(default_factory=dict)      # addr -> Insn, delay slots
    labels: set = field(default_factory=set)
    calls: set = field(default_factory=set)        # direct call targets
    tails: set = field(default_factory=set)        # tail-call targets (other functions)
    jtables: dict = field(default_factory=dict)    # braf pc -> [targets]
    indirect: int = 0                              # unresolved jsr/jmp/bsrf count

    def all_targets(self):
        return self.calls | self.tails


def resolve_jump_table(img, fn_stream_hint, braf_pc, consts):
    """SHC switch:  mova T,r0 ; mov.w @(r0,rX),r0 ; braf r0 ; nop
    Entries are 16-bit offsets from braf_pc+4. Returns list of targets or None."""
    table = None
    for back in range(2, 14, 2):
        i = img.insn(braf_pc - back)
        if i is not None and i.name == "mova":
            table = (braf_pc - back & ~3) + 4 + i.imm * 4
            break
    if table is None:
        return None
    # bound: look for "cmp/hs Rb,Rx ; bt default" with Rb constant
    bound = None
    for back in range(2, 24, 2):
        i = img.insn(braf_pc - back)
        if i is not None and i.name == "cmp_hs":
            if i.m in consts:
                bound = consts[i.m]
            else:
                # search a mov #imm into that register just above
                for b2 in range(2, 16, 2):
                    j = img.insn(braf_pc - back - b2)
                    if j is not None and j.name == "mov_imm" and j.n == i.m:
                        bound = j.simm8
                        break
            break
    targets = []
    k = 0
    while True:
        a = table + 2 * k
        if not img.contains(a):
            break
        if bound is not None:
            if k >= bound:
                break
        elif targets and a >= min(targets):
            break
        if k > 1024:
            break
        off = img.u16(a)
        if off & 0x8000:
            off -= 0x10000
        t = braf_pc + 4 + off
        if not img.contains(t) or (bound is None and t <= table):
            break
        targets.append(t)
        k += 1
    return targets or None


def scan_function(img, entry, entries):
    f = Function(entry)
    f.labels.add(entry)
    work = [entry]
    while work:
        pc = work.pop()
        consts = {}
        while True:
            if pc in f.stream:
                f.labels.add(pc)
                break
            if not img.contains(pc):
                f.stream[pc] = None
                break
            i = img.insn(pc)
            f.stream[pc] = i
            if i is None:
                break
            if i.delayed:
                s = pc + 2
                si = img.insn(s)
                f.slots[s] = si
            name = i.name
            if name in ("bt", "bf", "bt_s", "bf_s"):
                t = pc + 4 + i.sdisp8 * 2
                if t in entries and t != entry:
                    f.tails.add(t)
                else:
                    f.labels.add(t)
                    work.append(t)
                update_consts(consts, img, i, pc)
                if i.delayed:
                    update_consts(consts, img, f.slots[pc + 2], pc + 2)
                pc += 4 if i.delayed else 2
                continue
            if name == "bra":
                t = pc + 4 + i.sdisp12 * 2
                if t in entries and t != entry:
                    f.tails.add(t)
                else:
                    f.labels.add(t)
                    work.append(t)
                break
            if name in ("bsr", "jsr", "bsrf"):
                if name == "bsr":
                    f.calls.add(pc + 4 + i.sdisp12 * 2)
                elif name == "jsr" and i.n in consts:
                    f.calls.add(consts[i.n])
                else:
                    f.indirect += 1
                update_consts(consts, img, i, pc)
                update_consts(consts, img, f.slots[pc + 2], pc + 2)
                pc += 4
                continue
            if name == "jmp":
                if i.n in consts:
                    f.tails.add(consts[i.n])
                else:
                    f.indirect += 1
                break
            if name == "braf":
                tg = resolve_jump_table(img, f.stream, pc, consts)
                if tg:
                    f.jtables[pc] = tg
                    for t in tg:
                        f.labels.add(t)
                        work.append(t)
                else:
                    f.indirect += 1
                break
            if name in ("rts", "rte"):
                break
            update_consts(consts, img, i, pc)
            pc += 2
    # a call's continuation is not a label unless something branches there
    return f


def valid_code_addr(img, a):
    return img.contains(a) and a % 2 == 0 and img.insn(a) is not None


def discover(img, seeds, log=print):
    """Fixpoint: seeds + direct call/tail targets. Returns {entry: Function}."""
    entries = {a for a in seeds if valid_code_addr(img, a)}
    queue = sorted(entries)
    funcs = {}
    while queue:
        e = queue.pop()
        if e in funcs:
            continue
        f = scan_function(img, e, entries)
        funcs[e] = f
        for t in f.all_targets():
            if t not in entries and valid_code_addr(img, t):
                entries.add(t)
                queue.append(t)
    # final pass with the complete entry set so tail calls are recognised
    funcs = {e: scan_function(img, e, entries) for e in sorted(entries)}
    log(f"discovered {len(funcs)} functions "
        f"({len(entries) - len(set(seeds) & entries)} beyond the seeds)")
    return funcs
