# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# Primitives shared by the gate scripts. Sourced, never executed:
#   . "$(dirname "$0")/../lib/gate.sh"
# POSIX sh (dash-clean), because /bin/sh is dash on the CI images.

# The locale, for every gate, set before any of them reads anything. Two things a gate reads
# stop meaning what it expects under a UTF-8 locale. Binutils, cmake and the compilers
# translate their headings and diagnostics, so a host readelf answers `Fichier:` where a member
# slicer keys on `File:` and the slice comes back empty. And awk's length(), substr() and
# index() count characters under gawk, so a capture carrying one invalid sequence shifts every
# offset the byte-exact matchers below compute. Collation follows: `sort` order and a `grep`
# range are locale-dependent too.
LC_ALL=C
export LC_ALL

# The line every fatal report opens with (KDIAG_FATAL, include/kickos/diag.h), as an ERE, which
# tests/cmake/kickos_tests.cmake also registers as a ctest FAIL_REGULAR_EXPRESSION. An empty one
# would match nothing, so every panic gate in the suite would silently stop failing.
KOS_PANIC_RE="$(cat "$(dirname "$0")/../lib/panic.ere")"
if [ -z "$KOS_PANIC_RE" ]; then
    echo "FAIL: tests/lib/panic.ere is empty or unreadable; every panic gate would pass" >&2
    exit 1
fi

# The Python a gate runs reads the sources, and writes no bytecode beside them.
export PYTHONDONTWRITEBYTECODE=1

fail() { echo "FAIL: $*" >&2; exit 1; }

# A finding collected rather than fatal, so one run names them all. It sets the caller's `rc`,
# which the caller declares and exits on. A broken tool takes fail()'s hard exit instead.
bad() { echo "FAIL: $*" >&2; rc=1; }

# A literal tab, for `while IFS="$TAB" read -r ...` over tab-separated records. Not $'\t':
# that is a bashism, and dash sets IFS to the three characters $ \ t instead, so every field
# splits on those. `dash -n` passes it and a gate whose records mis-split goes vacuous rather
# than loud, so only a run under dash shows it.
TAB="$(printf '\t')"

# One handler for the whole library, because a second `trap ... EXIT` replaces the first and
# would drop whatever the earlier owner registered. Three owners register here: the scratch
# directory, a polled image's child and a UEFI boot's directory.
#
# The signals are trapped beside EXIT, so an interrupted run still stops its emulator. A ctest
# TIMEOUT is a SIGKILL, which no trap sees. Each signal arm exits, and the EXIT arm then runs the
# handler a second time, so the handler clears every record it acts on.
KOS_TRASH_DIR=""
KOS_TRASH_OWNER=""
KOS_TRASH_FILE=""
KOS_CHILD_PID=""
KOS_BOOT_DIR=""

kos_drop_boot_dir() {
    if [ -n "$KOS_BOOT_DIR" ]; then
        _kd_d="$KOS_BOOT_DIR"
        KOS_BOOT_DIR=""
        rm -rf "$_kd_d"
    fi
}

# The PID of the shell running it, a subshell's own where `$$` names its parent's. The builtin
# opens /proc/self in this process; a command substitution would read its own.
kos_shell_pid() {
    KOS_SHELL_PID=""
    read -r KOS_SHELL_PID _ksp_rest 2>/dev/null < /proc/self/stat
}

kos_cleanup() {
    kos_stop_child
    kos_drop_boot_dir
    if [ -n "$KOS_TRASH_FILE" ]; then
        _kc_f="$KOS_TRASH_FILE"
        KOS_TRASH_FILE=""
        rm -f "$_kc_f" "$_kc_f.whole"
    fi
    # A subshell that registers the handler inherits the record, not the directory.
    kos_shell_pid
    if [ -n "$KOS_TRASH_DIR" ] && [ "$KOS_SHELL_PID" = "$KOS_TRASH_OWNER" ]; then
        _kc_d="$KOS_TRASH_DIR"
        KOS_TRASH_DIR=""
        rm -rf "$_kc_d"
    fi
}

kos_trap() {
    trap 'kos_cleanup' EXIT
    trap 'kos_cleanup; exit 130' INT
    trap 'kos_cleanup; exit 143' TERM
    trap 'kos_cleanup; exit 129' HUP
}

