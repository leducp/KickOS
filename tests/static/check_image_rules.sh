#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# The rules a linked image holds that no build rule can see, read out of the image itself. Each
# rule prints one line per finding, and each is run a second time on a planted copy of this
# image's own listing, which it must refuse, so a rule that has stopped reading is not a pass.
#
#   rv64_wx      no boot-table entry (.mmu_boot) that points to a table sets a bit at 54 or above, every
#                leaf holds there what the chip gives kernel_l1's memory and its devices ([memory device],
#                three hex digits each, 000 by default) and is R, not U and not W+X; kernel_l1's 512 entries are all
#                valid leaves, the first output a level-2 boundary and entry i outputting it plus
#                i * 2 MiB; every allocated section in the kernel window lies under kernel_l1
#                leaves that are X where it is executable and W where it is writable and not TLS
#   rv64_gp      kernel .text names gp only to seat it: `auipc gp,0x0` then `ld gp,N(gp)`, or
#                `li gp` or `mv gp`, and holds two such pairs at least. gp is the app's anchor
#                and U-mode writes it. The read-only data the map places inside .text is not
#                code, so a word of it decoding as an instruction naming gp is no finding
#   rv32_trap    kickos_rv_mtvec holds KICKOS_MAX_IRQ slots, each a 4-byte `j` to a symbol's
#                start, at BASE + 4*i; every target
#                seats gp with the auipc/addi pair before its first transfer and names gp nowhere
#                above it; the image writes mtvec once; switch.S's object has no R_RISCV_RELAX
#   arm64_entry  _start selects SP_ELx before its first write to SP; arch_timer_disarm and
#                kickos_armv8a_percore_init take an ISB between the CNTP_CTL_EL0 disable and
#                their next Device write or branch
#   rv_entry     _start executes fence.i before its first mret, jal or jalr: a loader's stores
#                reach a hart's fetch only after that hart's own FENCE.I
#   c6_lp_stub   the LP reset stub HP copies (kickos_c6_amp_lp_stub_start to _end) executes
#                fence.i before its jr t0 into node 1's image, which another hart stored
#   ctor         every .init_array input the map places lies in __init_array_start/_end,
#                __kickos_app_init_array_start/_end or one image's __kickos_image<n>_ctor_start
#                /_end, and none comes from a KickOS-owned object,
#                read for an image linked on its own first from that image's own map, whose
#                .init_array inputs add up to what the final map places of the image's object;
#                a map stating either output section of the two windows nowhere is refused
#   cpu_id       at one core no image defines arch_cpu_id
#   no_alloc     an image whose programs never allocate defines no _malloc_r or _free_r in its
#                ELF or any embedded program's, read where kos_thread_exit is defined: newlib's
#                allocator is in every link's archive members, and --gc-sections alone drops it
#   arm64_window  in both boot roots' level-2 tables (kickos_arm64_ram_table and
#                kickos_arm64_kernel_ram_table) every valid block holding part of the window all AMP
#                nodes write selects the MAIR_EL1 slot given, is inner shareable where that slot is 0, the
#                cached one, and those blocks cover the whole window. Nothing outside those two tables
#                is read. Cores do not keep a cached block that is not shareable coherent.
#                No emulator models a data cache, so no run misses a wrong type
#   rv64_node_map  the kernel window's boot table (kickos_rv64_kernel_l1) maps every 2 MiB of the two
#                spans given, an AMP node's slice and the window every node writes, each with the
#                memory type given with it (bits 63:54, as rv64_wx takes them), and nothing else:
#                a peer's slice left mapped shows in no run, the PMP refusing the access as well.
#                Takes a relocatable object too
#   rx_user_psw  no .kickos_image<n>_text instruction is clrpsw i, setpsw i or an mvtc to psw:
#                user mode ignores a write to PSW.I without a trap, so an interrupt mask
#                there masks nothing
#   armv7m_kernel_fp  no instruction outside the .kickos_image<n> sections is an FP one but the
#                switcher's own, in PendSV_Handler and SVC_Handler, whose tail after the
#                kickos_armv7m_svc_pend_read label is still SVC_Handler's, and the fault exit's
#                clear in arch_fault_redirect_to_exit, after it drops the pending lazy save: any
#                other fires a thread's pending lazy FP save before a PSP guard has bounded the
#                frame it writes
#   before_copy  Reset_Handler up to its call of kickos_ranges_init, and every function it calls by
#                name on the way, stay out of .kernel_code, which that call copies to RAM: one
#                that lies there has no code yet, so it lacks KICKOS_BEFORE_COPY
#   x86_64_kernel_vec  no instruction outside the embedded program's text (.kimg<n>t) is a vector
#                or x87 one but the port's own: XSAVE64 and XRSTOR64 in the switch paths, XSETBV and
#                XGETBV in the enable. A thread's vector state is live across every kernel entry
#   weak         no weak symbol outside the allowlist given, in any of the archives given after it or
#                in the image: a seam is never one (arch/CMakeLists.txt). A C++ mangled name is not
#                read, vague linkage being weak too, and every seam has C linkage
#   barrier      each function given holds the barrier given with it, ahead of the instruction given
#                third if any: `<symbol>=<barrier>[=<instruction>]`, the last two as EREs. No
#                emulator reorders memory as the ISA allows, so no run misses a barrier. Not read:
#                on which side of its own store or load the barrier stands
#
# usage: check_image_rules.sh <rule> <objdump> <elf> [arg]...
#   The nm and readelf beside <objdump> read the symbols and sections.

