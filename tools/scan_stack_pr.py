"""Find the translated functions that play tricks with the stack or PR.

    python -I tools/scan_stack_pr.py <1ST_READ.BIN> [--game d2] [--all] [--csv out.csv]

Why: the translator gives every guest function a C function and every call a
C call, so it assumes a callee comes back to the instruction after its call
with R15 where it was.  D2's coroutine restore 0x8C06133C broke that: it
swaps the caller's saved PR on the stack for a code address of its own and
runs a continuation on the caller's frame (d2.md "Coroutines"; recomp.py
--unwinds).  This scan walks every function the translator emits (the same
discovery as recomp.py, from config/<game>/) with a small data-flow of R15
(as an offset from its value at entry), the registers that hold an R15
offset, the code-address constants and where PR came from, and lists each
function that:

  pops-caller     pops a word from above its entry R15 (the caller's frame)
  writes-caller   stores into the caller's frame (at or above its entry R15)
  code-addr-push  stores a code address that is not a function entry into
                  the stack (a return address of its own making)
  pr-from-reg     sets PR from a register that does not hold its entry PR
  pr-from-mem     loads PR from memory other than the slot it saved PR in
  pr-saved-mem    stores PR outside its own frame (a context save)
  sp-switch       loads R15 from memory or a register that is not R15-based
  rts-moved       returns (rts) with R15 not at its entry value
  jmp-moved       leaves by jmp / bra to another function with R15 moved
  rts-pr-call     returns with PR as the last call left it (no restore)
  depth-join      reaches one instruction with two different R15 offsets

The first eight are control-flow tricks the translator must know about (an
unwind, a returns-twice resume, a context switch); rts-pr-call and
depth-join are listed with --all (often a noreturn path or the scan's own
limits).  Each line says whether the function is already handled
(unwinds.txt, returns_twice.txt, hle.txt) and how many functions call it.
Exit 0 (a report), or with --baseline 1 when a flagged function is not
reviewed; 77 without the boot file.
"""
import argparse
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'dc-runtime', 'recomp'))   # the translator (the dc-runtime submodule)
from analysis import Image, discover, const_value  # noqa: E402

STRONG = ('pops-caller', 'writes-caller', 'code-addr-push', 'pr-from-reg', 'pr-from-mem', 'pr-saved-mem',
          'sp-switch', 'rts-moved', 'jmp-moved')
WEAK = ('rts-pr-call', 'depth-join', 'sp-alloca')

STORE_SIZE = {'movb_s': 1, 'movw_s': 2, 'movl_s': 4, 'movb_s_dec': 1, 'movw_s_dec': 2, 'movl_s_dec': 4}
LOAD_INC = {'movb_l_inc': 1, 'movw_l_inc': 2, 'movl_l_inc': 4}
N_NOT_DEST = {
    'movb_s', 'movw_s', 'movl_s', 'movb_s_r0', 'movw_s_r0', 'movl_s_r0', 'movl_s_disp', 'movb_s_disp',
    'movw_s_disp', 'tst', 'cmp_eq', 'cmp_hs', 'cmp_ge', 'cmp_hi', 'cmp_gt', 'cmp_pz', 'cmp_pl', 'cmp_str',
    'div0s', 'mul_l', 'dmulu_l', 'dmuls_l', 'mulu_w', 'muls_w', 'jsr', 'jmp', 'braf', 'bsrf', 'pref', 'ocbi',
    'ocbp', 'ocbwb', 'movca_l', 'lds_mach', 'lds_macl', 'lds_pr', 'lds_fpul', 'lds_fpscr', 'ldc_sr', 'ldc_gbr',
    'ldc_vbr', 'ldc_ssr', 'ldc_spc', 'ldc_dbr', 'ldc_bank', 'tas_b', 'mac_l', 'mac_w',
    'fmov_s', 'fmov_s_r0', 'fmov_l', 'fmov_l_r0', 'fmov_l_inc', 'fmov_s_dec',
}
WRITES_R0 = {'mova', 'movb_l_disp', 'movw_l_disp', 'movb_l_gbr', 'movw_l_gbr', 'movl_l_gbr', 'and_imm', 'or_imm',
             'xor_imm'}