# Whether process <pid> leads a process group, not this script's own.
kos_leads_group() { # <pid>
    read -r _lg_stat 2>/dev/null < /proc/self/stat
    # The state, the parent and the group follow the command name, which may hold spaces.
    # shellcheck disable=SC2086
    set -- "$1" ${_lg_stat##*) }
    [ "$1" != "$4" ] && kill -0 "-$1" 2>/dev/null
}

# Signal the group <pid> leads, else <pid> alone. Signal 0 asks whether anything is left of it.
kos_signal_child() { # <signal> <pid>
    if kos_leads_group "$2"; then
        kill "-$1" "-$2" 2>/dev/null
    else
        kill "-$1" "$2" 2>/dev/null
    fi
}

# Stop the recorded child, and the group it leads, within a bound. `wait` on a child that ignores
# SIGTERM never returns, so a plain kill-then-wait leaves the advertised timeout unenforced, which
# is worse than no timeout at all because every caller trusts it. SIGTERM first, so the emulator
# flushes what it has written; SIGKILL once the grace runs out, and that one cannot be ignored, so
# the `wait` below it terminates. By recorded pid: `pgrep -f` matches this script's own command
# line, so a pattern kill takes the gate down with the emulator.
KOS_STOP_TICKS=15

kos_stop_child() {
    if [ -z "$KOS_CHILD_PID" ]; then
        return
    fi
    _sc="$KOS_CHILD_PID"
    kos_signal_child TERM "$_sc"
    _sc_n=0
    while [ "$_sc_n" -lt "$KOS_STOP_TICKS" ]; do
        if ! kos_signal_child 0 "$_sc"; then
            break
        fi
        sleep 0.2
        _sc_n=$((_sc_n + 1))
    done
    kos_signal_child KILL "$_sc"
    wait "$_sc" 2>/dev/null
    # Last, so that a signal trapped during the grace stops the child again rather than leave it.
    KOS_CHILD_PID=""
}

# TMP: a fresh directory, removed on exit, from the mktemp template <template> if given.
scratch_dir() { # [<template>]
    TMP="$(mktemp -d ${1:+"$1"})" || fail "mktemp -d ${1:-} failed"
    KOS_TRASH_DIR="$TMP"
    kos_shell_pid
    KOS_TRASH_OWNER="$KOS_SHELL_PID"
    kos_trap
}

# An own-image partition whose second node drives the emulator's second UART: run_image then writes
# serial 1 to $TMP/serial1 (scratch_dir first), and serial1_out reads it.
serial1_capture() {
    QEMU_EXTRA="${QEMU_EXTRA:-} -serial mon:stdio -serial file:$TMP/serial1"
}

serial1_out() {
    tr -d '\r' < "$TMP/serial1" 2>/dev/null
}

# A tool that produced nothing leaves every grep below it vacuously satisfied.
require_nonempty() {
    if [ ! -s "$1" ]; then
        fail "$2"
    fi
}

# Of the programs linked into <elf>, one or more carry the chip's engine of the driver class <class>,
# <clients> the messages to a service of it, and none both: a program carries only what it opens with.
# A program's symbols are those of its own ELF, or, where one ELF holds them all, of its text section.
require_one_way_each() { # <nm> <elf> <class> <clients>
    _owe_engines=0
    _owe_clients=0
    _owe_n=0
    while [ -f "$2.kimg/image$_owe_n.map" ]; do
        if [ -f "$2.kimg/image$_owe_n.elf" ]; then
            tool_out "$TMP/one_way" ' [Tt] ' "$1" "$2.kimg/image$_owe_n.elf"
        else
            tool_out "$TMP/one_way.all" "[.]kickos_image${_owe_n}_text" "$1" -f sysv "$2"
            grep "[.]kickos_image${_owe_n}_text" "$TMP/one_way.all" > "$TMP/one_way"
        fi
        _owe_e="$(grep -c "_ZN6kickos${#3}${3}6engine" "$TMP/one_way")" || _owe_e=0
        _owe_c="$(grep -c "_ZN6kickos${#3}${3}5proxy" "$TMP/one_way")" || _owe_c=0
        if [ "$_owe_e" -ne 0 ] && [ "$_owe_c" -ne 0 ]; then
            fail "image $_owe_n of $2 carries the $3 engine and the messages to a $3 service"
        fi
        [ "$_owe_e" -eq 0 ] || _owe_engines=$((_owe_engines + 1))
        [ "$_owe_c" -eq 0 ] || _owe_clients=$((_owe_clients + 1))
        _owe_n=$((_owe_n + 1))
    done
    [ "$_owe_engines" -ne 0 ] || fail "no program of $2 carries the $3 engine"
    [ "$_owe_clients" -eq "$4" ] || fail "$_owe_clients program(s) of $2 carry the messages to a $3 service, not $4"
}

# An image's link maps, one per line to <outfile>: its final link's <map>, then the map of each
# image that link placed, image<n>.map beside the kickos_image<n>.o it loads, in the output's
# per-image folder (tools/image-link.py). An image object with no map beside it is refused: the
# inputs it was linked from would go unread.
image_map_set() { # <map> <outfile>
    printf '%s\n' "$1" > "$2"
    grep -E '^LOAD .*/kickos_image[0-9]+\.o$' "$1" | sed 's|^LOAD ||' > "$2.o" || true
    while IFS= read -r _ims_o; do
        _ims_n="$(printf '%s\n' "$_ims_o" | sed 's|.*/kickos_image\([0-9]*\)\.o$|\1|')"
        _ims_map="$(dirname "$_ims_o")/image$_ims_n.map"
        [ -f "$_ims_map" ] || fail "$1 loads image $_ims_n and no map of it is beside it: $_ims_map"
        printf '%s\n' "$_ims_map" >> "$2"
    done < "$2.o"
    rm -f "$2.o"
}

# The object each image's own link wrote before it made its symbols local, one per line to
# <outfile>: image<n>.raw.o beside the kickos_image<n>.o the final link's <map> loads
# (tools/image-link.py). A loaded image object with none beside it is refused.
image_raw_set() { # <map> <outfile>
    : > "$2"
    grep -E '^LOAD .*/kickos_image[0-9]+\.o$' "$1" | sed 's|^LOAD ||' > "$2.o" || true
    while IFS= read -r _irs_o; do
        _irs_n="$(printf '%s\n' "$_irs_o" | sed 's|.*/kickos_image\([0-9]*\)\.o$|\1|')"
        _irs_raw="$(dirname "$_irs_o")/image$_irs_n.raw.o"
        [ -f "$_irs_raw" ] || fail "$1 loads $_irs_o and the object its link wrote is not beside it: $_irs_raw"
        printf '%s\n' "$_irs_raw" >> "$2"
    done < "$2.o"
    rm -f "$2.o"
}

# An image's ELF files, one per line to <outfile>: <elf>, then image<n>.elf beside each
# kickos_image<n>.o <map>'s link loads, for an image that is a program of its own link
# (tools/image-link.py --embed), whose symbols are in that file alone.
image_elf_set() { # <elf> <map> <outfile>
    printf '%s\n' "$1" > "$3"
    grep -E '^LOAD .*/kickos_image[0-9]+\.o$' "$2" | sed 's|^LOAD ||' > "$3.o" || true
    while IFS= read -r _ies_o; do
        _ies_n="$(printf '%s\n' "$_ies_o" | sed 's|.*/kickos_image\([0-9]*\)\.o$|\1|')"
        _ies_elf="$(dirname "$_ies_o")/image$_ies_n.elf"
        if [ -f "$_ies_elf" ]; then
            printf '%s\n' "$_ies_elf" >> "$3"
        fi
    done < "$3.o"
    rm -f "$3.o"
}

# The working directory a source-tree gate needs, which ctest sets through WORKING_DIRECTORY
# and a hand run does not. <prose> names the directory in the refusal for a gate that was
# handed one rather than run in it.
require_repo_root() { # [<prose>]
    _rr="${1:-run from the repo root (see WORKING_DIRECTORY)}"
    [ -f CMakeLists.txt ] || fail "$_rr"
    # `.git` is a file in a git worktree, not a directory, so -d alone fails every worktree.
    [ -d .git ] || [ -f .git ] || fail "$_rr (no .git here)"
}

# compose_python runs Python under <tool>'s uv.lock as committed (`--locked` refuses a stale lock
# rather than rewriting it), its environment and scratch under <state>, so a run writes nothing
# into the source tree. A missing uv FAILS: what the tool checks is then unchecked, not clean.
compose_env() { # <tool> <state>
    command -v uv >/dev/null 2>&1 \
        || fail "uv not found on PATH; tools/compose runs under uv (https://docs.astral.sh/uv/)"
    mkdir -p "$2/tmp" || fail "cannot create $2"
    COMPOSE_TOOL="$1"
    UV_PROJECT_ENVIRONMENT="$2/venv"
    UV_PYTHON_DOWNLOADS=never
    PYTHONPATH="$1"
    TMPDIR="$2/tmp"
    export UV_PROJECT_ENVIRONMENT UV_PYTHON_DOWNLOADS PYTHONPATH TMPDIR
}

compose_python() { # <python argument>...
    uv run --project "$COMPOSE_TOOL" --locked --quiet python "$@"
}

# The corpus, and why it is one function. `git ls-files` and not `find`: an untracked scratch
# file is neither gated nor counted, which also means a new file is invisible here until it is
# staged. An empty result is refused rather than walked, an empty corpus satisfying every
# absence-assertion below it; a failed `git ls-files` is refused for the stronger reason that
# the tree is then unknown and not empty.
#
# <what> completes "git ls-files matched no <what>", so it names what the pathspec selects.
corpus() { # <outfile> <what> [pathspec]...
    _co="$1"
    _cw="$2"
    shift 2
    command -v git >/dev/null 2>&1 || fail "git not found; the corpus cannot be built"
    git ls-files -- "$@" > "$_co" \
        || fail "git ls-files failed; the corpus is UNKNOWN and not empty"
    require_nonempty "$_co" "git ls-files matched no $_cw, so this gate would pass on any tree
      at all. An untracked file is invisible here (git add first)."
}

# VENDORED: another project's content this tree carries under that project's licence and
# style, today GCC's source patched by conan/toolchain/patches/. It is not KickOS source, so no
# gate that polices KickOS source reads it. Directories only, space-separated, each ending in
# `/`, and each must still hold a tracked file: an entry kept past its directory's removal
# would exclude whatever lands on that path next.
KOS_VENDORED_DIRS='conan/toolchain/patches/'

# Drops the vendored paths from a list of tracked paths on stdin, for a gate that lists its
# own corpus rather than calling corpus_all.
drop_vendored() {
    awk -v dirs="$KOS_VENDORED_DIRS" '
        BEGIN { n = split(dirs, d, " ") }
        { for (i = 1; i <= n; i++) if (index($0, d[i]) == 1) next; print }'
}

# The three pathspecs more than one gate wants, so a new extension reaches every gate at once.
# A gate needing a narrower set spells its own and calls corpus() directly. Every tracked file
# but the vendored ones.
corpus_all() { # <outfile>
    _ca="$1"
    _cx=""
    for _cd in $KOS_VENDORED_DIRS; do
        git ls-files -- "$_cd" > "$_ca.vendored" \
            || fail "git ls-files failed; the corpus is UNKNOWN and not empty"
        [ -s "$_ca.vendored" ] || fail "KOS_VENDORED_DIRS names $_cd, which holds no tracked
      file, so that entry would exclude whatever lands on that path next. Drop it."
        _cx="$_cx :(exclude)$_cd"
    done
    rm -f "$_ca.vendored"
    # $_cx unquoted: one pathspec per vendored directory, none holding a space or a glob.
    # shellcheck disable=SC2086
    corpus "$_ca" "tracked file" . $_cx
}

# Every spelling of a C, C++ or assembler source this tree holds. A new one is added here, or its
# file leaves every gate built on this corpus at once.
corpus_sources() { # <outfile>
    corpus "$1" "C/C++ or assembler source" '*.c' '*.cc' '*.h' '*.h.in' '*.inc' '*.S'
}

corpus_headers() { # <outfile>
    corpus "$1" "header" '*.h' '*.hh' '*.hpp'
}

# N: the paths in <list>, refused under <floor>, each a readable file in the worktree. A floor
# at about half what the tree holds lets an ordinary deletion pass and refuses a truncated
# listing, which an absence-assertion reads as a clean tree; a skipped file shrinks the corpus
# with nothing saying so.
corpus_floor() { # <list> <floor> <what>
    N="$(wc -l < "$1" | tr -d ' ')"
    [ "$N" -ge "$2" ] || fail "$N $3 in the corpus, under the floor of $2: this is not the tree"
    while IFS= read -r _cl; do
        [ -f "$_cl" ] && [ -r "$_cl" ] || fail "tracked file is missing from the worktree or
      unreadable, so its verdict is UNKNOWN, not clean: $_cl"
    done < "$1"
}

# The same trap one level up: a binutils invocation that failed also produces nothing, so
# every absence-assertion reading its output concludes "clean". Route every invocation
# through here. The landmark is a positive control (a section, a symbol shape) that a healthy
# run cannot lack, so a tool that merely emitted a banner is caught too. Exits on the spot,
# and not through fail(), which a gate may legitimately redefine to accumulate.
tool_out() { # <outfile> <landmark-ere, empty for success-only> <tool> <arg>...
    _o="$1"
    _mark="$2"
    shift 2
    # Inside the condition so a `set -e` caller does not abort before $? is read.
    if "$@" > "$_o" 2>"$_o.err"; then
        _rc=0
    else
        _rc=$?
    fi
    if [ "$_rc" -ne 0 ]; then
        echo "FAIL: exit $_rc from: $*" >&2
        sed -n '1,3p' "$_o.err" >&2
        exit 1
    fi
    if [ -n "$_mark" ] && ! grep -qE "$_mark" "$_o"; then
        echo "FAIL: nothing matching /$_mark/ came out of: $*" >&2
        exit 1
    fi
}

# The objdump reader's scope and its window, shared so a listing-shape fix is made once. The
# reader awk a caller passes carries the per-arch mnemonic match and the END verdict, which are
# bespoke; what it does not carry is finding the body, or finding the landmarks that delimit a
# region inside it, and getting either wrong reads as a clean body.
#
# Three programs in this order, and they are not interchangeable: the scope drops everything
# that is not an instruction of the wanted body, the window numbers what is left and refuses a
# landmark it was told to find and did not, and the reader counts. tests/lib/objdump_scope.awk
# documents `seen`; tests/lib/objdump_window.awk documents win_open, win_close and what a
# reader inherits from them. The window's END runs first and exits on a refusal, so the reader
# never sees a body it could not read.
#
# Extra `-v` assignments go after the three fixed arguments, before the program files, POSIX
# putting every assignment ahead of the first -f.
KOS_OBJDUMP_SCOPE="$(dirname "$0")/../lib/objdump_scope.awk"
KOS_OBJDUMP_WINDOW="$(dirname "$0")/../lib/objdump_window.awk"

scoped_body() { # <reader.awk> <listing> <symbol> [-v name=value]...
    _sb_prog="$1"
    _sb_list="$2"
    _sb_sym="$3"
    shift 3
    [ -r "$KOS_OBJDUMP_SCOPE" ] || fail "$KOS_OBJDUMP_SCOPE is unreadable, so no reader can
      find a body and every one of them would report the symbol as absent"
    [ -r "$KOS_OBJDUMP_WINDOW" ] || fail "$KOS_OBJDUMP_WINDOW is unreadable, so no reader can
      refuse a landmark it cannot find and every window would read as an empty one"
    [ -r "$_sb_prog" ] || fail "$_sb_prog is unreadable; the reader has no verdict half"
    awk -v sym="$_sb_sym" "$@" \
        -f "$KOS_OBJDUMP_SCOPE" -f "$KOS_OBJDUMP_WINDOW" -f "$_sb_prog" "$_sb_list"
}

# The dead-reader control, which no planted body can stand in for: a reader handed a symbol
# the listing does not carry must say NOSYM, or a renamed, inlined or static body reads as a
# clean one and the gate goes green on an image it never decoded. <prose> completes "so ...".
ctl_dead_reader() { # <verdict> <prose>
    case "$1" in
        NOSYM) ;;
        *) fail "the reader answered [$1] for a symbol the listing does not carry, so $2" ;;
    esac
}

# The symbol table and the instruction stream of a linked image, for a gate reading bodies out
# of it: $TMP/nm from `nm -S --defined-only`, $TMP/dis from `objdump -d` plus any extra
# argument. A table under <floor> defined symbols is a misread, not a small image.
image_listing() { # <elf> <nm> <objdump> <floor> [objdump arg]...
    _il_elf="$1"
    _il_nm="$2"
    _il_od="$3"
    _il_floor="$4"
    shift 4
    tool_out "$TMP/nm" "[0-9a-fA-F]" "$_il_nm" -S --defined-only "$_il_elf"
    require_nonempty "$TMP/nm" "$_il_nm printed no symbol at all for $_il_elf, so the corpus is
  UNKNOWN rather than empty and every verdict below it would be vacuous"
    _il_syms="$(wc -l < "$TMP/nm" | tr -d ' ')"
    require_number "$_il_syms" "the defined-symbol count"
    if [ "$_il_syms" -lt "$_il_floor" ]; then
        fail "$_il_nm reports $_il_syms defined symbol(s) in $_il_elf, below the floor of
  $_il_floor. A table that short is a misread, not a small image, and the corpus is UNKNOWN"
    fi
    tool_out "$TMP/dis" "^[0-9a-f]+ <.*>:\$" "$_il_od" -d "$@" "$_il_elf"
    require_nonempty "$TMP/dis" "$_il_od printed no disassembly for $_il_elf"
}

# The section table of a linked image as $TMP/sec, one "name address size flags" row per
# section that carries flags, readelf's "[ n]" index stripped. A table with no allocated section
# is a misread.
image_sections() { # <readelf> <elf>
    tool_out "$TMP/sec.raw" '^ *\[ *[0-9]+\]' "$1" -SW "$2"
    sed -n 's/^ *\[ *[0-9]*\] //p' "$TMP/sec.raw" | awk 'NF == 10 { print $1, $3, $5, $7 }' \
        > "$TMP/sec"
    grep -q ' [A-Z]*A[A-Z]*$' "$TMP/sec" || fail "$1 lists no allocated section in $2"
}

# An image's contents as "address word" rows in hex, each word <width> bytes read little-endian,
# out of `objdump -s` over the sections or the address range the trailing arguments name. The
# hex area is cut by column, so an ASCII column that reads as hex is never taken for a word.
image_words() { # <objdump> <elf> <width> <objdump arg>...
    _iw_od="$1"
    _iw_elf="$2"
    _iw_w="$3"
    shift 3
    tool_out "$TMP/words.raw" "^Contents of section " "$_iw_od" -s "$@" "$_iw_elf"
    awk -v w="$_iw_w" '
        /^ [0-9a-f]+ / {
            hx = substr($0, length($1) + 3, 35)
            gsub(/ /, "", hx)
            hi = substr($1, 1, length($1) - 8)
            lo = 0
            for (i = length($1) - 7; i <= length($1); i++)
                lo = lo * 16 + index("0123456789abcdef", substr($1, i, 1)) - 1
            for (o = 0; o + 2 * w <= length(hx); o += 2 * w) {
                word = ""
                for (b = 0; b < w; b++) word = substr(hx, o + 2 * b + 1, 2) word
                printf "%s%08x %s\n", hi, lo + o / 2, word
            }
        }' "$TMP/words.raw"
}

# The -D arguments an installed KickOS package puts on a consumer's compile line, read back
# off a built out-of-tree app rather than restated. The exported target carries them as
# generator expressions, so the app's own compile_commands.json is the only place they exist
# resolved, and a set written by hand is right for the arch it was written on and wrong
# elsewhere.
#
# Per translation unit, never a union of the whole corpus: a union can hand
# check_public_headers.sh a combination no single consumer TU ever compiles with, and the
# probe cannot tell that apart from real agreement. Every TU in the corpus must carry the
# same set; a disagreement is refused by name (tests/lib/package_defs.py) rather than merged
# or resolved by picking one TU's file, which would hardcode a consumer's layout into a gate
# helper shared by every arch.
package_defs() { # <compile_commands.json> <outfile>
    [ -f "$1" ] || fail "no compile_commands.json at $1, so what a consumer inherits from
      this package cannot be read"
    command -v python3 >/dev/null 2>&1 || fail "python3 not found; package_defs cannot read $1"
    _pd_reader="$(dirname "$0")/../lib/package_defs.py"
    [ -r "$_pd_reader" ] || fail "$_pd_reader is unreadable; the per-TU -D set cannot be read"
    python3 "$_pd_reader" "$1" > "$2" 2>"$2.err" || {
        sed -n '1,20p' "$2.err" >&2
        fail "the out-of-tree corpus's translation units do not agree on their -D set (see
      above); the public-header probe has no honest basis for picking one TU's set over
      another's"
    }
    require_nonempty "$2" "the out-of-tree app's compile line carries no -D at all, so
      either the exported target lost its usage requirements or $1 is not a compile database"
}