set -eu
. "$(dirname "$0")/../lib/gate.sh"

_usage="usage: check_image_rules.sh <rule> <objdump> <elf> [arg]..."
RULE="${1:?$_usage}"
OD="${2:?$_usage}"
ELF="${3:?$_usage}"
shift 3
NM="${OD%objdump}nm"
RE="${OD%objdump}readelf"
[ -f "$ELF" ] || fail "no image at $ELF"
for _t in "$OD" "$NM" "$RE"; do
    [ -x "$_t" ] || fail "no binutils tool at $_t"
done

scratch_dir
_floor=100
case "$ELF" in *.o | *.obj) _floor=5 ;; esac
image_listing "$ELF" "$NM" "$OD" "$_floor" --no-show-raw-insn
D="$TMP/dis"
N="$TMP/nm"
S="$TMP/sec"
W="$TMP/words"
X=""

AWKLIB='
function hex(s, n, i) {
    sub(/^0x/, "", s)
    for (i = 1; i <= length(s); i++) n = n * 16 + index("0123456789abcdef", substr(s, i, 1)) - 1
    return n + 0
}
function bit(n, k) { return int(n / 2 ^ k) % 2 }
function insn(l) {
    sub(/^[^:]*:[ \t]*/, "", l)
    sub(/[ \t]*(# |\/\/).*$/, "", l)
    gsub(/[ \t]+/, " ", l)
    sub(/ $/, "", l)
    return l
}
'

addr_of() { # <symbol>
    awk -v s="$1" '$NF == s { print $1; exit }' "$N"
}

# The ordinal of the first <need> past <open> against the first <close> past it, in <symbol>'s
# body, through the shared scope and window (tests/lib/objdump_window.awk).
cat > "$TMP/order.awk" <<'AWK'
win_n > win_open_n && need == 0 && win_text ~ needre { need = win_n }
END { if (need == 0 || need > win_close_n) print "#" need + 0 " against #" win_close_n }
AWK
cat > "$TMP/held.awk" <<'AWK'
win_text ~ needre { held = 1 }
END { if (!held) print "not in its " win_n " instruction(s)" }
AWK
order() { # <symbol> <open-ere> <need-ere> <close-ere>
    _r="$(scoped_body "$TMP/order.awk" "$D" "$1" -v win_open="$2" -v needre="$3" \
        -v win_close="$4")"
    [ -z "$_r" ] || echo "$1: /$3/ does not stand between /$2/ and /$4/: $_r"
}

rule_rv64_wx() {
    _l1="$(addr_of kickos_rv64_kernel_l1)"
    [ -n "$_l1" ] || { echo "no kickos_rv64_kernel_l1"; return; }
    awk -v l1="$_l1" -v mem="$LEAF_MEM" -v dev="$LEAF_DEV" "$AWKLIB"'
        FNR == NR {
            lo = hex(substr($2, 15, 2))
            i = (hex(substr($1, 9)) - hex(substr(l1, 9))) / 8
            mine = substr($1, 1, 8) == substr(l1, 1, 8) && i >= 0 && i < 512
            if (mine) {
                seen++
                out[i] = int(hex($2) / 1024) % 2 ^ 44 * 4096
                if (!bit(lo, 0)) print $1 ": kernel_l1[" i "] is invalid"
                else if (lo % 16 < 2) print $1 ": kernel_l1[" i "] points to a table, not a leaf"
            }
            if (!bit(lo, 0)) next
            top = substr($2, 1, 2) int(hex(substr($2, 3, 1)) / 4) * 4
            want = "000"
            if (lo % 16 >= 2 && mine) want = mem
            if (lo % 16 >= 2 && !mine) want = dev
            if (top != want) print $1 ": holds " top " at bit 54 and above, not " want
            if (lo % 16 < 2) next
            if (!bit(lo, 1)) print $1 ": a leaf without R is write-only"
            if (bit(lo, 4)) print $1 ": a leaf grants the unprivileged level"
            if (bit(lo, 2) && bit(lo, 3)) print $1 ": a leaf is writable and executable"
            if (mine) r[i] = lo
            next
        }
        $4 ~ /A/ && hex($3) > 0 && substr($2, 1, 8) == substr(l1, 1, 8) \
            && int(hex(substr($2, 9)) / 2 ^ 30) == int(hex(substr(l1, 9)) / 2 ^ 30) {
            off = hex(substr($2, 9)) % 2 ^ 30
            for (i = int(off / 2 ^ 21); i <= int((off + hex($3) - 1) / 2 ^ 21) && i < 512; i++) {
                if ($4 ~ /X/ && !bit(r[i], 3)) print $1 " is fetched from and kernel_l1[" i "] is not executable"
                if ($4 ~ /W/ && $4 !~ /T/ && !bit(r[i], 2)) print $1 " is stored into and kernel_l1[" i "] is read-only"
            }
        }
        END {
            if (seen != 512) print "kernel_l1 holds " seen + 0 " entries, not 512"
            if (out[0] % 2 ^ 30) printf "kernel_l1[0] outputs 0x%x, which no level-2 slot spans\n", out[0]
            for (i = 1; i < seen; i++)
                if (out[i] != out[0] + i * 2 ^ 21)
                    printf "kernel_l1[%d] outputs 0x%x, not 0x%x\n", i, out[i], out[0] + i * 2 ^ 21
        }' "$W" "$S"
}
ctl_rv64_wx() {
    awk 'n == 0 && $2 ~ /[13579bdf]$/ { $2 = "00000000000000df"; n = 1 } 1' "$W" > "$TMP/w.p"
    W="$TMP/w.p"
}

rule_rv64_gp() {
    awk "$AWKLIB"'
        FNR == NR {
            # The discarded input sections come first, each listed at address 0.
            if (/^Linker script and memory map/) placed = 1
            at = ""
            if (want && $1 ~ /^0x/) { at = $1; size = $2 }
            want = 0
            if (placed && $1 ~ /^\.s?rodata/) {
                if ($2 ~ /^0x/) { at = $2; size = $3 }
                else want = 1
            }
            if (at != "") { r = nr++; lo[r] = hex(substr(at, 11)); hi[r] = lo[r] + hex(size) }
            next
        }
        /^Disassembly of section / { text = ($4 == ".text:"); next }
        !text || !/^[ \t]*[0-9a-f]+:/ { next }
        {
            a = $1; sub(/:$/, "", a); a = hex(substr(a, length(a) - 7))
            for (r = 0; r < nr; r++) if (a >= lo[r] && a < hi[r]) next
            t = insn($0); m = t; sub(/ .*/, "", m); o = substr(t, length(m) + 2)
            anchor = (m == "auipc" && o == "gp,0x0")
            ok = anchor || ((m == "li" || m == "mv") && o ~ /^gp,/) \
                || (m == "ld" && o ~ /^gp,-?[0-9]*\(gp\)$/ && prev)
            if (!ok && o ~ /(^|[^0-9A-Za-z_])gp([^0-9A-Za-z_]|$)/) print t
            if (m == "ld" && o ~ /^gp,-?[0-9]*\(gp\)$/ && prev) pairs++
            prev = anchor
            n++
        }
        END {
            if (n < 200) print "only " n + 0 " instruction(s) in .text"
            if (pairs < 2) print "only " pairs + 0 " paired gp anchor(s) in .text"
        }' "$X" "$D"
}
ctl_rv64_gp() {
    awk '{ print } /^Disassembly of section \.text:/ { print "    0:\tld\ta0,0(gp)" }' "$D" > "$TMP/d.p"
    D="$TMP/d.p"
}

rule_rv32_trap() {
    awk "$AWKLIB"'
        /^[0-9a-f]+ <.*>:$/ { b = $2; gsub(/[<>:]/, "", b); next }
        !/^[ \t]*[0-9a-f]+:/ { next }
        { t = insn($0); m = t; sub(/ .*/, "", m); sub(/^c\./, "", m); o = substr(t, length(m) + 2) }
        FNR == NR {
            if (m ~ /^csrr?[wsc]i?$/ && o ~ /(^|,)mtvec(,|$)/) w++
            if (b != "kickos_rv_mtvec") next
            a = $1; sub(/:$/, "", a)
            if (!ns++) base = hex(a)
            if (hex(a) != base + 4 * (ns - 1)) print "mtvec slot " ns - 1 " is not at BASE + 4*" ns - 1
            if (t !~ /^j [0-9a-f]+ <[^+>]+>$/) { print "mtvec slot is not a jump to a symbol: " t; next }
            g = t; sub(/.*</, "", g); sub(/>$/, "", g)
            if (!(g in tgt)) { tgt[g] = 1; nt++ }
            next
        }
        !(b in tgt) || (b in done) { next }
        m ~ /^(beqz?|bnez?|bltu?|bgeu?|blez|bgez|bltz|bgtz|bgtu?|bleu?|j|jal|jalr|jr|ret|tail|mret|ecall|ebreak)$/ {
            if (!seat[b]) print b " reaches " t " before it seats gp"
            done[b] = 1
            next
        }
        hi[b] {
            hi[b] = 0
            if (m ~ /^(addi|mv)$/ && o ~ /^gp,gp(,-?[0-9]+)?$/) { seat[b] = 1; next }
            print b ": auipc gp is not followed by its addi"
        }
        !seat[b] && m == "auipc" && o ~ /^gp,/ { hi[b] = 1; next }
        !seat[b] && o ~ /(^|[^0-9A-Za-z_])gp([^0-9A-Za-z_]|$)/ { print b " names gp above its seat: " t }
        END {
            if (w != 1) print w + 0 " mtvec write(s) in the image"
            if (!nt) print "no kickos_rv_mtvec slot"
            if (ns != slots) print "kickos_rv_mtvec holds " ns + 0 " slot(s) and KICKOS_MAX_IRQ is " slots
            for (g in tgt) if (!(g in done)) print g ": no control transfer read"
        }' slots="$SLOTS" "$D" "$D"
    awk '/file format/ { m = ($1 == "switch.S.obj:"); n += m }
        m && /R_RISCV_RELAX/ { print "switch.S.obj carries R_RISCV_RELAX at " $1 }
        END { if (n != 1) print n + 0 " switch.S.obj member(s) in the arch archive" }' "$X"
}
ctl_rv32_trap() {
    awk '{ print } $2 == "<trap_entry>:" { print "    0:\tlw\tt1,-1444(gp)" }' "$D" > "$TMP/d.p"
    D="$TMP/d.p"
}

rule_arm64_entry() {
    order _start "" '^msr spsel,' '^(mov|add|sub|and|orr|eor|mvn) sp,'
    for _s in arch_timer_disarm kickos_armv8a_percore_init; do
        order "$_s" '^msr cntp_ctl_el0,' '^isb' '^(b|bl|blr|br|str|strb|strh|stp|stlr|stlrb|stlrh)( |$)'
    done
}
ctl_arm64_entry() {
    grep -v "${TAB}isb" "$D" > "$TMP/d.p" || true
    D="$TMP/d.p"
}

rule_rv_entry() {
    order _start "" '^fence[.]i$' '^(mret|jal|jalr)( |$)'
}
ctl_rv_entry() {
    grep -v "${TAB}fence[.]i" "$D" > "$TMP/d.p" || true
    D="$TMP/d.p"
}

rule_weak() {
    awk 'FNR == NR { if ($1 !~ /^#/) allow[$1] = 1; next }
        NF > 1 && $(NF - 1) ~ /^[wWvV]$/ && $NF !~ /^_?_Z/ && $NF !~ /^__kickos_absent_/ \
            && !($NF in allow) { print "weak symbol " $NF }' \
        "$X" "$N" | sort -u
}
ctl_weak() {
    { cat "$N"; echo "00000000 00000004 W arch_planted_seam"; } > "$TMP/n.p"
    N="$TMP/n.p"
}

rule_barrier() {
    printf '%s\n' "$BARRIERS" | while IFS='=' read -r _sym _need _send; do
        if [ -n "$_send" ]; then
            order "$_sym" "" "$_need" "$_send"
            continue
        fi
        _r="$(scoped_body "$TMP/held.awk" "$D" "$_sym" -v needre="$_need")"
        [ -z "$_r" ] || echo "$_sym holds no /$_need/: $_r"
    done
}
ctl_barrier() {
    grep -vE "${TAB}(fence|dmb|dsb|isb|mfence|tlbi)" "$D" > "$TMP/d.p"
    D="$TMP/d.p"
}

# fence.i is 0x0000100f and jr t0 (jalr zero, 0(t0)) 0x00028067; the stub is norvc.
rule_c6_lp_stub() {
    awk -v lo="$LP_LO" -v hi="$LP_HI" "$AWKLIB"'
        hex($1) < hex(lo) || hex($1) >= hex(hi) { next }
        { n++ }
        !f && $2 == "0000100f" { f = n }
        !j && $2 == "00028067" { j = n }
        END {
            if (!n) print "no word between kickos_c6_amp_lp_stub_start and _end"
            else if (!j) print "the stub holds no jr t0"
            else if (!f || f > j) print "fence.i at word #" f + 0 ", jr t0 at #" j
        }' "$W"
}
ctl_c6_lp_stub() {
    sed 's/ 0000100f$/ 00000013/' "$W" > "$TMP/w.p"
    W="$TMP/w.p"
}

rule_ctor() {
    _wins="$(awk '$NF ~ /^_*kickos_image[0-9]+_ctor_(start|end)$/ {
            n = $NF; sub(/^_*kickos_image/, "", n); k = n; sub(/_ctor_.*/, "", k)
            if (n ~ /start$/) lo[k] = $1; else hi[k] = $1
        }
        END { for (k in lo) if (k in hi) printf "%s:%s:%s ", k, lo[k], hi[k] }' "$N")"
    awk -v ps="$(addr_of __init_array_start)" -v pe="$(addr_of __init_array_end)" \
        -v as="$(addr_of __kickos_app_init_array_start)" -v ae="$(addr_of __kickos_app_init_array_end)" \
        -v wins="$_wins" \
        "$AWKLIB"'
        BEGIN {
            if (ps == "" || pe == "" || as == "" || ae == "") print "a constructor window bound is missing"
            nw = split(wins, w, " ")
            for (i = 1; i <= nw; i++) { split(w[i], b, ":"); wlo[b[1]] = hex(b[2]); whi[b[1]] = hex(b[3]) }
        }
        FNR == 1 {
            on = 0
            img = ""
            if (FILENAME ~ /\.kimg\/image[0-9]+\.map$/) {
                img = FILENAME
                sub(/\.map$/, "", img)
                sub(/.*\.kimg\/image/, "", img)
                own[img] += 0
            }
        }
        /^Linker script and memory map/ { on = 1; next }
        !on { next }
        img == "" && /^\.init_array([ \t]|$)/ { win_k++ }
        img == "" && /^\.kickos_(app|image[0-9]+)_init_array([ \t]|$)/ { win_a++ }
        pend != "" { name = pend; pend = ""; a = $1; s = $2; o = $3 }
        pend == "" && /^ \.init_array/ {
            if (NF == 1) { pend = $1; next }
            name = $1; a = $2; s = $3; o = $4
        }
        name == "" || hex(s) == 0 { name = ""; next }
        {
            x = hex(a)
            e = x + hex(s)
            if (o ~ /libkickos_(kernel|arch_[a-z0-9]+|chip_[a-z0-9]+|lib)\.a|kickos_string\.dir\//)
                print o " is KickOS-owned and holds a constructor"
            if (img != "") {
                own[img] += hex(s)
                name = ""
                next
            }
            n = ""
            if (o ~ /\/kickos_image[0-9]+\.o$/) {
                n = o
                sub(/.*\/kickos_image/, "", n)
                sub(/\.o$/, "", n)
                image[n] += hex(s)
            }
            if (n != "" && (n in wlo))
                inside = x >= wlo[n] && e <= whi[n]
            else
                inside = (x >= hex(ps) && e <= hex(pe)) || (x >= hex(as) && e <= hex(ae))
            if (!inside)
                print o ": " name " at " a " is in no constructor window"
            name = ""
        }
        END {
            if (!win_k || !win_a) print "the map states no .init_array or no image constructor window output section"
            for (n in image)
                if (!(n in own)) print "image " n " places constructors and its own map is not read"
            for (n in own)
                if (own[n] != image[n] + 0)
                    print "image " n "\047s own map holds " own[n] " byte(s) of .init_array and the final map places " image[n] + 0
        }' "$X" $XI
}
ctl_ctor() {
    if [ -n "$XI" ]; then
        _first="${XI%% *}"
        _p="$TMP/planted_$(basename "$_first")"
        { cat "$_first"; printf ' .init_array    0x0        0x4 libkickos_kernel.a(planted.cc.obj)\n'; } > "$_p"
        XI="$_p${XI#"$_first"}"
        return
    fi
    cp "$X" "$TMP/m.p"
    printf ' .init_array    0x%s        0x4 libkickos_kernel.a(planted.cc.obj)\n' \
        "$(addr_of __kickos_app_init_array_start)" >> "$TMP/m.p"
    X="$TMP/m.p"
}

# A call from flash into RAM is out of a branch's reach, so the linker routes it through a veneer.
rule_before_copy() {
    awk "$AWKLIB"'
        FNR == NR { if ($1 == ".kernel_code") { lo = hex($2); hi = lo + hex($3) } next }
        /^[0-9a-f]+ <.*>:$/ { f = $2; gsub(/[<>:]/, "", f); if (f in at) f = ""; else at[f] = hex($1); next }
        f == "" || (f == "Reset_Handler" && copied) || !/^[ \t]*[0-9a-f]+:/ { next }
        {
            t = insn($0)
            if (t !~ /^(bl|b)(\.[nw])? [0-9a-f]+ <[^+>]+>$/) next
            sub(/.*</, "", t); sub(/>$/, "", t)
            calls[f] = calls[f] " " t
            if (f == "Reset_Handler" && t == "kickos_ranges_init") copied = 1
        }
        END {
            if (!hi) print "the image has no .kernel_code"
            if (!copied) print "Reset_Handler does not call kickos_ranges_init"
            n = 1; todo[1] = "Reset_Handler"; seen["Reset_Handler"] = 1
            for (i = 1; i <= n; i++) {
                g = todo[i]
                if (g ~ /_veneer$/ || (at[g] >= lo && at[g] < hi))
                    print g " runs before the kernel\047s code is copied to RAM, and lies there"
                k = split(calls[g], c, " ")
                for (j = 1; j <= k; j++) if (!(c[j] in seen)) { seen[c[j]] = 1; todo[++n] = c[j] }
            }
        }' "$S" "$D"
}
ctl_before_copy() {
    awk '{ print } $2 == "<Reset_Handler>:" { print "    0:\tbl\t0 <__planted_veneer>" }' "$D" > "$TMP/d.p"
    D="$TMP/d.p"
}

rule_cpu_id() {
    awk '$NF ~ /^_*(arch_cpu_id|Z11arch_cpu_idv)$/ { print "a one-core image defines " $NF }' "$N"
}
ctl_cpu_id() {
    { cat "$N"; echo "00000000 00000004 T arch_cpu_id"; } > "$TMP/n.p"
    N="$TMP/n.p"
}

rule_no_alloc() {
    awk '$NF ~ /^_?kos_thread_exit$/ { e = 1 }
        $NF ~ /^_?_(malloc|free)_r$/ { print "an image that never allocates defines " $NF }
        END { if (!e) print "no kos_thread_exit defined, so no program of the image was read" }' "$N"
}
ctl_no_alloc() {
    { cat "$N"; echo "00000000 00000004 t _free_r"; } > "$TMP/n.p"
    N="$TMP/n.p"
}

rule_arm64_window() {
    awk -v t1="$T1" -v t2="$T2" -v base="$WIN_BASE" -v size="$WIN_SIZE" -v want="$WIN_ATTR" \
        "$AWKLIB"'
        {
            x = hex($1)
            if (x >= t1 && x < t1 + 4096) t = "kickos_arm64_ram_table"
            else if (x >= t2 && x < t2 + 4096) t = "kickos_arm64_kernel_ram_table"
            else next
            lo = hex(substr($2, 15, 2))
            if (lo % 4 != 1) next
            out = hex(substr($2, 5, 12))
            out -= out % 2 ^ 21
            if (out + 2 ^ 21 <= base || out >= base + size) next
            n[t]++
            if (int(lo / 4) % 8 != want)
                printf "%s: the window block at 0x%x selects MAIR slot %d, not %d\n", t, out, int(lo / 4) % 8, want
            sh = hex(substr($2, 14, 1)) % 4
            if (want == 0 && sh != 3)
                printf "%s: the cached window block at 0x%x has shareability %d, not 3, inner\n", t, out, sh
        }
        END {
            blocks = int((base + size - 1) / 2 ^ 21) - int(base / 2 ^ 21) + 1
            split("kickos_arm64_ram_table kickos_arm64_kernel_ram_table", ts, " ")
            for (i = 1; i <= 2; i++)
                if (n[ts[i]] != blocks)
                    printf "%s maps %d of the window'"'"'s %d block(s)\n", ts[i], n[ts[i]], blocks
        }' "$W"
}
ctl_arm64_window() {
    awk -v t1="$T1" -v base="$WIN_BASE" -v size="$WIN_SIZE" "$AWKLIB"'
        !done && hex($1) >= t1 && hex($1) < t1 + 4096 && hex(substr($2, 15, 2)) % 4 == 1 {
            out = hex(substr($2, 5, 12))
            out -= out % 2 ^ 21
            if (out + 2 ^ 21 > base && out < base + size) {
                lo = hex(substr($2, 15, 2))
                $2 = substr($2, 1, 14) sprintf("%02x", (lo + 4) % 256)
                done = 1
            }
        }
        { print }' "$W" > "$TMP/w.p"
    W="$TMP/w.p"
}

# A leaf holds V in bit 0 and its output's PPN from bit 10, 2 MiB aligned.
rule_rv64_node_map() {
    awk -v spans="$NODE_SPANS" "$AWKLIB"'
        BEGIN { n = split(spans, s, " ") }
        {
            lo = hex(substr($2, 9, 8))
            if (lo % 2 != 1) next
            out = int((hex(substr($2, 1, 8)) % 2 ^ 22 * 2 ^ 32 + lo) / 2 ^ 10) * 2 ^ 12
            held = 0
            top = substr($2, 1, 2) int(hex(substr($2, 3, 1)) / 4) * 4
            for (i = 1; i <= n; i += 3)
                if (out >= s[i] && out < s[i] + s[i + 1]) {
                    held = 1
                    got[i]++
                    if (top != s[i + 2]) printf "the leaf of 0x%x holds %s at bit 54 and above, not %s\n", out, top, s[i + 2]
                }
            if (!held) printf "a leaf maps 0x%x, which is not this node'"'"'s\n", out
        }
        END {
            for (i = 1; i <= n; i += 3)
                if (got[i] * 2 ^ 21 != s[i + 1]) printf "%d leaves map the 0x%x bytes at 0x%x\n", got[i], s[i + 1], s[i]
        }' "$W"
}
# The first empty entry past a mapped one made a leaf of the 2 MiB after it.
ctl_rv64_node_map() {
    awk "$AWKLIB"'
        !done && seen && $2 ~ /^0+$/ {
            $2 = sprintf("%s%08x", substr(last, 1, 8), hex(substr(last, 9, 8)) + 2 ^ 19)
            done = 1
        }
        hex(substr($2, 9, 8)) % 2 == 1 { seen = 1; last = $2 }
        { print }' "$W" > "$TMP/w.p"
    W="$TMP/w.p"
}

rule_rx_user_psw() {
    awk "$AWKLIB"'
        /^Disassembly of section / {
            s = $4
            sub(/:$/, "", s)
            u = (s ~ /^\.kickos_image[0-9]+_text$/)
            n += u
            b = ""
            next
        }
        /^[0-9a-f]+ <.*>:$/ { x = $2; gsub(/[<>:]/, "", x); if (x !~ /^\.L/) b = x; next }
        !u || !/^[ \t]*[0-9a-f]+:/ { next }
        { t = insn($0); k++ }
        t ~ /^(clrpsw|setpsw) i$/ || t ~ /^mvtc [^,]+, ?psw$/ { print s ": " b ": " t }
        END {
            if (!n) print "no .kickos_image<n>_text section"
            else if (!k) print "no instruction in " n " .kickos_image<n>_text section(s)"
        }' "$D"
}
ctl_rx_user_psw() {
    awk '{ print }
        !p && /^Disassembly of section \.kickos_image[0-9]+_text:/ { print "    0:\tclrpsw\ti"; p = 1 }' \
        "$D" > "$TMP/d.p"
    D="$TMP/d.p"
}

rule_armv7m_kernel_fp() {
    awk "$AWKLIB"'
        /^Disassembly of section / {
            s = $4
            sub(/:$/, "", s)
            k = (s !~ /^\.kickos_image[0-9]+_/)
            b = ""
            next
        }
        /^[0-9a-f]+ <.*>:$/ { x = $2; gsub(/[<>:]/, "", x); if (x !~ /^\.L/) b = x; next }
        !k || !/^[ \t]*[0-9a-f]+:/ { next }
        { t = insn($0); n++ }
        # A data run inside code (a $d span) dumps as `addr:<TAB>sixteen characters`; an
        # instruction is `addr:<TAB>mnemonic<TAB>operands`.
        $0 ~ /:\tv[a-z0-9.]+\t/ && b != "PendSV_Handler" && b != "SVC_Handler" \
            && b != "kickos_armv7m_svc_pend_read" && b != "arch_fault_redirect_to_exit" {
            print s ": " b ": " t
        }
        END { if (!n) print "no instruction outside the .kickos_image<n> sections" }' "$D"
}
ctl_armv7m_kernel_fp() {
    awk '{ print }
        !p && /^Disassembly of section \.text:/ { print "00000000 <kickos_planted>:"
            print "    0:\tvmov\ts0, r0"; p = 1 }' "$D" > "$TMP/d.p"
    D="$TMP/d.p"
}

# Every x87 mnemonic begins with f, and an instruction naming no vector register is listed.
rule_x86_64_kernel_vec() {
    awk "$AWKLIB"'
        /^Disassembly of section / { k = ($4 !~ /^\.kimg/); next }
        /^[0-9a-f]+ <.*>:$/ { b = $2; gsub(/[<>:]/, "", b); next }
        !k || !/^[ \t]*[0-9a-f]+:/ { next }
        { t = insn($0); n++ }
        t !~ /%[xyz]?mm[0-9]|%st|^f/ \
            && t !~ /(^| )(emms|ldmxcsr|stmxcsr|xsave[a-z]*(64)?|xrstors?(64)?|xsetbv|xgetbv|vzero(upper|all))( |$)/ { next }
        b ~ /^kickos_x86_64_(switch_now|isr)$/ && t ~ /^(xsave|xrstor)64 / { next }
        b == "kickos_x86_64_start" && t ~ /^xrstor64 / { next }
        b == "kickos_x86_64_fp_enable" && t ~ /^x[sg]etbv$/ { next }
        { print b ": " t }
        END { if (!n) print "no instruction outside the .kimg<n>t sections" }' "$D"
}
ctl_x86_64_kernel_vec() {
    awk '{ print }
        !p && /^Disassembly of section \.text:/ { print "0000000000000000 <kickos_planted>:"
            print "   0:\tmovaps\t%xmm0,(%rax)"; p = 1 }' "$D" > "$TMP/d.p"
    D="$TMP/d.p"
}

judge() { # <rule>
    "rule_$RULE" > "$TMP/found"
    if [ -s "$TMP/found" ]; then
        sed 's/^/    /' "$TMP/found" >&2
        fail "$ELF breaks rule $RULE (see the header of $0)"
    fi
    ( "ctl_$RULE"; "rule_$RULE" ) > "$TMP/planted"
    [ -s "$TMP/planted" ] || fail "rule $RULE reads its planted defect as clean, so its verdict
  on $ELF is no evidence"
    echo "PASS: $ELF holds rule $RULE, and its planted copy is refused:"
    sed 's/^/    /' "$TMP/planted"
}

case "$RULE" in
    rv64_wx)
        LEAF_MEM="${1:-000}"
        LEAF_DEV="${2:-000}"
        image_sections "$RE" "$ELF"
        image_words "$OD" "$ELF" 8 -j .mmu_boot > "$W" ;;
    rv32_trap)
        X="${1:?rv32_trap takes the arch archive}"
        _lim="${2:?rv32_trap takes the chip's chip_limits.h}"
        SLOTS="$(sed -n 's/^#define[[:space:]]\{1,\}KICKOS_MAX_IRQ[[:space:]]\{1,\}\([0-9]\{1,\}\).*$/\1/p' "$_lim")"
        [ -n "$SLOTS" ] || fail "no KICKOS_MAX_IRQ in $_lim"
        tool_out "$TMP/rel" "file format" "$OD" -r "$X"
        X="$TMP/rel" ;;
    ctor)
        X="$ELF.map"
        [ -r "$X" ] || fail "no link map at $X"
        image_map_set "$X" "$TMP/maps"
        XI="$(sed 1d "$TMP/maps" | tr '\n' ' ')"
        XI="${XI% }" ;;
    rv64_node_map)
        [ "$#" -eq 6 ] || fail "rv64_node_map takes the base, the size and the memory type of the slice and of the window"
        NODE_SPANS="$(($1)) $(($2)) $3 $(($4)) $(($5)) $6"
        _a="$(addr_of kickos_rv64_kernel_l1)"
        [ -n "$_a" ] || fail "no kickos_rv64_kernel_l1 in $ELF"
        # Past what a shell's signed arithmetic holds: the low word alone is added to.
        _hi="${_a%????????}"
        image_words "$OD" "$ELF" 8 -j .mmu_boot --start-address="0x$_a" \
            --stop-address="$(printf '0x%s%08x' "$_hi" $((0x${_a#"$_hi"} + 4096)))" > "$W" ;;
    arm64_window)
        WIN_BASE="${1:?arm64_window takes the window's base}"
        WIN_SIZE="${2:?arm64_window takes the window's size}"
        WIN_ATTR="${3:?arm64_window takes the MAIR_EL1 slot the window selects}"
        : > "$W"
        for _t in kickos_arm64_ram_table kickos_arm64_kernel_ram_table; do
            _a="$(addr_of "$_t")"
            [ -n "$_a" ] || fail "no $_t in $ELF"
            image_words "$OD" "$ELF" 8 --start-address="0x$_a" \
                --stop-address="$(printf '0x%x' $((0x$_a + 4096)))" >> "$W"
        done
        T1="$((0x$(addr_of kickos_arm64_ram_table)))"
        T2="$((0x$(addr_of kickos_arm64_kernel_ram_table)))" ;;
    rv64_gp)
        X="$ELF.map"
        [ -r "$X" ] || fail "no link map at $X" ;;
    c6_lp_stub)
        LP_LO="$(addr_of kickos_c6_amp_lp_stub_start)"
        LP_HI="$(addr_of kickos_c6_amp_lp_stub_end)"
        [ -n "$LP_LO" ] && [ -n "$LP_HI" ] || fail "no LP stub bounds in $ELF"
        image_words "$OD" "$ELF" 4 --start-address="0x$LP_LO" --stop-address="0x$LP_HI" > "$W" ;;
    no_alloc)
        image_elf_set "$ELF" "$ELF.map" "$TMP/elfs"
        sed 1d "$TMP/elfs" > "$TMP/progs"
        while IFS= read -r _p; do
            tool_out "$TMP/nm.prog" "[0-9a-fA-F]" "$NM" -S --defined-only "$_p"
            cat "$TMP/nm.prog" >> "$N"
        done < "$TMP/progs" ;;
    weak)
        X="${1:?weak takes the allowlist}"
        shift
        image_elf_set "$ELF" "$ELF.map" "$TMP/elfs"
        image_raw_set "$ELF.map" "$TMP/raws"
        : > "$TMP/nm.all"
        for _f in "$@" $(cat "$TMP/elfs"); do
            tool_out "$TMP/nm.one" "[0-9a-fA-F] [A-Z] " "$NM" "$_f"
            cat "$TMP/nm.one" >> "$TMP/nm.all"
        done
        # An image's own object, linked against the C library's weak references.
        for _f in $(cat "$TMP/raws"); do
            tool_out "$TMP/nm.one" "[0-9a-fA-F] [A-Z] " "$NM" --defined-only "$_f"
            cat "$TMP/nm.one" >> "$TMP/nm.all"
        done
        N="$TMP/nm.all" ;;
    barrier)
        [ "$#" -gt 0 ] || fail "barrier takes <symbol>=<barrier>[=<instruction>]..."
        BARRIERS="$(printf '%s\n' "$@")" ;;
    before_copy) image_sections "$RE" "$ELF" ;;
    arm64_entry | cpu_id | rx_user_psw | rv_entry | armv7m_kernel_fp | x86_64_kernel_vec) ;;
    *) fail "unknown rule '$RULE'. $_usage" ;;
esac
judge
