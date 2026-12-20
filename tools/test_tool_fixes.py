"""Unit tests for the test tools' own logic (ctest tool_fixes), the fixes of
the 2026-12-15 code review: quickmenu_equiv.py's run environment (D-7),
d2_route_check.py's coverage map names (D-8), d2_corpus_check.py's script
length (D-10), check_game_split.py's scan (D-11)."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import quickmenu_equiv  # noqa: E402
import d2_route_check  # noqa: E402
import d2_corpus_check  # noqa: E402
import check_game_split  # noqa: E402
import assists_lists_check  # noqa: E402
import build_flavor  # noqa: E402

FAILS = []


def check(cond, what):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        FAILS.append(what)


def test_quickmenu_env():
    env = quickmenu_equiv.child_env({"PATH": "p", "ILLBLEED_GDI": "d.gdi", "ILLBLEED_INI": "x.ini",
                                     "ILLBLEED_WINDOW": "1"})
    check(env.get("ILLBLEED_GDI") == "d.gdi", "quickmenu_equiv: ILLBLEED_GDI kept for the runs (D-7)")
    check("ILLBLEED_INI" not in env and "ILLBLEED_WINDOW" not in env, "quickmenu_equiv: other ILLBLEED_ settings dropped")
    check(env.get("PATH") == "p", "quickmenu_equiv: the rest of the environment kept")


def test_coverage_name():
    n = d2_route_check.coverage_name
    a = n("tools/input_scripts/d2_modern_move.txt", "/tmp/x", "run", "d2_modern_move_fp")
    b = n("tools/input_scripts/d2_modern_move.txt", "/tmp/y", "run", "d2_modern_move_cut")
    check(a != b, "route_check: two tests sharing a script keep a coverage map each (D-8): %s, %s" % (a, b))
    check(n("s/d2_movie_skip.txt", "/w", "run", "d2_movie_skip") == "d2_movie_skip-run.txt",
          "route_check: a test named as its script: one name")
    check(n("s/d2_movie_skip.txt", "/w", "prep") == "d2_movie_skip-prep.txt", "route_check: no test name: as before")
    check(n("/w/route.txt", "/tmp/d2check_1/", "run", "t") == "t-d2check_1-run.txt", "route_check: a route.txt: its folder")
    s = d2_route_check.expect_spec
    check(s("2:movie skipped") == (2, False, "movie skipped"), "route_check: --expect N:REGEX, at least N")
    check(s("=1:quick load") == (1, True, "quick load"), "route_check: --expect =N:REGEX, exactly N (qm_assist_lr_d2)")
    check(s("v620 close -> menu") == (1, False, "v620 close -> menu"), "route_check: --expect REGEX, at least 1")


def test_corpus_script():
    e = d2_corpus_check.script_end
    check(e(["60 - 120", "+0 - 90 y=-1"]) == 270, "corpus: N then +N presses end where input_script.h says")
    check(e(["10 A", "wait 5", "3 B 2"]) == 24, "corpus: wait moves the base (10+4, +5, +3, 2 frames)")
    check(e(["log x", "dump-ram r.bin"]) == 0, "corpus: items without a press take no time")
    default_end = e(d2_corpus_check.DEFAULT_SEGMENT.splitlines())
    for body, what in (([], "no usable input line"), (["30 A"], "a short input")):
        s = d2_corpus_check.build_script(body, 1800)
        check(s[-1] == "exit 0" and e(s[4:-1]) >= 1800, "corpus: %s runs the full --vblanks (D-10)" % what)
    s = d2_corpus_check.build_script([], 1800)
    check(any("y=-1" in ln for ln in s), "corpus: no usable input: the default segment (D-10)")
    check(e(d2_corpus_check.build_script([], 300)[4:-1]) >= default_end, "corpus: a segment longer than --vblanks is kept whole")


def test_game_split():
    t = check_game_split.game_tests
    check(len(t("#define IS_D2 (g_sh4rt_game == SH4RT_GAME_D2)\n")) == 1, "game_split: a game test in a #define (D-11)")
    check(len(t("if (game_ops() == &game_ops_d2) x();\n")) == 1, "game_split: a comparison with a game's descriptor (D-11)")
    check(len(t('if (!strcmp(game_text_get()->id, "d2")) x();\n')) == 1, "game_split: a game id string compared (D-11)")
    check(t('/* g_sh4rt_game */ x = "SH4RT_GAME_D2"; // strcmp(id, "d2")\n') == [], "game_split: comments and strings ignored")
    check(t('if (!strcmp(name, "d2_wide")) x();\n') == [], "game_split: a string that only starts like an id is no test")
    c = check_game_split.module_calls
    check(len(c("x = cheats_player_free(c);\nd2_wide_2d_layer(z);\nill_wide_vblank(c);\n")) == 3,
          "game_split: game module calls seen (D-11)")
    check(c("/* cheats_read(c) */ y = \"d2_x(\";\n") == [], "game_split: module names in comments and strings ignored")
    import tempfile
    with tempfile.TemporaryDirectory() as d:
        with open(os.path.join(d, "shared.c"), "w") as f:
            f.write("void f(void) { cheats_read(0, 0); }\n")
        with open(os.path.join(d, "game_x.c"), "w") as f:
            f.write("int g(void) { return g_sh4rt_game == SH4RT_GAME_D2 && d2_x(); }\n")
        fails, notes = check_game_split.scan([d], ["game_x.c"], {}, {})
        check(any("shared.c: 1 game module call" in x for x in fails), "game_split: an unwaived module call fails")
        fails, notes = check_game_split.scan([d], ["game_x.c"], {}, {"shared.c": 1})
        check(not fails and not notes, "game_split: a calls waiver allows it; a game's own file is skipped")
        fails, notes = check_game_split.scan([d], ["game_x.c"], {}, {"shared.c": 2})
        check(any("lower it" in x for x in notes), "game_split: a calls waiver larger than needed is reported")


def test_assists_lists():
    import tempfile
    ov = ('static void page_s_access() {\n    if (int na = game_assists(&ga)) {\n        return;\n    }\n'
          '    opt_toggle("Invincibility", &o->cheat_invincible, "cheat_invincible", "x");\n}\n'
          'static int *const k_assists[] = {&g_hostopt.cheat_invincible, &g_hostopt.cheat_no_encounters};\n'
          'static const char *const k_assist_names[] = {"Invincibility", "No random encounters"};\n')
    table = ('static const game_assist k_x[] = {\n    {"No random encounters", "cheat_no_encounters", "d", "l", '
             '&g_hostopt.cheat_no_encounters, 0},\n};\n')
    c = assists_lists_check.check
    with tempfile.TemporaryDirectory() as d:
        with open(os.path.join(d, "game_x.c"), "w") as f:
            f.write(table)
        check(c(ov, d)[0] == [], "assists_lists: Settings' list, the notice and a game's table agree (C-4)")
        check(c(ov.replace('"No random encounters"}', '"No encounters"}'), d)[0] != [],
              "assists_lists: a table label the notice names otherwise fails")
        check(c(ov.replace(", &g_hostopt.cheat_no_encounters}", "}").replace(', "No random encounters"}', "}"), d)[0] != [],
              "assists_lists: a table entry missing from the notice fails")
        with open(os.path.join(d, "game_x.c"), "w") as f:
            f.write("")
        check(c(ov, d)[0] != [], "assists_lists: a notice entry no page shows fails")


def test_build_flavor():
    import tempfile
    o = build_flavor.optimised
    check(o("llvm-mingw Clang 21.1.7, ThinLTO, PGO 1a2b3c4d"), "build_flavor: llvm-mingw + ThinLTO + a profile is the release build")
    check(not o("clang-cl 23.1.7, no LTO, no PGO"), "build_flavor: the plain clang-cl build is not")
    check(not o("llvm-mingw Clang 21.1.7, ThinLTO, PGO instrumented"), "build_flavor: the training build is not")
    check(not o("llvm-mingw Clang 21.1.7, no LTO, PGO 1a2b3c4d"), "build_flavor: without ThinLTO it is not")
    check(not o(""), "build_flavor: an exe from before the marker is not")
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, "x.exe")
        with open(p, "wb") as f:
            f.write(b"MZ\0\0junk" + build_flavor.MARK + b"llvm-mingw Clang 21.1.7, ThinLTO, PGO 0badc0de\0tail")
        check(build_flavor.read(p) == "llvm-mingw Clang 21.1.7, ThinLTO, PGO 0badc0de", "build_flavor: read from the exe's bytes")
        with open(p, "wb") as f:
            f.write(b"MZ no marker")
        check(build_flavor.read(p) == "", "build_flavor: no marker: empty")


def test_release_tree_gate():
    """make_release.py --game d2 (code review D2-2 N8): the tree gate fails the
    build (a dirty tree, no tag, a tag or VERSION that differs), placeholders
    may still warn; --version=X counts as given; every disc's folder is a
    private path (N10)"""
    import shutil
    import subprocess
    import tempfile
    import make_release as mr
    check(mr.version_given(["--game", "d2", "--version=0.5.8"]) and mr.version_given(["--version", "1"]) and
          not mr.version_given(["--game", "d2"]), "make_release: --version=X and --version X are both seen (N8)")
    if not shutil.which("git"):
        print("skip  make_release tree gate: no git")
        return
    d = tempfile.mkdtemp(prefix="relgate-")
    old_root = mr.ROOT
    try:
        def git(*a):
            subprocess.run(["git", "-C", d] + list(a), check=True, capture_output=True)
        git("init", "-q")
        git("config", "user.email", "t@example.invalid")
        git("config", "user.name", "t")
        git("config", "commit.gpgsign", "false")
        git("config", "tag.gpgsign", "false")
        os.makedirs(os.path.join(d, "config", "d2"))
        vf = os.path.join(d, "config", "d2", "VERSION")
        with open(vf, "w") as f:
            f.write("9.9.9\n")
        with open(os.path.join(d, "CHANGELOG.md"), "w") as f:
            f.write("# Changelog\n\n## Unreleased\n\n### v9.9.9\n\n- x\n")
        with open(os.path.join(d, "README.md"), "w") as f:
            f.write("no version line\n")
        git("add", "-A")
        git("commit", "-q", "-m", "x")
        mr.ROOT = d

        def fails(version):
            g = mr.Gate(True)
            mr.gate_tree(g, version, True, vf)
            return g.fails
        check(fails("9.9.9") and any("not tagged" in m for m in fails("9.9.9")), "release gate (d2): untagged HEAD fails")
        git("tag", "v9.9.9")
        check(fails("9.9.9") == [], "release gate (d2): tagged, clean, VERSION and ### heading agree: no failure (%s)" % fails("9.9.9"))
        check(any("VERSION" in m for m in fails("9.9.10")), "release gate (d2): a version VERSION does not say fails")
        with open(os.path.join(d, "stray.txt"), "w") as f:
            f.write("x")
        check(any("not clean" in m for m in fails("9.9.9")), "release gate (d2): a dirty tree fails, not warns")
        n = mr.private_needles(d, [os.path.join(d, "Disc 1", "a.gdi"), os.path.join(d, "Disc 4", "d.gdi")])
        check(any(b"disc 4" in x for x, _ in n), "make_release: every disc's folder is a private path (N10)")
    finally:
        mr.ROOT = old_root
        shutil.rmtree(d, ignore_errors=True)


def main():
    test_release_tree_gate()
    test_build_flavor()
    test_quickmenu_env()
    test_coverage_name()
    test_corpus_script()
    test_game_split()
    test_assists_lists()
    print("test_tool_fixes: %s" % ("FAIL (%d)" % len(FAILS) if FAILS else "all passed"))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