# The names a user links, configured out of tree against the installed package by
# tests/lib/package_names/, handed the build's own provider members, then the link line of each
# image it defines read without building: no member reaches it by a bare -l, and where the
# package ships the C++ runtime object every full-C++ image links it.
# machine_path_named <dirs file> <file>...: the first of the directories, one per line, that a
# <file> names, printed with that file. Status 0 when one does, 1 when none does, 2 when there
# is nothing to read, which a caller must not take for 1.
machine_path_named() {
    _mp_list="$1"
    shift
    if [ $# -eq 0 ] || [ ! -s "$_mp_list" ]; then
        echo "no package file, or no machine directory, to read for a machine path" >&2
        return 2
    fi
    for _mp_f in "$@"; do
        if [ ! -f "$_mp_f" ]; then
            echo "$_mp_f is no file, so it cannot be read for a machine path" >&2
            return 2
        fi
    done
    while IFS= read -r _mp_d; do
        for _mp_f in "$@"; do
            if grep -qF -e "$_mp_d" "$_mp_f"; then
                printf '%s in %s\n' "$_mp_d" "$_mp_f"
                return 0
            fi
        done
    done < "$_mp_list"
    return 1
}

package_names() { # <kickos-build> <kickos-source> <cmake> <prefix> <scratch dir> [<cmake arg>...]
    _pn_build="$1"
    _pn_src="$2"
    _pn_cmake="$3"
    _pn_prefix="$4"
    _pn_dir="$5"
    shift 5
    "$_pn_cmake" -S "$_pn_src/tests/lib/package_names" -B "$_pn_dir" -G Ninja \
        -DCMAKE_PREFIX_PATH="$_pn_prefix" "$@" \
        >"$_pn_dir.log" 2>&1 || {
        sed -n '/CMake Error/,$p' "$_pn_dir.log" | sed -n '1,20p' >&2
        fail "an out-of-tree configure does not find the package's KickOS:: names (see above)"
    }
    # The package names no directory of the machine that built it: the source and build trees,
    # or a cross compiler's own installation, whose libraries a link names by -l. A host
    # compiler's /usr is on every host and is not one.
    _pn_cc="$(sed -n 's/^CMAKE_C_COMPILER:[^=]*=//p' "$_pn_build/CMakeCache.txt")"
    if [ -z "$_pn_cc" ]; then
        _pn_cc="$(sed -n 's/^set(CMAKE_C_COMPILER "\(.*\)")$/\1/p' \
            "$_pn_build"/CMakeFiles/*/CMakeCCompiler.cmake | head -n 1)"
    fi
    [ -n "$_pn_cc" ] || fail "neither the cache nor CMakeCCompiler.cmake of $_pn_build names the \
C compiler, so its installation cannot be looked for in the package"
    _pn_cc_root="$(cd "$(dirname "$_pn_cc")/.." && pwd -P)"
    [ -n "$_pn_cc_root" ] || fail "the C compiler $_pn_cc has no installation directory"
    _pn_built="$(cd "$_pn_build" && pwd)"
    : > "$_pn_dir.dirs"
    for _pn_d in "$_pn_src" "$(cd "$_pn_src" && pwd -P)" "$_pn_built" \
                 "$(cd "$_pn_build" && pwd -P)" "$_pn_cc_root"; do
        case "$_pn_d" in
            ""|/|/usr) ;;
            *) printf '%s\n' "$_pn_d" >> "$_pn_dir.dirs" ;;
        esac
    done
    _pn_pkg="$_pn_prefix/lib/cmake/KickOS"
    set -- "$_pn_pkg"/KickOSTargets*.cmake "$_pn_pkg/KickOSConfig.cmake" "$_pn_pkg/kickos.cmake" \
        "$_pn_pkg/manifest.yaml"
    for _pn_f in "$_pn_pkg/board.cmake" "$_pn_pkg"/toolchain-*.cmake "$_pn_prefix"/lib/kickos/*/asserts.ld; do
        if [ -f "$_pn_f" ]; then
            set -- "$@" "$_pn_f"
        fi
    done
    _pn_rc=0
    _pn_hit="$(machine_path_named "$_pn_dir.dirs" "$@")" || _pn_rc=$?
    case "$_pn_rc" in
        0) fail "the package names a directory of the machine that built it: $_pn_hit" ;;
        1) ;;
        *) fail "the package's files could not be read for a machine path" ;;
    esac
    cp "$_pn_pkg/KickOSConfig.cmake" "$_pn_dir.plant" || fail "cannot copy $_pn_pkg/KickOSConfig.cmake"
    printf 'set(_kickos_planted "%s/lib")\n' "$_pn_built" >> "$_pn_dir.plant"
    machine_path_named "$_pn_dir.dirs" "$_pn_dir.plant" > /dev/null \
        || fail "the machine-path check passed a package file with $_pn_built planted in it"
    _pn_ninja="$(sed -n 's/^CMAKE_MAKE_PROGRAM:[^=]*=//p' "$_pn_dir/CMakeCache.txt")"
    [ -x "$_pn_ninja" ] || fail "the probe's cache names no usable ninja ($_pn_ninja)"
    _pn_rt="$(find "$_pn_prefix" -name 'vterminate.*' | head -n 1)"
    if [ -n "$_pn_rt" ] && [ -z "$(find "$_pn_prefix" -name 'eh_globals.*' | head -n 1)" ]; then
        fail "the package ships the C++ runtime's terminate handler without its per-thread \
exception state"
    fi
    require_nonempty "$_pn_dir/link_targets" "the probe defined no image to read a link line of"
    while read -r _pn_t; do
        "$_pn_ninja" -C "$_pn_dir" -t commands "$_pn_t" >"$_pn_dir.$_pn_t" \
            || fail "ninja lists no commands for $_pn_t"
        _pn_link="$(tail -n 1 "$_pn_dir.$_pn_t")"
        [ -n "$_pn_link" ] || fail "$_pn_t has no link line"
        case "$_pn_link" in
            *-lKickOS::*|*-lkickos_*)
                fail "the link line of $_pn_t names a member by a bare -l: $_pn_link" ;;
        esac
        if [ -n "$_pn_rt" ]; then
            case "$_pn_link" in
                *vterminate*) ;;
                *) fail "the link line of $_pn_t carries no C++ runtime object: $_pn_link" ;;
            esac
            case "$_pn_link" in
                *eh_globals*) ;;
                *) fail "the link line of $_pn_t carries no per-thread exception state:
  $_pn_link" ;;
            esac
        fi
    done < "$_pn_dir/link_targets"
}

# PACKAGE_TC: the cross toolchain file an installed package ships for a consumer to name,
# whichever family it was built for. A package also ships the fragments that file include()s,
# and they are toolchain-*.cmake too; the one a consumer names is the one no other shipped file
# includes, derived so a new fragment does not have to be named here as well.
package_toolchain() { # <prefix>
    PACKAGE_TC=""
    for _pt_tc in "$1"/lib/cmake/KickOS/toolchain-*.cmake; do
        [ -f "$_pt_tc" ] || continue
        _pt_bn="$(basename "$_pt_tc")"
        _pt_fragment=0
        for _pt_o in "$1"/lib/cmake/KickOS/toolchain-*.cmake; do
            if [ "$_pt_o" != "$_pt_tc" ] && grep -Fq '${CMAKE_CURRENT_LIST_DIR}/'"$_pt_bn" "$_pt_o"; then
                _pt_fragment=1
            fi
        done
        if [ "$_pt_fragment" -eq 1 ]; then
            continue
        fi
        if [ -n "$PACKAGE_TC" ]; then
            fail "package ships several cross toolchain files ($(basename "$PACKAGE_TC"), \
$_pt_bn); a consumer cannot tell which one configures it"
        fi
        PACKAGE_TC="$_pt_tc"
    done
    [ -n "$PACKAGE_TC" ] || fail "shipped cross toolchain file missing from package"
}

# The export manifest a package installs, the descriptions it names and the board's default
# composition: each the build's own copy, and the host tool the package installs run from the
# prefix on the installed manifest and the installed default.
installed_manifest() { # <kickos-build> <kickos-source> <prefix>
    _im_built="$1/export/manifest.yaml"
    [ -f "$_im_built" ] || fail "the build wrote no export manifest at $_im_built"
    _im_found="$(find "$3" -path '*/cmake/KickOS/manifest.yaml')"
    [ -n "$_im_found" ] || fail "the package installs no cmake/KickOS/manifest.yaml under $3"
    [ "$(printf '%s\n' "$_im_found" | wc -l)" -eq 1 ] \
        || fail "the package installs several manifests: $_im_found"
    cmp -s "$_im_built" "$_im_found" || fail "the installed $_im_found is not the build's manifest"
    if [ -d "$1/export/platform" ]; then
        for _im_d in $(cd "$1/export" && find platform -type f); do
            cmp -s "$1/export/$_im_d" "$(dirname "$_im_found")/$_im_d" \
                || fail "the package does not install the build's $_im_d beside its manifest"
        done
    fi
    _im_tool="$(dirname "$_im_found")/compose"
    [ -f "$_im_tool/kickos_compose/__main__.py" ] || fail "the package installs no host tool at $_im_tool"
    _im_board="$(sed -n 's/^KICKOS_BOARD:[A-Z]*=//p' "$1/CMakeCache.txt")"
    [ -n "$_im_board" ] || fail "$1/CMakeCache.txt states no KICKOS_BOARD"
    _im_default="boards/$_im_board/composition.yaml"
    if [ -f "$2/$_im_default" ]; then
        cmp -s "$2/$_im_default" "$(dirname "$_im_found")/$_im_default" \
            || fail "the package does not install $_im_default beside its manifest"
        (cd "$2" && tests/static/check_platform.sh "$1" installed "$_im_tool" "$_im_found" \
            "$(dirname "$_im_found")/$_im_default") \
            || fail "the installed tool refuses the installed manifest or $_im_default (see above)"
    else
        (cd "$2" && tests/static/check_platform.sh "$1" installed "$_im_tool" "$_im_found") \
            || fail "the installed tool refuses the installed manifest or a description it names (see above)"
    fi
}