FPU_NO_GPR = {'fadd', 'fsub', 'fmul', 'fdiv', 'fcmp_eq', 'fcmp_gt', 'fmov', 'fmac', 'fsts', 'flds', 'float', 'ftrc',
              'fneg', 'fabs', 'fsqrt', 'fsrra', 'fldi0', 'fldi1', 'fcnvsd', 'fcnvds', 'fipr', 'ftrv', 'fsca',
              'frchg', 'fschg'}
# @Rn+ loads into a system register (n is the address register)
SYS_LOAD_INC = {'ldsl_mach', 'ldsl_macl', 'ldsl_pr', 'ldsl_fpul', 'ldsl_fpscr', 'ldcl_sr', 'ldcl_gbr', 'ldcl_vbr',
                'ldcl_ssr', 'ldcl_spc', 'ldcl_dbr', 'ldcl_bank'}
SYS_STORE_DEC = {'stsl_mach', 'stsl_macl', 'stsl_pr', 'stsl_fpul', 'stsl_fpscr', 'stcl_sr', 'stcl_gbr', 'stcl_vbr',
                 'stcl_ssr', 'stcl_spc', 'stcl_sgr', 'stcl_dbr', 'stcl_bank'}


class State:
    """sp: R15 - entry R15 (None: unknown); regs: reg -> ('sp', off) | ('pr',) | ('code', addr) | ('k', v);
    pr: 'entry' | 'call' | 'own' | 'mixed'; slot: where the entry PR was saved (offset)"""
    __slots__ = ('sp', 'regs', 'pr', 'slot', 'sz')

    def __init__(self, sp=0, regs=None, pr='entry', slot=None, sz=0):
        self.sp, self.regs, self.pr, self.slot, self.sz = sp, dict(regs or {}), pr, slot, sz

    def copy(self):
        return State(self.sp, self.regs, self.pr, self.slot, self.sz)

    def key(self):
        return (self.sp, tuple(sorted(self.regs.items())), self.pr, self.slot, self.sz)


def merge(a, b):
    """join of two states; also says whether R15's offset disagreed"""
    m = State(a.sp if a.sp == b.sp else None,
              {r: v for r, v in a.regs.items() if b.regs.get(r) == v},
              a.pr if a.pr == b.pr else 'mixed',
              a.slot if a.slot == b.slot else None,
              a.sz if a.sz == b.sz else 0)
    return m, (a.sp is not None and b.sp is not None and a.sp != b.sp)