# IMAGE: <target> of the consumer project at <project-dir>, configured as a user configures one,
# against <kickos-build>'s package installed in $TMP/prefix and with the toolchain file the
# package ships, and built under $TMP/<target>: a PE32+ UEFI application where the package
# builds one, the ELF otherwise. Each <cmake-arg> goes to the configure. Needs scratch_dir.
# A second call in one run reuses the package already installed in $TMP/prefix.
package_image() { # <kickos-build> <cmake> <project-dir> <target> [<cmake-arg>...]
    _pi_build="$1"
    _pi_cmake="$2"
    _pi_project="$3"
    _pi_target="$4"
    shift 4
    if [ ! -d "$TMP/prefix" ]; then
        "$_pi_cmake" --install "$_pi_build" --prefix "$TMP/prefix" >/dev/null \
            || fail "cmake --install failed"
    fi
    package_toolchain "$TMP/prefix"
    KICKOS_TOOLCHAIN=$(sed -n 's/^KICKOS_TOOLCHAIN:PATH=//p' "$_pi_build/CMakeCache.txt")
    [ -n "$KICKOS_TOOLCHAIN" ] || fail "the build's cache names no KICKOS_TOOLCHAIN"
    export KICKOS_TOOLCHAIN
    _pi_ninja="$(sed -n 's/^CMAKE_MAKE_PROGRAM:[^=]*=//p' "$_pi_build/CMakeCache.txt")"
    _pi_dir="$TMP/$_pi_target"
    "$_pi_cmake" -S "$_pi_project" -B "$_pi_dir" -G Ninja -DCMAKE_MAKE_PROGRAM="$_pi_ninja" \
        -DCMAKE_TOOLCHAIN_FILE="$PACKAGE_TC" -DCMAKE_PREFIX_PATH="$TMP/prefix" "$@" \
        >"$_pi_dir.configure.log" 2>&1 || {
        sed -n '/CMake Error/,$p' "$_pi_dir.configure.log" | sed -n '1,30p' >&2
        fail "$_pi_project does not configure against the package (see above)"
    }
    "$_pi_cmake" --build "$_pi_dir" >"$_pi_dir.build.log" 2>&1 || {
        sed -n '1,30p' "$_pi_dir.build.log" >&2
        fail "$_pi_project does not build (see above)"
    }
    IMAGE="$_pi_dir/$_pi_target"
    if [ -f "$IMAGE.efi" ]; then
        IMAGE="$IMAGE.efi"
    fi
    [ -f "$IMAGE" ] || fail "the build of $_pi_project produced no $_pi_target image"
}

# How an image is handed to the emulator, per board, into KOS_BOOT_ARGS as a word list the
# two runners below leave unquoted. The default is `-semihosting -kernel <elf>`.
#
# KICKOS_BOOT=uefi-pe is x86_64, and -kernel cannot start that image at all: firmware loads a
# PE32+ UEFI application, so the image goes into an EFI system partition and boots off the
# removable-media fallback path. Three things are per run. The ESP is rebuilt from the image
# under test, because a stale BOOTX64.EFI left in a reused volume boots instead and prints the
# same banner. The variable store is copied, because the shipped one is root-owned and
# read-only and firmware writes to it. And -no-reboot is not cosmetic: an absent or malformed
# interrupt table triple-faults, which resets the machine, so without it the run loops instead
# of ending. A gate witnessing a reset sets KOS_ALLOW_RESET=1 and lets its bound end the loop.
#
# The scratch is per boot: ctest -j runs several gates on one image at once.
#
# Its name carries the gate's PID, and a boot removes every sibling whose gate is dead: a ctest
# TIMEOUT kills with SIGKILL, so no trap removes that gate's scratch.
KOS_OVMF_CODE="${KICKOS_OVMF_CODE:-/usr/share/OVMF/OVMF_CODE_4M.fd}"
KOS_OVMF_VARS="${KICKOS_OVMF_VARS:-/usr/share/OVMF/OVMF_VARS_4M.fd}"

boot_args() { # <image>
    if [ "${KICKOS_BOOT:-kernel}" != "uefi-pe" ]; then
        KOS_BOOT_ARGS="-semihosting -kernel $1"
        return
    fi
    for _t in dd mformat mmd mcopy mdir; do
        if ! command -v "$_t" >/dev/null 2>&1; then
            echo "SKIP: $_t not found (Debian: mtools, coreutils)"
            exit 77
        fi
    done
    if [ ! -f "$KOS_OVMF_CODE" ] || [ ! -f "$KOS_OVMF_VARS" ]; then
        echo "SKIP: no UEFI firmware at $KOS_OVMF_CODE / $KOS_OVMF_VARS (Debian: ovmf)"
        exit 77
    fi
    kos_drop_boot_dir
    for _bd in "$1".boot.*; do
        _bp="${_bd#"$1".boot.}"
        _bp="${_bp%%.*}"
        if [ ! -d "$_bd" ] || [ -z "$_bp" ] || [ -n "$(printf '%s' "$_bp" | tr -d 0-9)" ]; then
            continue
        fi
        if ! kill -0 "$_bp" 2>/dev/null; then
            rm -rf "$_bd"
        fi
    done
    KOS_BOOT_DIR="$(mktemp -d "$1.boot.$$.XXXXXX")" \
        || fail "cannot create a boot directory beside $1"
    kos_trap
    "$(dirname "$0")/../../tools/esp-x86_64.sh" "$1" "$KOS_BOOT_DIR/esp.img" >/dev/null \
        || fail "could not build the EFI system partition for $1"
    cp "$KOS_OVMF_VARS" "$KOS_BOOT_DIR/vars.fd" || fail "cannot copy $KOS_OVMF_VARS"
    chmod u+w "$KOS_BOOT_DIR/vars.fd" || fail "cannot make $KOS_BOOT_DIR/vars.fd writable"
    _kos_no_reboot="-no-reboot"
    if [ "${KOS_ALLOW_RESET:-0}" = 1 ]; then
        _kos_no_reboot=""
    fi
    KOS_BOOT_ARGS="-m 512 -net none $_kos_no_reboot \
-device isa-debug-exit,iobase=0xf4,iosize=0x04 \
-drive format=raw,file=$KOS_BOOT_DIR/esp.img \
-drive if=pflash,format=raw,unit=0,readonly=on,file=$KOS_OVMF_CODE \
-drive if=pflash,format=raw,unit=1,file=$KOS_BOOT_DIR/vars.fd"
    # The processor model, which kickos_qemu_machine names (cmake/kickos.cmake).
    if [ -n "${KICKOS_X86_64_CPU:-}" ]; then
        KOS_BOOT_ARGS="-cpu $KICKOS_X86_64_CPU $KOS_BOOT_ARGS"
    fi
}

# Seconds a uefi-pe boot spends in firmware before the image runs, added to every bound a boot
# puts on its image. The firmware took up to 8 s on a loaded host.
KOS_UEFI_FIRMWARE_S=20
# The bound on the boot in flight, its firmware allowance included, which boot_bound sets.
KOS_BOOT_BOUND_S=0
# The worst case of the boots this gate has made so far, each bound and the stop after it.
KOS_BOOTS_SPENT_S=0

# Charge a boot, its image bounded at <seconds>, to this gate's ctest TIMEOUT, which
# tests/cmake/kickos_tests.cmake hands every test as KOS_CTEST_TIMEOUT_S, and refuse the boot it
# cannot cover: ctest would kill the gate at the instant `timeout` fires and report no finding.
boot_bound() { # <seconds>
    KOS_BOOT_BOUND_S="$1"
    if [ "${KICKOS_BOOT:-kernel}" = "uefi-pe" ]; then
        KOS_BOOT_BOUND_S=$((KOS_BOOT_BOUND_S + KOS_UEFI_FIRMWARE_S))
    fi
    KOS_BOOTS_SPENT_S=$((KOS_BOOTS_SPENT_S + KOS_BOOT_BOUND_S + KOS_STOP_TICKS / 5))
    if [ -n "${KOS_CTEST_TIMEOUT_S:-}" ] \
       && [ "$KOS_BOOTS_SPENT_S" -ge "${KOS_CTEST_TIMEOUT_S%%.*}" ]; then
        fail "this gate's ctest TIMEOUT of ${KOS_CTEST_TIMEOUT_S%%.*}s does not cover its boots:
  with this one they are bounded at ${KOS_BOOTS_SPENT_S}s, each image's bound, the firmware
  allowance and the stop included. Count this boot in the BOOTS it is registered with, or
  reconfigure under this QEMU_TIMEOUT or SIM_TIMEOUT"
    fi
}

# The status line an image prints for itself, as a sed BRE with the number in \1. Restated from
# arch/x86/chip/q35/chip_q35.cc on purpose: a parse derived from the emitter would assert
# nothing about it. Anchored, because an unanchored match would also take a line quoting it.
KOS_EXIT_LINE_RE='KICKOS-EXIT status \([0-9][0-9]*\)'

# KOS_STATUS: the image's own exit status, out of whatever the machine reports.
#
# The whole mechanism is gated on KICKOS_BOOT=uefi-pe. Only the x86_64 posture has a status
# channel too narrow to carry a byte: isa-debug-exit reports (status << 1) | 1 into an 8-bit
# process exit code, so only 0 through 127 round-trip and 139 arrives as 11. Every other board's
# emulator reports the image's status directly, and below this gate they take the raw status
# untouched.
#
# The two channels cross-check, and neither is trusted alone. On the gated posture the console is
# polled and the image runs an unprivileged thread that can write kernel memory, so a printed
# line is a claim an application could make about itself; the device write is privileged and its
# code comes from the emulator. So the printed value is used only where the device corroborated
# it: the recovery must equal the printed status modulo 128. A printed line with no device report
# is refused rather than believed, which also catches a run configured without the device.
#
# The timeout code is never overridden: an image killed for making no progress must read as
# killed, and a status line it printed before the kill is exactly what would hide that.
#
# Neither channel moves the raw status alone, and the console must speak first: arch_shutdown
# prints the line before it writes the device, so a device report with no line on the wire is
# not this image exiting. An emptiness test does not catch that: run_image folds QEMU's own
# stderr into this argument, so only a silent failure ever had an empty one.
#
# Sets a variable rather than printing: a caller's `$(boot_status ...)` would confine fail()
# to a subshell, so a disagreement would be reported and then discarded.
boot_status() { # <raw status> <output>
    KOS_STATUS="$1"
    if [ "$1" -eq 124 ]; then
        return
    fi
    if [ "${KICKOS_BOOT:-kernel}" != "uefi-pe" ]; then
        return
    fi
    _printed="$(printf '%s\n' "$2" | sed -n "s/^$KOS_EXIT_LINE_RE\$/\1/p" | tail -n1)"
    if [ -z "$_printed" ]; then
        return
    fi
    # The device encodes (status << 1) | 1, so every report it makes is odd.
    if [ $(($1 % 2)) -ne 1 ]; then
        fail "the image printed status $_printed and the exit device reported nothing (raw $1):
  the printed line is not corroborated, so it is not used"
    fi
    _recovered="$((($1 - 1) / 2))"
    if [ "$_recovered" -ne "$((_printed % 128))" ]; then
        fail "the image printed status $_printed, whose low seven bits are $((_printed % 128)),
  but the exit device reported $_recovered (raw $1): one of the two is broken
  (arch_shutdown's status line, or this recovery)"
    fi
    KOS_STATUS="$_printed"
}

# QEMU_BIN: the emulator this board needs. Exit 77 -> CTest SKIP (not PASS), so a
# QEMU-less box cannot green-light a boot gate. Not a command substitution: the exit
# has to leave the script, not a subshell.
need_qemu() {
    QEMU_BIN="${QEMU:-qemu-system-arm}"
    if ! command -v "$QEMU_BIN" >/dev/null 2>&1; then
        echo "SKIP: $QEMU_BIN not found"
        exit 77
    fi
}

# For a gate that only ever runs under QEMU. kickos_add_qemu_test always exports
# QEMU_MACHINE, so an unset one means the script was run bare, and a per-script default
# would silently target the wrong core.
need_qemu_machine() {
    if [ -z "${QEMU_MACHINE:-}" ]; then
        fail "QEMU_MACHINE is unset; this gate boots on QEMU only"
    fi
}

# OUT: the image's combined output, CR-stripped (a KICKOS_CONSOLE_CRLF board emits CR,
# which defeats end-anchored parses). RC: its exit status, which a pipeline here would
# replace with tr's. QEMU when QEMU_MACHINE is set (kickos_add_qemu_test always exports
# it), native otherwise.
#
# With KOS_SILENCE_S set, the run has no bound on its length: it is stopped once its console has
# printed no new line for KOS_SILENCE_S seconds (the first line also gets boot_bound's firmware
# allowance), and RC is 124 as for the total bound. A script opts in with a top-level
# `: "${KOS_SILENCE_S:=<s>}"`, which kickos_boot_timeout (tests/cmake/kickos_tests.cmake) reads
# to register the test with no ctest TIMEOUT.
run_image() {
    if [ -n "${KOS_SILENCE_S:-}" ] && [ -n "${KOS_CTEST_TIMEOUT_S:-}" ]; then
        fail "this run is bounded on ${KOS_SILENCE_S}s of console silence and not on its length,
  so ctest's TIMEOUT of ${KOS_CTEST_TIMEOUT_S%%.*}s would kill a slow run with no finding:
  declare KOS_SILENCE_S at the script's top level so the test is registered with none"
    fi
    if [ -n "${QEMU_MACHINE:-}" ]; then
        need_qemu
        boot_args "$1"
        # QEMU_EXTRA and KOS_BOOT_ARGS are word lists (e.g. `-bios none`), so they must split.
        if [ -n "${KOS_SILENCE_S:-}" ]; then
            boot_bound "$KOS_SILENCE_S"
            # shellcheck disable=SC2086
            _run_until_silent "$QEMU_BIN" -M "$QEMU_MACHINE" ${QEMU_EXTRA:-} \
                -nographic ${KOS_BOOT_ARGS}
        else
            boot_bound "${QEMU_TIMEOUT:-20}"
            # shellcheck disable=SC2086
            OUT="$(timeout "$KOS_BOOT_BOUND_S" "$QEMU_BIN" -M "$QEMU_MACHINE" ${QEMU_EXTRA:-} \
                     -nographic ${KOS_BOOT_ARGS} 2>&1)"
            RC=$?
        fi
    elif [ -n "${KOS_SILENCE_S:-}" ]; then
        boot_bound "$KOS_SILENCE_S"
        _run_until_silent "$1"
    else
        boot_bound "${SIM_TIMEOUT:-20}"
        OUT="$(timeout "$KOS_BOOT_BOUND_S" "$1" 2>&1)"
        RC=$?
    fi
    # Every capture-parsing pattern in tests/ rests on this line: the console lowers '\n' to
    # CR+LF on every board but the sim (KICKOS_CONSOLE_CRLF), so the wire carries
    # `ok 149 - amp_far_call\r\n`, and stripping the CR is what makes a '$' anchor and a
    # whole-line `grep -c` mean what the gate author expects. The break is asymmetric: GNU
    # grep's '$' does not match before a CR while the ugrep that shadows `grep` on an
    # interactive shell does, so it fails in CI and passes by hand. The bench chain keeps the
    # CR on purpose, a line ending being evidence there (tools/bench/bench-capture.sh).
    OUT="$(printf '%s\n' "$OUT" | tr -d '\r')"
    boot_status "$RC" "$OUT"
    RC="$KOS_STATUS"
    printf '%s\n' "$OUT"
}

# gdb ($GDB) on the emulator's stub, with <before> run ahead of the connection and <command>...
# after, the emulator starting <late> seconds after gdb runs it; the console lands in
# $TMP/console (need_qemu, need_qemu_machine, scratch_dir and boot_args first).
# gdb starts the emulator in a session of its own, which `timeout` never signals, and waits for it
# to exit before gdb itself exits: the emulator carries the bound too.
# gdb waits 2 s by default for the stub's first reply, and a reply that comes later desyncs the
# connection: on a loaded host the emulator takes longer than that to start.
gdb_boot() { # <out> <symbol file> <before> <late> <command>...
    _gb_out="$1"
    _gb_file="$2"
    _gb_before="$3"
    _gb_late="$4"
    shift 4
    # A gdb session on a loaded host runs much slower than a plain boot.
    boot_bound "${QEMU_TIMEOUT:-60}"
    # QEMU_EXTRA and KOS_BOOT_ARGS are word lists, so they must split.
    # shellcheck disable=SC2086
    timeout -k "$((KOS_STOP_TICKS / 5))" "$KOS_BOOT_BOUND_S" "$GDB" -nx -batch \
        -ex 'set pagination off' -ex 'set confirm off' -ex "file $_gb_file" -ex "$_gb_before" \
        -ex "set remotetimeout $KOS_BOOT_BOUND_S" \
        -ex "target remote | sleep $_gb_late; exec timeout $((KOS_BOOT_BOUND_S - _gb_late)) \
$QEMU_BIN -M $QEMU_MACHINE ${QEMU_EXTRA:-} -display none -monitor none -serial file:$TMP/console \
$KOS_BOOT_ARGS -gdb stdio -S" \
        "$@" > "$_gb_out" 2>&1 || true
}

# Started in the background, becomes <command> as the leader of a process group of its own, so its
# pid is the group kos_stop_child signals: QEMU may name a wrapper that runs the emulator as its
# child, and a signal to the wrapper alone leaves that child running. The group also holds a watch
# that kills it once the shell that started it is gone, a SIGKILL of that shell running no trap.
_in_group() { # <command>...
    exec setsid sh -c '
        (while kill -0 "$PPID"; do sleep 1; done; kill -KILL "-$$") >/dev/null 2>&1 &
        exec "$@"' sh "$@"
}

# run_image's KOS_SILENCE_S arm: <command> runs with its output in a log, and is stopped once that
# log has gained no line for KOS_SILENCE_S seconds, KOS_BOOT_BOUND_S before its first. Sets OUT
# and RC. Counted in 5 Hz ticks, which only ever run long, so the stop never comes early.
_run_until_silent() { # <command>...
    _rs_log="$(mktemp)" || fail "mktemp failed"
    KOS_TRASH_FILE="$_rs_log"
    _in_group "$@" >"$_rs_log" 2>&1 &
    _rs_pid=$!
    KOS_CHILD_PID="$_rs_pid"
    kos_trap
    _rs_lines=0
    _rs_quiet=0
    _rs_window=$((KOS_BOOT_BOUND_S * 5))
    RC=""
    while kill -0 "$_rs_pid" 2>/dev/null; do
        sleep 0.2
        _rs_now=$(($(wc -l < "$_rs_log")))
        if [ "$_rs_now" -ne "$_rs_lines" ]; then
            _rs_lines="$_rs_now"
            _rs_quiet=0
            _rs_window=$((KOS_SILENCE_S * 5))
        else
            _rs_quiet=$((_rs_quiet + 1))
            if [ "$_rs_quiet" -ge "$_rs_window" ]; then
                kos_stop_child
                RC=124
                break
            fi
        fi
    done
    if [ -z "$RC" ]; then
        wait "$_rs_pid"
        RC=$?
        kos_stop_child
    fi
    OUT="$(cat "$_rs_log")"
    KOS_TRASH_FILE=""
    rm -f "$_rs_log"
}

# For an app that never terminates on its own: boot it in the background and poll its
# output until every pattern has appeared, then stop it. POLL_OK is 1 when they all
# landed, 0 when the poll ran out or the image died first; OUT carries the whole run
# either way. QEMU_TIMEOUT bounds only the no-progress path, and kos_stop_child bounds the
# stop that follows it. POLL_MS is how long the poll ran for, at the resolution of its own
# tick, and POLL_ALIVE is 0 when the image ended before the poll did: a bound that ran out and
# an image that stopped early are different findings.
#
# KOS_POLL_UNTIL names a shell function the poll re-evaluates on every tick beside the
# patterns, handed the console log so far as its argument, satisfied when it returns 0; the
# poll stops when the patterns and the function are both satisfied. POLL_UNTIL_OK carries its
# final verdict separately from POLL_OK: a caller whose bound expires has to say which of the
# two it was still waiting for, and the function is what knows what is outstanding.
#
# A caller's function is called in this shell, so what it records stays readable after the
# poll; it must not exit, a poll tick being no place to reach a verdict.
#
# Both read only the log's whole lines, and OUT drops the line the stop cut, so a stop condition
# naming the judge's last required lines hands the judge every one of them whole.
#
# With KOS_POLL_REPLAY=<log>, nothing boots: the poll reads <log> as if the console had stopped
# there, and exits 3 when it would not stop on it.
KOS_POLL_UNTIL=""

poll_image() { # <elf> <ere>...
    _elf="$1"
    shift
    _log="$(mktemp)" || fail "mktemp failed"
    KOS_TRASH_FILE="$_log"
    _snap="$_log.whole"
    if [ -n "${KOS_POLL_REPLAY:-}" ]; then
        _poll_whole "$KOS_POLL_REPLAY" "$_snap"
        rm -f "$_log"
        if ! _poll_matched "$_snap" "$@" || ! _poll_until "$_snap"; then
            rm -f "$_snap"
            echo "REPLAY: the poll does not stop on $KOS_POLL_REPLAY"
            exit 3
        fi
        POLL_OK=1
        POLL_UNTIL_OK=1
        POLL_ALIVE=1
        POLL_MS=0
        OUT="$(tr -d '\r' < "$_snap")"
        KOS_TRASH_FILE=""
        rm -f "$_snap"
        printf '%s\n' "$OUT"
        return
    fi
    _bound="${QEMU_TIMEOUT:-8}"
    if [ -n "${QEMU_MACHINE:-}" ]; then
        need_qemu
        boot_args "$_elf"
        boot_bound "$_bound"
        _bound="$KOS_BOOT_BOUND_S"
        # QEMU_EXTRA and KOS_BOOT_ARGS are word lists (e.g. `-bios none`), so they must split.
        # shellcheck disable=SC2086
        _in_group "$QEMU_BIN" -M "$QEMU_MACHINE" ${QEMU_EXTRA:-} \
            -nographic ${KOS_BOOT_ARGS} >"$_log" 2>&1 &
    else
        _in_group "$_elf" >"$_log" 2>&1 &
    fi
    _qpid=$!
    # Recorded and trapped before the poll runs: a caller's until-function, a signal or a
    # fail() inside the loop all leave this shell without reaching the stop below.
    KOS_CHILD_PID="$_qpid"
    kos_trap
    _n=0
    POLL_ALIVE=1
    # Eight, where run_image takes twenty, and the two are not interchangeable. A gate that
    # polls spends this whole bound before it reports no progress, and mpu_fault registers its
    # sim arm, which boot_bound does not charge, at a ctest TIMEOUT of 15
    # (tests/integration/gates/mpu_fault.cmake). At twenty ctest kills it at 15 instead, and a
    # reported "the poll ran out" becomes a timeout carrying no finding.
    while [ "$_n" -lt $((_bound * 5)) ]; do   # poll at 5 Hz
        _poll_whole "$_log" "$_snap"
        if _poll_matched "$_snap" "$@" && _poll_until "$_snap"; then
            break
        fi
        if ! kill -0 "$_qpid" 2>/dev/null; then             # the image exited on its own
            POLL_ALIVE=0
            break
        fi
        sleep 0.2
        _n=$((_n + 1))
    done
    kos_stop_child
    POLL_MS=$((_n * 200))
    # Judged on the final log: an image that exited between the last poll and the
    # liveness check has everything on the wire and must not read as no-progress. Both
    # conditions are evaluated, and not short-circuited: each one's verdict is reported on
    # its own, and the second is what records what it is still short of.
    if [ "$POLL_ALIVE" -eq 1 ]; then
        _poll_whole "$_log" "$_snap"
    else
        cp "$_log" "$_snap"
    fi
    POLL_OK=0
    if _poll_matched "$_snap" "$@"; then
        POLL_OK=1
    fi
    POLL_UNTIL_OK=0
    if _poll_until "$_snap"; then
        POLL_UNTIL_OK=1
    fi
    OUT="$(tr -d '\r' < "$_snap")"
    KOS_TRASH_FILE=""
    rm -f "$_log" "$_snap"
    printf '%s\n' "$OUT"
}

# <dst>: the whole lines of <log>, without a last line still unterminated.
_poll_whole() { # <log> <dst>
    cp "$1" "$2" || fail "cannot copy $1"
    if [ -n "$(tail -c 1 "$2")" ]; then
        sed -i '$d' "$2"
    fi
}

_poll_matched() { # <log> <ere>...
    _l="$1"
    shift
    for _p in "$@"; do
        grep -qE "$_p" "$_l" || return 1
    done
    return 0
}

# An unset KOS_POLL_UNTIL is satisfied, so a caller that names no function polls on the
# patterns alone.
_poll_until() { # <log>
    if [ -z "${KOS_POLL_UNTIL:-}" ]; then
        return 0
    fi
    "$KOS_POLL_UNTIL" "$1"
}

# grep OUT as a predicate, with `set -e` kept out of the way.
has() { printf '%s\n' "$OUT" | grep -q "$1"; }
has_e() { printf '%s\n' "$OUT" | grep -qE "$1"; }
has_f() { printf '%s\n' "$OUT" | grep -qF -- "$1"; }

# A literal a gate requires on the wire, the console keeping every line whole.
require_on_wire() { # <literal> <prose> [capture token]
    require_literal "$1" "the literal required on the wire"
    if ! has_f "$1"; then
        cfail "${3:-wire}" "$2"
    fi
}

# The value of <name> in BOARD_CFG, the build's generated board_config.h, which the caller sets.
knob() { # <name>
    require_literal "${BOARD_CFG:-}" "BOARD_CFG"
    _kn="$(awk -v k="$1" '$1 == "#define" && $2 == k { print $3; exit }' "$BOARD_CFG")"
    [ -n "$_kn" ] || fail "$BOARD_CFG states no $1"
    printf '%s' "$_kn"
}

# AT: the number of the first line of OUT at or after <from> that is <literal>, or with `part`
# carries it. Fails naming <what>.
AT=0
after() { # <from> <literal> <what> [part]
    after_at "$1" "$2" "${4:-}"
    if [ -z "$AT" ]; then
        fail "no $3 at or after line $1 of the capture"
    fi
}

# after's search alone: AT is the line, empty when the literal is absent.
after_at() { # <from> <literal> [part]
    require_literal "$2" "the literal sought after line $1"
    AT="$(printf '%s\n' "$OUT" | KOS_AFTER_LIT="$2" awk -v from="$1" -v part="${3:-}" '
        BEGIN { lit = ENVIRON["KOS_AFTER_LIT"] }
        NR >= from && ($0 == lit || (part != "" && index($0, lit) > 0)) { print NR; exit }')"
}

# Whether every <literal> has reached the console log <log>. For a poll's until-function: it only
# stops the poll, and the verdict is reached on the whole capture after it.
log_holds() { # <log> <literal>...
    _lh_log="$1"
    shift
    for _lh in "$@"; do
        grep -qF -- "$_lh" "$_lh_log" || return 1
    done
}

# The init's depth on root's stack, from the figure tests/integration/composition_witness/
# root_depth.cc prints at each of root's waits, the deepest yet, so the last one is the run's.
# Passes on KICKOS_MIN_STACK_SIZE left above the thread-local block, read through knob.
require_root_depth() {
    _rd_size="$(knob KICKOS_ROOT_STACK_SIZE)"
    _rd_margin="$(knob KICKOS_MIN_STACK_SIZE)"
    _rd_last="$(printf '%s\n' "$OUT" | grep -F 'stack high water' | tail -n 1)"
    [ -n "$_rd_last" ] || fail "root's stack was never scanned"
    _rd_figures="$(printf '%s\n' "$_rd_last" \
        | sed -n 's/^root: stack high water \([0-9][0-9]*\) of [0-9][0-9]*, \([0-9][0-9]*\) free above the thread-local block$/\1 \2/p')"
    [ -n "$_rd_figures" ] || fail "root's last figure reached the wire unreadable: $_rd_last"
    # shellcheck disable=SC2086
    set -- $_rd_figures
    [ "$2" -ge "$_rd_margin" ] || fail "the init reached $1 of root's $_rd_size bytes, leaving $2 \
free above the thread-local block, under KICKOS_MIN_STACK_SIZE $_rd_margin"
    echo "PASS: the init reached $1 of root's $_rd_size bytes, leaving $2 free above the thread-local block"
}

# Each packaged driver the composition <system> names has printed its up line, whole, before line
# <before> of OUT: the `[<driver>] ... up (...)` line its source prints, or the one
# kickos_add_uart_console writes from its UP. A driver that states none is refused rather than
# passed over.
require_drivers_up() { # <system> <before>
    [ -f "$1" ] || fail "no composition at $1"
    for _du in $(sed -n 's/^ *driver: *\([a-z0-9_]*\).*$/\1/p' "$1"); do
        _du_line="$(sed -n "s/^.*\"\(\[$_du\] [^\"]* up ([^\"]*\)\\\\n\".*\$/\1/p" \
            "$(dirname "$0")"/../../system/driver/*/"$_du"/*.cc 2>/dev/null | head -n 1)"
        if [ -z "$_du_line" ]; then
            _du_up="$(find "$(dirname "$0")/../../system/driver" -name CMakeLists.txt -exec awk -v name="$_du" '
                index($0, "kickos_add_uart_console(" name " ") == 1 { on = 1 }
                on && match($0, /UP "[^"]*"/) { print substr($0, RSTART + 4, RLENGTH - 5); on = 0 }' {} + \
                | head -n 1)"
            [ -n "$_du_up" ] || fail "packaged driver $_du states no up line in its source"
            _du_line="[$_du] device up ($_du_up)"
        fi
        after 1 "$_du_line" "up line of $_du"
        [ "$AT" -lt "$2" ] || fail "$_du's up line, at line $AT, follows line $2"
    done
}

# A banner title: the name and its version, `unknown` without a version tag, whatever spacing or
# rule surrounds them. tools/bench/banner.sh's BANNER_TITLE_ERE is the same expression.
KOS_BANNER_TITLE_ERE='(^|[^[:alnum:]_])KickOS[[:space:]]+(unknown|[0-9]+[.][0-9]+[.][0-9]+[-+.A-Za-z0-9]*)([[:space:]=]|$)'

# The line of OUT each boot's banner title is on, one per line, first boot first.
boot_starts() {
    printf '%s\n' "$OUT" | awk -v title="$KOS_BANNER_TITLE_ERE" '$0 ~ title || /^K [0-9]/ { print NR }'
}

# OUT: a silicon capture whole, CR stripped, holding at least one banner title.
capture_whole() { # <log>
    [ -s "$1" ] || jfail no-capture "no capture at $1"
    OUT="$(tr -d '\r' < "$1")"
    [ -n "$(boot_starts)" ] || jfail no-banner "$1 carries no banner, so no boot in it can be read"
}

# OUT: a silicon capture's last boot, from its last banner title on, CR stripped. A flash that
# starts the image before the capture's own reset leaves an earlier boot ahead of it.
capture_out() { # <log>
    capture_whole "$1"
    _co_at="$(boot_starts | tail -n 1)"
    OUT="$(printf '%s\n' "$OUT" | sed -n "${_co_at},\$p")"
}

assert_no_panic() {
    if has_e "$KOS_PANIC_RE"; then
        cfail panic "$1"
    fi
}

# The faulting address the reporters recorded, as bare hex digits, from whichever spelling
# this backend uses. Every one of them is printed only when the address is live, so a match
# is never a stale register.
reported_fault_addr() {
    printf '%s\n' "$OUT" \
        | sed -n -e 's/.*MMFAR=0x\([0-9a-fA-F]*\).*/\1/p' \
                 -e 's/.*BFAR=0x\([0-9a-fA-F]*\).*/\1/p' \
                 -e 's/.*ADDR=0x\([0-9a-fA-F]*\).*/\1/p' \
                 -e 's/.*attempted [a-z]* at 0x\([0-9a-fA-F]*\).*/\1/p' \
        | head -n1
}

# The KICKOS_ARCH of the build a capture judge is handed; empty for a run that boots its image.
judged_arch() { # <board-build>
    if judging_capture; then
        sed -n 's/^KICKOS_ARCH:[A-Z]*=//p' "$1/CMakeCache.txt" 2>/dev/null
    fi
}

# The access the app's first line carrying <literal> announces as `by the store at 0x<hex>` or
# `by the load at 0x<hex>`, as bare hex digits.
announced_site() { # <literal>
    printf '%s\n' "$OUT" | grep -F -- "$1" | head -n1 \
        | sed -n -e 's/.* by the store at 0x\([0-9a-fA-F]*\).*/\1/p' \
                 -e 's/.* by the load at 0x\([0-9a-fA-F]*\).*/\1/p'
}

# The PC of the record under <thread-name>'s kill banner, as bare hex digits.
killed_pc() { # <thread-name>
    printf '%s\n' "$OUT" | KOS_KP_BANNER="$(thread_fault_re "$1")" awk '
        on && /^=== / { exit }
        on && match($0, /^  PC=0x[0-9a-fA-F]+/) { print substr($0, 8, RLENGTH - 7); exit }
        index($0, ENVIRON["KOS_KP_BANNER"]) > 0 { on = 1 }'
}

# armv6m latches no fault address, so its kill record names the faulting instruction alone: the
# record under <thread-name>'s kill banner must carry <site>, the access the app announced, with
# its Thumb bit cleared. Refuses with the tokens site and address.
require_killed_at_site() { # <thread-name> <site hex digits, or empty>
    if [ -z "$2" ]; then
        cfail site "the app announced no access, and an armv6m fault report names only the
      faulting instruction"
    fi
    _ks_pc="$(killed_pc "$1")"
    if [ -z "$_ks_pc" ]; then
        cfail address "the fault report of '$1' carries no PC"
    fi
    if [ "$((0x$_ks_pc))" -ne "$((0x$2 & ~1))" ]; then
        cfail address "'$1' faulted at 0x$_ks_pc, not at the access it announced at 0x$2"
    fi
}

# The thread-kill dump's banner for a named thread, as an ERE; kernel/init/fault.cc owns
# the wording, and four gates pin it through here.
thread_fault_re() { # <thread-name>
    printf "=== THREAD FAULT === thread '%s' killed" "$1"
}

# A board app judge's refusal: `FAIL: <token>: <prose>`. The token is what a planted row in
# tests/static/check_app_judges.sh names, so it stays stable when the prose is reworded.
jfail() { # <token> <prose>
    fail "$1: $2"
}

# Whether this run judges a silicon capture (KOS_CAPTURE) rather than an image it boots.
judging_capture() {
    [ -n "${KOS_CAPTURE:-}" ]
}

# A clause of the verdict a capture does not carry, which the bench reports as owed. The line's
# shape is what tools/bench/bench-fleet.sh reads.
cnot_evaluated() { # <clause>
    echo "NOT EVALUATED: $1"
}

# The bench fittings the rig declares on the captured board, which a capture judge takes as
# `@<fitting>` arguments (tools/bench/rig.sh rig_judge) and never from the environment. They are
# taken out of the judge's own arguments here, so its positional reads never see them.
KOS_FITTINGS=""
if [ -n "${KOS_CAPTURE:-}" ]; then
    _kf_n=$#
    while [ "$_kf_n" -gt 0 ]; do
        case "$1" in
            @*)
                KOS_FITTINGS="$KOS_FITTINGS ${1#@}"
                ;;
            *)
                set -- "$@" "$1"
                ;;
        esac
        shift
        _kf_n=$((_kf_n - 1))
    done