class Scan:
    def __init__(self, img, funcs):
        self.img, self.funcs = img, funcs
        self.entries = set(funcs)

    def base_off(self, st, r):
        """R15-relative offset held in register r (None if not R15-based)"""
        if r == 15:
            return st.sp
        v = st.regs.get(r)
        return v[1] if v and v[0] == 'sp' else None

    def function(self, f, sz0=0):
        hits = []

        def hit(kind, pc, text, data=None):
            hits.append((kind, pc, text, data))

        states = {f.entry: State(sz=sz0)}
        work = [f.entry]
        seen_join = set()
        steps = 0
        while work and steps < 200000:
            steps += 1
            pc = work.pop()
            st = states[pc].copy()
            i = f.stream.get(pc)
            if i is None:
                continue
            succ = []
            name = i.name
            if i.delayed:
                slot = f.slots.get(pc + 2)
                # the branch reads its register before the slot runs; the slot's effects come first for the rest
                pre = st.copy()
                if slot is not None:
                    self.step(f, st, slot, pc + 2, hit)
            else:
                pre = st
            if name in ('bt', 'bf'):
                t = pc + 4 + i.sdisp8 * 2
                succ.append(pc + 2)
                if t in self.entries and t != f.entry:
                    self.leave(f, st, pc, t, 'bt/bf', hit)
                else:
                    succ.append(t)
            elif name in ('bt_s', 'bf_s'):
                t = pc + 4 + i.sdisp8 * 2
                succ.append(pc + 4)
                if t in self.entries and t != f.entry:
                    self.leave(f, st, pc, t, 'bt/bf', hit)
                else:
                    succ.append(t)
            elif name == 'bra':
                t = pc + 4 + i.sdisp12 * 2
                if t in self.entries and t != f.entry:
                    self.leave(f, st, pc, t, 'bra', hit)
                else:
                    succ.append(t)
            elif name in ('bsr', 'jsr', 'bsrf'):
                self.call(st)
                succ.append(pc + 4)
            elif name == 'jmp':
                v = pre.regs.get(i.n)
                self.leave(f, st, pc, v[1] if v and v[0] in ('code', 'k') else None, 'jmp', hit)
            elif name == 'braf':
                succ += f.jtables.get(pc, [])
            elif name in ('rts', 'rte'):
                if name == 'rts':
                    if st.sp not in (0, None):
                        hit('rts-moved', pc, 'rts with R15 at entry%+d' % st.sp, st.sp)
                    if st.pr == 'call':
                        hit('rts-pr-call', pc, 'rts with PR from its last call')
            else:
                self.step(f, st, i, pc, hit)
                succ.append(pc + 2)
            for s in succ:
                if s not in f.stream:
                    continue
                old = states.get(s)
                if old is None:
                    states[s] = st.copy()
                    work.append(s)
                    continue
                m, clash = merge(old, st)
                if clash and s not in seen_join:
                    seen_join.add(s)
                    hit('depth-join', s, 'R15 at entry%+d and %+d' % (old.sp, st.sp))
                if m.key() != old.key():
                    states[s] = m
                    work.append(s)
        return hits

    def call(self, st):
        st.pr = 'call'
        for r in range(8):
            st.regs.pop(r, None)

    def leave(self, f, st, pc, target, how, hit):
        self.edges.append((f.entry, target, st.sp, st.sz))
        if st.sp not in (0, None):
            hit('jmp-moved', pc, '%s to %s with R15 at entry%+d' % (
                how, '0x%08X' % target if target is not None else 'a register', st.sp), (target, st.sp))

    def kind_code(self, v):
        return self.img.contains(v) and v % 2 == 0 and (v in self.entries or v in self.code)

    def step(self, f, st, i, pc, hit):
        name, n, m = i.name, i.n, i.m
        regs = st.regs
        v = const_value(self.img, i, pc)
        if v is not None:
            r = 0 if name == 'mova' else n
            if r == 15:
                hit('sp-switch', pc, 'R15 set to a constant 0x%08X' % v)
                st.sp = None
            regs[r] = ('code', v) if self.kind_code(v) else ('k', v)
            return
        # stores through R15 or an R15-based register
        if name in STORE_SIZE or name == 'movl_s_disp' or name in ('movb_s_disp', 'movw_s_disp'):
            base = self.base_off(st, n)
            src = 0 if name in ('movb_s_disp', 'movw_s_disp') else m
            if name in STORE_SIZE:
                size = STORE_SIZE[name]
                if name.endswith('_dec'):
                    off = None if base is None else base - size
                    self.set_base(st, n, -size)
                else:
                    off = base
            else:
                size = 4 if name == 'movl_s_disp' else (1 if name == 'movb_s_disp' else 2)
                off = None if base is None else base + i.imm * size
            val = regs.get(src) if src != 15 else ('sp', st.sp)
            if off is not None:
                if off >= 0:
                    hit('writes-caller', pc, 'stores r%d at entry R15%+d' % (src, off), off)
                if val and val[0] == 'code' and val[1] not in self.entries:
                    hit('code-addr-push', pc, 'stores code address 0x%08X at entry R15%+d' % (val[1], off))
            elif val and val[0] == 'pr':
                hit('pr-saved-mem', pc, 'stores its entry PR (r%d) through r%d' % (src, n))
            return
        if name in SYS_STORE_DEC:
            base = self.base_off(st, n)
            if name == 'stsl_pr':
                if base is None:
                    hit('pr-saved-mem', pc, 'sts.l pr,@-r%d (not the stack)' % n)
                elif st.pr == 'entry':
                    st.slot = base - 4
            self.set_base(st, n, -4)
            return
        if name in SYS_LOAD_INC:
            base = self.base_off(st, n)
            if n == 15 and base is not None and base >= 0:
                hit('pops-caller', pc, '%s pops the word at entry R15%+d' % (name, base), base)
            if name == 'ldsl_pr':
                if base is None and n == 15:
                    st.pr = 'mixed'   # the stack at a run-time depth (alloca): not followed
                elif base is None:
                    hit('pr-from-mem', pc, 'lds.l @r%d+,pr (not the stack)' % n)
                    st.pr = 'own'
                elif st.slot is not None and base == st.slot:
                    st.pr = 'entry'
                else:
                    hit('pr-from-mem', pc, 'lds.l @r%d+,pr from entry R15%+d (PR saved at %s)' % (
                        n, base, '%+d' % st.slot if st.slot is not None else 'no slot'), base)
                    st.pr = 'own'
            self.set_base(st, n, 4)
            return
        if name in LOAD_INC:
            base = self.base_off(st, m)
            if m == 15 and base is not None and base >= 0:
                hit('pops-caller', pc, 'mov @r15+,r%d pops the word at entry R15%+d' % (n, base), base)
            if n == 15:
                hit('sp-switch', pc, 'R15 loaded from memory (@r%d+)' % m)
            self.set_base(st, m, LOAD_INC[name])
            self.write(st, n, None)
            return
        if name == 'fmov_s_dec':
            self.set_base(st, n, -(8 if st.sz else 4))
            return
        if name == 'fmov_l_inc':
            base = self.base_off(st, m)
            if m == 15 and base is not None and base >= 0:
                hit('pops-caller', pc, 'fmov @r15+ pops the word at entry R15%+d' % base, base)
            self.set_base(st, m, 8 if st.sz else 4)
            return
        if name == 'fschg':
            st.sz ^= 1
            return
        if name == 'lds_fpscr' or name == 'ldsl_fpscr':
            st.sz = 0
        if name == 'sts_pr':
            self.write(st, n, ('pr',) if st.pr == 'entry' else None)
            return
        if name == 'lds_pr':
            val = regs.get(m)
            if val == ('pr',):
                st.pr = 'entry'
            else:
                what = 'code address 0x%08X' % val[1] if val and val[0] == 'code' else 'r%d' % m
                hit('pr-from-reg', pc, 'lds %s,pr' % what)
                st.pr = 'own'
            return
        if name == 'mov':
            src = ('sp', st.sp) if m == 15 and st.sp is not None else regs.get(m)
            if n == 15:
                if src and src[0] == 'sp':
                    st.sp = src[1]
                else:
                    hit('sp-switch', pc, 'mov r%d,r15 (not R15-based)' % m)
                    st.sp = None
                return
            self.write(st, n, src)
            return
        if name == 'add_imm':
            if n == 15:
                st.sp = None if st.sp is None else st.sp + i.simm8
            else:
                val = regs.get(n)
                self.write(st, n, (val[0], val[1] + i.simm8) if val and val[0] in ('sp',) else None)
            return
        if name == 'add' and n == 15:
            val = regs.get(m)
            if val and val[0] == 'k' and st.sp is not None:
                st.sp += val[1] - (1 << 32) if val[1] & 0x80000000 else val[1]
            else:
                hit('sp-alloca', pc, 'add r%d,r15 (a frame of run-time size)' % m)
                st.sp = None
            return
        if name == 'sub' and n == 15:
            hit('sp-alloca', pc, 'sub r%d,r15 (a frame of run-time size)' % m)
            st.sp = None
            return
        if name in ('movl_l_disp', 'movl_l', 'movw_l', 'movb_l', 'movl_l_r0', 'movw_l_r0', 'movb_l_r0'):
            dest = n   # mov.l @(R0,Rm),Rn and the others: Rn
            if dest == 15:
                hit('sp-switch', pc, 'R15 loaded from memory')
                st.sp = None
                return
            self.write(st, dest, None)
            return
        if name in WRITES_R0:
            self.write(st, 0, None)
            return
        if name in FPU_NO_GPR or name in N_NOT_DEST:
            return
        if name.startswith(('stc', 'sts')) or name not in N_NOT_DEST:
            if n == 15:
                hit('sp-switch', pc, '%s writes R15' % name)
                st.sp = None
                return
            self.write(st, n, None)

    def set_base(self, st, r, d):
        if r == 15:
            st.sp = None if st.sp is None else st.sp + d
        else:
            v = st.regs.get(r)
            if v and v[0] == 'sp':
                st.regs[r] = ('sp', v[1] + d)
            else:
                st.regs.pop(r, None)

    def write(self, st, r, val):
        if r == 15:
            return
        if val is None:
            st.regs.pop(r, None)
        else:
            st.regs[r] = val