fi

# Whether the rig declares <fitting>; none declared, a clause resting on one is owed.
wired() { # <fitting>
    case " $KOS_FITTINGS " in
        *" $1 "*)
            return 0
            ;;
        *)
            ;;
    esac
    return 1
}

# The one reader of an image's exit status a capture judge may use: a capture carries none, so
# there the clause is owed; a boot fails unless RC is <status>, or for `ended`, not the bound's.
status_clause() { # <clause> <status|ended>
    if judging_capture; then
        cnot_evaluated "$1"
        return 0
    fi
    if [ "$RC" -eq 124 ] && [ -n "${KOS_SILENCE_S:-}" ]; then
        fail "not met: $1 (its console printed no line for ${KOS_SILENCE_S}s, so it was stopped)"
    fi
    if [ "$RC" -eq 124 ]; then
        fail "not met: $1 (the system was still running when the bound ran out)"
    fi
    if [ "$2" != ended ] && [ "$RC" -ne "$2" ]; then
        fail "not met: $1 (it ended with status $RC)"
    fi
}

# fail, refusing through jfail with <token> where the run judges a capture.
cfail() { # <token> <prose>
    if judging_capture; then
        jfail "$1" "$2"
    fi
    fail "$2"
}

# A board app judge's capture, from its last banner on, into OUT, refused if the system died in it
# unless the judge says that it reads such a capture.
judge_capture() { # <app> [may-panic]
    if [ -z "${KOS_CAPTURE:-}" ]; then
        jfail no-capture "no KOS_CAPTURE: $1 is judged from a silicon capture only"
    fi
    capture_out "$KOS_CAPTURE"
    if [ "${2:-}" != may-panic ]; then
        assert_no_panic "a panic in $1"
    fi
}