def load_list(path):
    out = {}
    if path and os.path.exists(path):
        for line in open(path):
            body, _, note = line.partition('#')
            body = body.strip()
            if body:
                try:
                    out[int(body.split()[0], 16)] = note.strip()
                except ValueError:
                    pass
    return out


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument('binary')
    ap.add_argument('--game', default='')
    ap.add_argument('--all', action='store_true', help='list rts-pr-call and depth-join too')
    ap.add_argument('--csv', default='')
    ap.add_argument('--baseline', default='',
                    help='reviewed functions (config/<game>/stack_pr_reviewed.txt): exit 1 if a function is flagged '
                         '(the first eight kinds) that is neither there nor in unwinds.txt / returns_twice.txt')
    args = ap.parse_args(argv[1:])
    cdir = os.path.join(ROOT, 'config', args.game) if args.game else os.path.join(ROOT, 'config')
    if not os.path.isfile(args.binary):
        print('SKIP: no boot file %s' % args.binary)
        return 77
    img = Image(open(args.binary, 'rb').read())
    seeds = {img.base}
    for fn in ('seeds.txt', 'extra_functions.txt', 'pointer_functions.txt'):
        seeds |= set(load_list(os.path.join(cdir, fn)))
    funcs = discover(img, seeds, log=lambda *a: None)
    hle = load_list(os.path.join(cdir, 'hle.txt'))
    unwinds = load_list(os.path.join(cdir, 'unwinds.txt'))
    twice = load_list(os.path.join(cdir, 'returns_twice.txt'))
    callers = {}
    for e, f in funcs.items():
        for t in f.all_targets():
            callers.setdefault(t, set()).add(e)
    sc = Scan(img, funcs)
    sc.code = set()
    for f in funcs.values():
        sc.code.update(a for a, i in f.stream.items() if i is not None)
    kinds = STRONG + (WEAK if args.all else ())
    sc.edges = []
    all_hits = {e: sc.function(funcs[e]) for e in sorted(funcs) if e not in hle}
    # a tail target entered with FPSCR.SZ set (fmov moves 8 bytes): scanned again so
    sz_in = {}
    for src, t, sp, sz in sc.edges:
        if t is not None:
            sz_in.setdefault(t, set()).add(sz)
    for t, szs in sz_in.items():
        if szs == {1} and t in all_hits:
            sc.edges = [x for x in sc.edges if x[0] != t]
            all_hits[t] = sc.function(funcs[t], 1)
    # Frames shared along tail edges.  The compiler's switch cases, shared
    # epilogues and register-restore tails become functions of their own (a
    # branch or jmp reaches them from more than one place), but they run on
    # the frame of the function that was called: they are entered by a
    # branch with that frame pushed, pop it and rts.  base[g]: R15 at g's
    # entry as an offset from the called function's entry R15, over every
    # path of tail edges from a called function (0 at a call).  A function
    # entered only through a register (jmp @rn: SHC's move ladders) gets the
    # offsets of the register jumps that leave a frame pushed.
    called = set()
    for f in funcs.values():
        called |= f.calls
    roots = called | {img.base}
    base = {e: {0} for e in roots if e in all_hits}
    reg_jumps = {sp for src, t, sp, sz in sc.edges if t is None and sp not in (0, None)}
    edges = [(src, t, sp) for src, t, sp, sz in sc.edges if t is not None and t in all_hits]
    # resume points: the instruction after a call to a returns-twice function
    # (returns_twice.txt) is entered again later, on that function's frame
    resume = set()
    for f in funcs.values():
        for pc, i in f.stream.items():
            if i is not None and i.name in ('bsr', 'jsr'):
                tgt = pc + 4 + i.sdisp12 * 2 if i.name == 'bsr' else None
                if tgt is None:
                    # jsr @rn: the target the translator resolved (f.calls) is not per site; use the literal
                    for back in range(2, 64, 2):
                        j = f.stream.get(pc - back) or f.slots.get(pc - back)
                        if j is not None and j.name == 'movl_pc' and j.n == i.n:
                            tgt = const_value(img, j, pc - back)
                            break
                if tgt in twice:
                    resume.add(pc + 4)
    # and any entry nothing branches to or calls that sits right after a call
    # (a return address used as an entry: the coroutines' resume points, whose
    # jsr r10 loads the address hundreds of instructions earlier)
    targeted = {t for f in funcs.values() for t in f.all_targets()}
    for e in all_hits:
        if e not in targeted:
            j = img.insn(e - 4)
            if j is not None and j.name in ('jsr', 'bsr', 'bsrf'):
                resume.add(e)
    by_reg = set()
    for e in all_hits:
        if e not in targeted and e != img.base:
            # entered only through a register: a function pointer (a frame of
            # its own) or a jmp @rn that left a frame pushed (SHC's move ladders)
            base[e] = set(reg_jumps) | {0}
            by_reg.add(e)
    changed = True
    rounds = 0
    while changed and rounds < 64:
        changed, rounds = False, rounds + 1
        for src, t, sp in edges:
            for b in list(base.get(src, ())):
                v = None if b is None or sp is None else b + sp
                s = base.setdefault(t, set())
                if v not in s and len(s) < 16:
                    s.add(v)
                    changed = True

    def balanced(e, h):
        """the hit is the normal use of a frame that a tail edge brought in"""
        k, pc, text, data = h
        if k == 'jmp-moved' and data[0] is not None and data[0] in all_hits:
            return True   # its target is checked with the frame this jump brings
        if e in resume and k in ('pops-caller', 'pr-from-mem', 'rts-moved', 'writes-caller'):
            return True   # a resume point runs on its function's frame (returns_twice.txt)
        bs = base.get(e) or {0}
        if None in bs or bs == {0}:
            return False
        # entered only through a register: one of the register jumps that left a frame pushed
        test = any if e in by_reg else all
        if k == 'rts-moved':
            return test(b + data == 0 for b in bs)
        if k == 'jmp-moved':
            return data[0] is None or data[0] in all_hits   # its target is checked with the frame it brings
        if k in ('pops-caller', 'writes-caller', 'pr-from-mem') and data is not None:
            return test(b + data < 0 for b in bs)   # inside the called function's own frame
        return False
    rows = []
    counts = {}
    n_shared = 0
    for e, hits in all_hits.items():
        keep = []
        for h in hits:
            if h[0] not in kinds:
                continue
            if balanced(e, h):
                n_shared += 1
                continue
            keep.append(h)
        if not keep:
            continue
        ks = sorted({h[0] for h in keep}, key=kinds.index)
        for k in ks:
            counts[k] = counts.get(k, 0) + 1
        known = []
        if e in unwinds:
            known.append('unwinds.txt')
        if e in twice:
            known.append('returns_twice.txt')
        bs = base.get(e) or {0}
        if bs != {0}:
            known.append('frame-in ' + '/'.join('?' if b is None else '%+d' % b for b in sorted(bs, key=lambda b: (b is None, b or 0))))
        rows.append((e, ks, keep, known, len(callers.get(e, ()))))
    nhle = len([e for e in funcs if e in hle])
    print('scan_stack_pr: %d functions translated (%d HLE skipped), %d flagged' % (len(funcs) - nhle, nhle, len(rows)))
    print('  balanced uses of a frame brought in by a tail edge or a resume (not listed): %d' % n_shared)
    print('  resume points (a return address used as an entry: coroutines, returns_twice.txt): %d' % len(resume))
    for k in kinds:
        print('  %-15s %d' % (k, counts.get(k, 0)))
    for e, ks, hits, known, nc in rows:
        print('0x%08X  %-40s callers %-4d %s' % (e, ','.join(ks), nc, ' '.join(known) or '-'))
        for k, pc, text, data in sorted(hits, key=lambda h: h[1])[:6]:
            print('    0x%08X %-15s %s' % (pc, k, text))
        if len(hits) > 6:
            print('    ... %d more' % (len(hits) - 6))
    if args.csv:
        with open(args.csv, 'w', newline='\n') as fo:
            fo.write('function,kinds,callers,known,first_pc,first_note\n')
            for e, ks, hits, known, nc in rows:
                k, pc, text, data = sorted(hits, key=lambda h: h[1])[0]
                fo.write('0x%08X,%s,%d,%s,0x%08X,"%s"\n' % (e, ' '.join(ks), nc, ' '.join(known), pc, text))
    if args.baseline:
        reviewed = load_list(args.baseline)
        new = [e for e, ks, hits, known, nc in rows
               if any(k in STRONG for k in ks) and e not in reviewed and e not in unwinds and e not in twice]
        gone = [e for e in reviewed if e not in {r[0] for r in rows}]
        for e in new:
            print('NEW: 0x%08X is flagged and not reviewed (%s): an unwind, a returns-twice function, or add it '
                  'to %s with why it is safe' % (e, args.baseline, args.baseline))
        for e in gone:
            print('note: 0x%08X is reviewed but no longer flagged' % e)
        print('scan_stack_pr: %s' % ('FAIL: %d new' % len(new) if new else 'PASS: every flagged function is known'))
        return 1 if new else 0
    return 0

if __name__ == '__main__':
    sys.exit(main(sys.argv))