# after, refusing through jfail.
jafter() { # <token> <from> <literal> <what> [part]
    after_at "$2" "$3" "${5:-}"
    if [ -z "$AT" ]; then
        jfail "$1" "no $4 at or after line $2 of the capture"
    fi
}

# A board app's last act read or wrote what nothing grants it: the thread <thread-name> was
# killed for it, at <address> as the reporter recorded it below that thread's own kill banner.
# Reads OUT. Refuses with the tokens killed and kill-address.
require_killed_at() { # <thread-name> <address>
    _ka_at="$(printf '%s\n' "$OUT" | grep -nE "$(thread_fault_re "$1")" | head -n1 | cut -d: -f1)"
    if [ -z "$_ka_at" ]; then
        jfail killed "no thread kill of '$1' in the capture"
    fi
    _ka_all="$OUT"
    OUT="$(printf '%s\n' "$_ka_all" | sed -n "$((_ka_at + 1)),\$p" \
        | awk '/^=== / { exit } { print }')"
    _ka_got="$(reported_fault_addr)"
    OUT="$_ka_all"
    if [ -z "$_ka_got" ]; then
        jfail kill-address "the fault report of '$1' carries no address"
    fi
    if [ "$((0x$_ka_got))" -ne "$(($2))" ]; then
        jfail kill-address "'$1' was killed at 0x$_ka_got, not at the ungranted $2"
    fi
}

# What the rv64 fault gates share. Each caller keeps its own markers, its own scause constant,
# its own address and the prose every refusal here prints.
#
# The image is expected to fault, so an `ERROR:` line is the image failing to arrange the fault
# rather than the fault under test. OUT and RC carry the run, as after run_image.
run_faulting_image() { # <image>
    need_qemu_machine
    run_image "$1"
    if has "ERROR:"; then
        printf '%s\n' "$OUT" | grep 'ERROR:'
        fail "the image reported a failure instead of faulting"
    fi
}

# What the three helpers below refuse before they assert anything. `[ "" -ne 139 ]` is an error
# in test(1) and not a false condition, and `grep -F -e ""` matches every line, so an empty
# marker and an empty count each turn a refusal into a pass.
require_number() { # <value> <what>
    case "$1" in
        ''|*[!0-9]*) fail "$2 must be a decimal number, got [$1]" ;;
    esac
}

require_literal() { # <value> <what>
    if [ -z "$1" ]; then
        fail "$2 is empty, so every line of the run would match it"
    fi
}

# KOS_LITERAL_N: occurrences of a literal in <text>, counted left to right and
# non-overlapping. Not `grep -c`, which counts the lines that carry a match.
#
# An awk that produced nothing would leave the caller judging an empty count, so the answer
# goes through require_number before it is believed.
literal_count() { # <text> <literal>
    require_literal "$2" "the literal to count"
    _lc_n="$(printf '%s\n' "$1" | KOS_COUNT_PAT="$2" awk '
        BEGIN { pat = ENVIRON["KOS_COUNT_PAT"]; m = length(pat); n = 0 }
        {
            s = $0
            p = index(s, pat)
            while (p > 0) {
                n++
                s = substr(s, p + m)
                p = index(s, pat)
            }
        }
        END { print n }')"
    require_number "$_lc_n" "the count of '$2'"
    KOS_LITERAL_N="$_lc_n"
}

# The same count over OUT.
count_literal() { # <literal>
    literal_count "$OUT" "$1"
    KOS_COUNT="$KOS_LITERAL_N"
}

# KOS_FIELD_N: occurrences of a record `<name>=<value>` in <text>, the value whole. A substring
# count reads `scause=0xdead` as a hit for `scause=0xd` and `ADDR=0x80201000` as a hit for
# `ADDR=0x8020100`. The value ends at the first character that could not continue it, or at end
# of line.
#
# Not `grep -c`, for the reason literal_count is not: it counts the lines carrying a match, so
# two records that reached the wire on one physical line are one hit, and an exactly-once
# reading of a field passes on a doubled record. The boundary characters are tested and not
# consumed, so two records sharing one separator are both counted.
#
# A name or value carrying anything but an identifier character refuses rather than being
# escaped, which is also what makes the record's single `=` the only one: two occurrences of the
# record cannot overlap, so advancing past a hit cannot skip another.
field_count() { # <text> <name> <value>
    require_literal "$2" "the field name"
    require_literal "$3" "the field value"
    case "$2$3" in
        *[!0-9A-Za-z_]*)
            fail "the field record '$2=$3' holds a character this matcher does not model, so
      its count is UNKNOWN and not zero" ;;
    esac
    _fc_n="$(printf '%s\n' "$1" | KOS_FIELD_PAT="$2=$3" awk '
        # index() over a spelled-out set, not a range compare: a range rests on the locale
        # collation, where `_` can sort among the letters. An empty character is not a word
        # character, and index() answers 1 for the empty string, so it is refused first.
        function word(c) {
            if (c == "") { return 0 }
            return index("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_", c)
        }
        BEGIN { pat = ENVIRON["KOS_FIELD_PAT"]; m = length(pat); n = 0 }
        {
            L = length($0)
            at = 1
            p = index(substr($0, at), pat)
            while (p > 0) {
                b = at + p - 1
                bc = ""
                if (b > 1) { bc = substr($0, b - 1, 1) }
                ac = ""
                if (b + m - 1 < L) { ac = substr($0, b + m, 1) }
                if (word(bc) == 0 && word(ac) == 0) { n++ }
                at = b + m
                p = index(substr($0, at), pat)
            }
        }
        END { print n }')"
    require_number "$_fc_n" "the count of '$2=$3'"
    KOS_FIELD_N="$_fc_n"
}

# The same count over OUT.
count_field() { # <name> <value>
    field_count "$OUT" "$1" "$2"
    KOS_COUNT="$KOS_FIELD_N"
}

# Why a numbered writer's lines on <text> are not accounted for, empty when they are: each whole
# line matching <ere>, its first group the number, must carry one of <expected>, each spent once,
# and at least one line must match. The s command's delimiter is a control byte, since <ere> holds
# `/`.
numbered_verdict() { # <text> <ere> <expected>...
    _ne_text="$1"
    _ne_ere="$2"
    shift 2
    _ne_d="$(printf '\001')"
    if ! _ne_nums="$(printf '%s\n' "$_ne_text" \
            | sed -nE "s${_ne_d}^${_ne_ere}\$${_ne_d}\\1${_ne_d}p")"; then
        echo "is read through a pattern sed refuses: $_ne_ere"
        return
    fi
    if [ -z "$_ne_nums" ]; then
        echo "never matches a line on the wire: $_ne_ere"
        return
    fi
    _ne_extra="$(printf '%s\n' "$_ne_nums" | awk -v want="$*" '
        BEGIN { n = split(want, w, " "); for (i = 1; i <= n; i++) { left[w[i]]++ } }
        { if (left[$0] > 0) { left[$0]--; next } print; exit }')"
    if [ -n "$_ne_extra" ]; then
        echo "$_ne_extra is on the wire more often than its writer numbered it"
    fi
}

# A numbered writer's lines on OUT: some present, none repeated past its numbering, none it never
# numbered.
require_numbered() { # <ere> <what> <expected>...
    _rn_ere="$1"
    _rn_what="$2"
    shift 2
    _rn_bad="$(numbered_verdict "$OUT" "$_rn_ere" "$@")"
    [ -z "$_rn_bad" ] || fail "$_rn_what $_rn_bad"
}

# The parse require_numbered rests on, planted with the real patterns' shape: a slash in the
# pattern, a line repeated past its numbering, a number never given and a pattern matching nothing.
numbered_matcher_control() {
    _nmc="w/x: 1 out
w/x: 2 out
w/x: 2 out"
    [ "$(numbered_verdict "$_nmc" 'w/x: ([0-9]+) out' 1 2)" \
        = "2 is on the wire more often than its writer numbered it" ] \
        || fail "the numbered-line parse misses a planted line repeated past its numbering"
    [ -n "$(numbered_verdict "$_nmc" 'w/x: ([0-9]+) out' 1 3 2)" ] \
        || fail "the numbered-line parse accepts a planted number its writer never gave"
    [ -z "$(numbered_verdict "$_nmc" 'w/x: ([0-9]+) out' 1 2 2)" ] \
        || fail "the numbered-line parse refuses a planted capture whose lines are all numbered"
    [ -n "$(numbered_verdict "$_nmc" 'w/y: ([0-9]+) out' 1 2 2)" ] \
        || fail "the numbered-line parse reads a pattern matching no planted line as accounted for"
}

# The occurrence counter, before an exactly-once refusal rests on it: a counter that answers 2 here
# is counting lines, and a doubled fault reads as a single one.
literal_matcher_control() {
    _lmc="=== THREAD FAULT === thread 'a' killed=== THREAD FAULT === thread 'b' killed
=== THREAD FAULT === thread 'c' killed"
    literal_count "$_lmc" "=== THREAD FAULT ==="
    [ "$KOS_LITERAL_N" -eq 3 ] \
        || fail "the literal counter answers $KOS_LITERAL_N for a planted record carrying the
      marker three times over two lines, two of them on ONE line: it counts lines and not
      occurrences, so a doubled fault dump passes as a single one"
    literal_count "$_lmc" "=== BUS FAULT ==="
    [ "$KOS_LITERAL_N" -eq 0 ] \
        || fail "the literal counter reports a marker the planted record does not carry, so
      every count it takes is unattributable"
}

# The field matcher, before it is asked to report an absence: a planted record counts once for its
# own value and not at all for a value it merely begins with.
field_matcher_control() {
    _fmc="  PC=0x80001234 scause=0xdead
  ADDR=0x80201000"
    field_count "$_fmc" ADDR 0x80201000
    [ "$KOS_FIELD_N" -eq 1 ] \
        || fail "the field matcher counted $KOS_FIELD_N hit(s) for the address a planted
      record names, so it cannot find the record the assertions below rest on"
    field_count "$_fmc" ADDR 0x8020100
    [ "$KOS_FIELD_N" -eq 0 ] \
        || fail "the field matcher counts a planted ADDR=0x80201000 as a hit for
      ADDR=0x8020100, so a fault at a longer address passes as the address asserted"
    field_count "$_fmc" scause 0xdead
    [ "$KOS_FIELD_N" -eq 1 ] \
        || fail "the field matcher counted $KOS_FIELD_N hit(s) for the cause a planted record
      names"
    field_count "$_fmc" scause 0xd
    [ "$KOS_FIELD_N" -eq 0 ] \
        || fail "the field matcher counts a planted scause=0xdead as a hit for scause=0xd, so
      a fault with a longer cause code passes as the cause asserted"
    field_count "$_fmc" ADDR 0x80201001
    [ "$KOS_FIELD_N" -eq 0 ] \
        || fail "the field matcher reports an address the planted record does not carry"
    # The same-line duplicate, and the arm above is the near miss it needs: the planted record
    # there carries the address once, so a matcher that answers 1 to both cannot be told from
    # one that counts occurrences.
    _fmc_dup="  ADDR=0x80201000 PC=0x1 ADDR=0x80201000
  ADDR=0x80201000"
    field_count "$_fmc_dup" ADDR 0x80201000
    [ "$KOS_FIELD_N" -eq 3 ] \
        || fail "the field matcher answers $KOS_FIELD_N for a planted record carrying the
      address three times over two lines, two of them on ONE line: it counts lines and not
      occurrences, so a doubled fault record passes as a single one"
    field_count "$_fmc_dup" ADDR 0x8020100
    [ "$KOS_FIELD_N" -eq 0 ] \
        || fail "the field matcher counts a doubled ADDR=0x80201000 as a hit for
      ADDR=0x8020100, so a fault at a longer address passes as the address asserted"
}

# Exactly one occurrence of a gate's fault-dump marker. The absence prose is the caller's,
# because what a missing dump means is the whole of what that gate asserts; a repeat prose is
# given where a second dump means something more than a repeated fault.
#
# Never a control marker: a control's absence and its repetition are two different findings.
# check_deadstack.sh asserts its control on its own lines.
require_single_marker() { # <marker> <absence-prose> [repeat-prose]
    require_literal "$1" "the fault-dump marker"
    literal_matcher_control
    count_literal "$1"
    if [ "$KOS_COUNT" -gt 1 ]; then
        cfail doubled "fault-dump marker '$1' appeared $KOS_COUNT times${3:+: $3}"
    fi
    require_on_wire "$1" "fault-dump marker '$1' missing: $2" marker
}

# A fault record's field, whole: field_count pins the value's end. The record <context-ere> selects
# is printed above a refusal.
require_field_on_wire() { # <name> <value> <context-ere> <prose>
    count_field "$1" "$2"
    if [ "$KOS_COUNT" -gt 0 ]; then
        return
    fi
    if [ -n "$3" ]; then
        printf '%s\n' "$OUT" | grep -E "$3" || :
    fi
    fail "$4"
}

# The three assertions an RV64 fault record carries: the address the caller computed, the cause
# the caller spells out as a scause constant, and the image's exit status. Every refusal prints
# the record's own lines first. Each field is matched whole, through field_count above, whose
# control runs here before any of the three is judged.
#
# scause is the whole of what this architecture publishes about the access: no fault-status
# field and no level field sits beside it (RISC-V Privileged ISA, Supervisor Cause Register).
require_rv64_fault_at() { # <addr-hex> <addr-prose> <scause-hex> <cause-prose> <expect-status>
    require_literal "$1" "the faulting address"
    require_literal "$3" "the scause constant"
    require_number "$5" "the expected exit status"
    require_number "$RC" "the status the run reported"
    field_matcher_control
    require_field_on_wire ADDR "0x$1" 'ADDR=|scause=' \
        "the record faults somewhere other than 0x$1, $2"
    require_field_on_wire scause "$3" 'scause=' "the cause is not $4"
    if [ "$RC" -ne "$5" ]; then
        fail "expected exit $5, got $RC"
    fi
}
