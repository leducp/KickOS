#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# tools/bench/bench-fleet.sh's verdict over planted passes: a stub bench.sh answers the image
# listings and the captures, and a stub bus says which boards are present. Then
# tools/bench/bench-present.sh's report over a planted sysfs bus and by-id directory.
#
#   check_bench_fleet.sh <cmake>

set -u
. "$(dirname "$0")/../lib/gate.sh"

require_repo_root
scratch_dir
rc=0
CMAKE="${1:?usage: check_bench_fleet.sh <cmake>}"
PATH="$(dirname "$CMAKE"):$PATH"
export PATH

mkdir -p "$TMP/tools/bench" "$TMP/fixture" "$TMP/tree" "$TMP/session"
for f in bench-fleet.sh rig.sh board-rows.sh; do
    cp "tools/bench/$f" "$TMP/tools/bench/$f"
done
cat > "$TMP/tools/bench/bench-host.sh" <<'EOF'
BENCH_WHERE="the planted bus"
bench_host_select() { :; }
bench_bus_read() { USB_BUS="$(cat "$FLEET_FIXTURE/bus")"; [ -n "$USB_BUS" ] || return 2; }
usb_present() { printf '%s\n' "$USB_BUS" | grep -q "^$1 "; }
usb_serial_of() { printf '%s\n' "$USB_BUS" | awk -v k="$1:$2" '$1 == k { print $2; f = 1 } END { exit !f }'; }
EOF
cat > "$TMP/tools/bench/bench.sh" <<'EOF'
#!/bin/sh
if [ "${LIST_IMAGES:-0}" = 1 ]; then
    f="$FLEET_FIXTURE/$1${VARIANT:+-$VARIANT}.images"
    if [ -f "$f" ]; then
        cat "$f"
    fi
    exit 0
fi
if [ "${BUILD_ONLY:-0}" = 1 ]; then
    echo "build $1 $APP" >> "$FLEET_FIXTURE/events"
    if [ -f "$FLEET_FIXTURE/$APP.nobuild" ]; then
        echo "error: the planted build failure"
        exit 1
    fi
    exit 0
fi
echo "$TREE" >> "$FLEET_FIXTURE/trees"
echo "$1 ${VARIANT:--} $APP ${AMP_PARTITION:-0} $TAG" >> "$FLEET_FIXTURE/flashed"
echo "$1 ${2:--}" >> "$FLEET_FIXTURE/serials"
echo "start $1" >> "$FLEET_FIXTURE/events"
if [ -f "$FLEET_FIXTURE/$1.peer" ]; then
    n=0
    until grep -qx "start $(cat "$FLEET_FIXTURE/$1.peer")" "$FLEET_FIXTURE/events"; do
        n=$((n + 1))
        if [ "$n" -ge 100 ]; then
            echo "alone $1" >> "$FLEET_FIXTURE/events"
            break
        fi
        sleep 0.1
    done
fi
if [ -f "$FLEET_FIXTURE/hold" ]; then
    sleep "$(cat "$FLEET_FIXTURE/hold")"
fi
echo "end $1" >> "$FLEET_FIXTURE/events"
if [ -f "$FLEET_FIXTURE/$APP.fail" ]; then
    cat "$FLEET_FIXTURE/$APP.fail"
    exit 1
fi
if [ -f "$FLEET_FIXTURE/$APP.capture" ]; then
    . "$(dirname "$0")/rig.sh"
    rig_load "$TREE"
    judge=$(awk -F '|' -v a="$APP" '$1 == a { print $3; exit }' "$FLEET_FIXTURE/$1.images")
    rig_judge "$1" "$FLEET_FIXTURE/$APP.capture" "$FLEET_FIXTURE/build" "$judge" ""
    exit $?
fi
if [ -f "$FLEET_FIXTURE/$APP${VARIANT:+-$VARIANT}.out" ]; then
    cat "$FLEET_FIXTURE/$APP${VARIANT:+-$VARIANT}.out"
elif [ -f "$FLEET_FIXTURE/$APP.out" ]; then
    cat "$FLEET_FIXTURE/$APP.out"
fi
exit 0
EOF
chmod +x "$TMP/tools/bench/bench-fleet.sh" "$TMP/tools/bench/bench.sh"
cat > "$TMP/tree/CMakePresets.json" <<'EOF'
{
  "version": 3,
  "configurePresets": [
    { "name": "rx72m-flat", "generator": "Ninja", "binaryDir": "b1" },
    { "name": "esp32c6-wroom-amp2-n0", "generator": "Ninja", "binaryDir": "b2" },
    { "name": "esp32c6-wroom-amp2-n1", "generator": "Ninja", "binaryDir": "b3" },
    { "name": "esp32-wroom-smp", "generator": "Ninja", "binaryDir": "b5" }
  ]
}
EOF
printf 'RIG_SESSION=%s\n' "$TMP/session" > "$TMP/rig.conf"

F="$TMP/fixture"
{
    printf 'hello|kernel|tests/integration/check_qemu_hello.sh||-\n'
    printf 'chaincheck_float|kernel|tests/integration/check_chaincheck.sh||-\n'
} > "$F/rx72m.images"
cp "$F/rx72m.images" "$F/rx72m-flat.images"
printf 'hello|kernel|tests/integration/check_qemu_hello.sh||-\n' > "$F/esp32c6-wroom.images"
printf 'ampping_n0|kernel|tests/integration/check_c6_amp_capture.sh||-\n' \
    > "$F/esp32c6-wroom-amp2-n0.images"
printf 'NOT EVALUATED: the planted clause\n' > "$F/ampping_n0.out"

# <bus lines> <board>...: the fleet's exit status, its output in $TMP/fleet.out.
fleet() {
    printf '%s\n' "$1" > "$F/bus"
    shift
    rm -f "$F/flashed" "$F/events" "$F/serials" "$F/trees"
    FLEET_FIXTURE="$F" KICKOS_RIG="$TMP/rig.conf" TREE="$TMP/tree" TAG=planted \
        bash "$TMP/tools/bench/bench-fleet.sh" "$@" > "$TMP/fleet.out" 2>&1
}

RX_BUS='045b:82a0 E2L: X
0403:6001 FT1'
C6_BUS='1a86:55d3 C6'

fleet "$RX_BUS" rx72m
got=$?
[ "$got" -eq 0 ] || bad "a pass capturing every rx72m image exits $got, not 0"
grep -qxF 'rx72m flat chaincheck_float 0 plantedflat' "$F/flashed" \
    || bad "the rx72m pass did not capture chaincheck_float from its flat build"
if grep -q '^rx72m flat hello ' "$F/flashed"; then
    bad "the rx72m pass captured hello from its flat build, which only the enforcing build owes"
fi
grep -qE '^  rx72m +chaincheck_float \(flat\) +captured$' "$TMP/fleet.out" \
    || bad "the rx72m coverage table does not show chaincheck_float (flat) captured"

# IMAGES names a subset: it applies to the base build and to every variant, and the rest is left.
IMAGES="chaincheck_float" fleet "$RX_BUS" rx72m
got=$?
[ "$got" -eq 0 ] || bad "a subset pass capturing chaincheck_float exits $got, not 0"
[ "$(cut -d' ' -f1-3 "$F/flashed" | paste -sd ',' -)" = 'rx72m - chaincheck_float,rx72m flat chaincheck_float' ] \
    || bad "the chaincheck_float subset did not flash that image in the base build and the flat build only: $(paste -sd ',' "$F/flashed")"
grep -q ' hello' "$TMP/fleet.out" && bad "the subset pass names an image it was not asked for"
IMAGES="hello" fleet "$RX_BUS" rx72m
[ "$(cut -d' ' -f1-3 "$F/flashed" | paste -sd ',' -)" = 'rx72m - hello' ] \
    || bad "the hello subset flashed more than hello: $(paste -sd ',' "$F/flashed")"
IMAGES="hello nosuch" fleet "$RX_BUS" rx72m
got=$?
[ "$got" -eq 2 ] || bad "a subset naming an image the board does not ship exits $got, not 2"
grep -qF 'IMAGES names nosuch, which rx72m does not ship' "$TMP/fleet.out" \
    || bad "the unknown image is not refused by name"
[ ! -e "$F/flashed" ] && [ ! -e "$F/events" ] || bad "a refused subset built or flashed something"

# TREE unset is the checkout the script lives in.
cp "$TMP/tree/CMakePresets.json" "$TMP/CMakePresets.json"
printf '%s\n' "$RX_BUS" > "$F/bus"
rm -f "$F/trees"
env -u TREE FLEET_FIXTURE="$F" KICKOS_RIG="$TMP/rig.conf" TAG=planted \
    bash "$TMP/tools/bench/bench-fleet.sh" rx72m > "$TMP/fleet.out" 2>&1
[ "$(sort -u "$F/trees" 2>/dev/null)" = "$TMP" ] \
    || bad "an unset TREE is not the checkout the script lives in: $(sort -u "$F/trees" 2>/dev/null)"
grep -qxE "=== tree $TMP at .+" "$TMP/fleet.out" || bad "the pass does not name its tree and commit"

# bench.sh itself builds the checkout it lives in when TREE is unset.
mkdir -p "$TMP/real/tools/bench"
cp tools/bench/bench.sh tools/bench/rig.sh tools/bench/bench-host.sh tools/bench/board-rows.sh \
    tools/bench/amp_peers.sh tools/bench/banner.sh "$TMP/real/tools/bench/"
: > "$TMP/session/env.sh"
env -u TREE BENCH_HOST= KICKOS_RIG="$TMP/rig.conf" bash "$TMP/real/tools/bench/bench.sh" rx72m \
    > "$TMP/real.out" 2>&1
grep -qxF "REFUSING: $TMP/real is not a KickOS tree" "$TMP/real.out" \
    || bad "bench.sh with TREE unset does not take the checkout it lives in: $(cat "$TMP/real.out")"

printf 'NOT EVALUATED: the flat clause\n' > "$F/chaincheck_float-flat.out"
fleet "$RX_BUS" rx72m
got=$?
[ "$got" -eq 3 ] || bad "a pass owing a clause of the flat chaincheck_float exits $got, not 3"
grep -qE '^  rx72m +chaincheck_float +captured$' "$TMP/fleet.out" \
    || bad "the enforcing chaincheck_float row shows a clause only its flat run owes"
grep -qE '^  rx72m +chaincheck_float \(flat\) +captured, partly owed: the flat clause$' "$TMP/fleet.out" \
    || bad "the flat chaincheck_float row does not owe its own clause"
rm -f "$F/chaincheck_float-flat.out"

fleet "$C6_BUS" rx72m
got=$?
[ "$got" -eq 1 ] || bad "a pass whose only board is absent exits $got, not 1"
grep -q '^rx72m  *ABSENT' "$TMP/fleet.out" || bad "the absent rx72m is not reported ABSENT"
grep -q '^INCOMPLETE: 1 board(s) were absent' "$TMP/fleet.out" \
    || bad "the pass with an absent board is not reported INCOMPLETE"

fleet "$C6_BUS" esp32c6-wroom
got=$?
[ "$got" -eq 3 ] || bad "a pass owing an AMP partition's clause exits $got, not 3"
grep -qE '^  esp32c6-wroom +amp_partition +captured, partly owed: the planted clause$' \
    "$TMP/fleet.out" || bad "the AMP partition's NOT EVALUATED clause is not owed in the table"
grep -qxF 'esp32c6-wroom amp2-n0 ampping_n0 1 plantedamp2n0' "$F/flashed" \
    || bad "the esp32c6-wroom partition was not flashed under its own tag"
if grep -q '^esp32c6-wroom amp2-n1 ' "$F/flashed"; then
    bad "a partition's node 1 preset was flashed as an image of its own"
fi

# A failure is summed up by the judge's first FAIL: line, though it quotes a byte no UTF-8 decoder
# takes, as a row a reset cut does.
{
    printf '[hello] FAIL an app line ahead of the verdict\n'
    printf 'FAIL: same-image: boot 2 is another image: [   build   2026-11-27\376ESP-ROM]\n'
} > "$F/hello.fail"
(LC_ALL=C.UTF-8 && export LC_ALL && fleet "$C6_BUS" esp32c6-wroom)
got=$?
rm -f "$F/hello.fail"
[ "$got" -eq 1 ] || bad "a pass whose judge refused hello exits $got, not 1"
grep -qa '^esp32c6-wroom/hello  *FAILED rc=1: FAIL: same-image: boot 2 is another image' \
    "$TMP/fleet.out" || bad "a refused hello is not summed up by its judge's FAIL: line: \
$(grep -a 'FAILED' "$TMP/fleet.out")"

# A node 0 build shipping a selftest assembles its selftest partition, captured as a selftest.
cp "$F/esp32c6-wroom-amp2-n0.images" "$F/amp.images"
printf 'selftest|kernel|tests/integration/check_tap_stream.sh||-\n' >> "$F/esp32c6-wroom-amp2-n0.images"
printf 'plan: 1..2\nruns: 1\nok: 2\nnot ok: 0\nskip: 0\npart: 0\n' > "$F/selftest-amp2-n0.out"
fleet "$C6_BUS" esp32c6-wroom
grep -qxF 'esp32c6-wroom amp2-n0 selftest 1 plantedamp2n0' "$F/flashed" \
    || bad "the esp32c6-wroom selftest partition was not flashed under its partition's tag"
grep -qE '^  esp32c6-wroom +amp_partition_selftest +captured$' "$TMP/fleet.out" \
    || bad "the selftest partition is not captured in the table: $(grep amp_partition "$TMP/fleet.out")"
mv "$F/amp.images" "$F/esp32c6-wroom-amp2-n0.images"
rm -f "$F/selftest-amp2-n0.out"

# A partition whose node 0 build cannot say what it ships is a refused configure, not an image
# with no judge.
mv "$F/esp32c6-wroom-amp2-n0.images" "$F/amp.images"
fleet "$C6_BUS" esp32c6-wroom
got=$?
[ "$got" -eq 1 ] || bad "a pass whose partition build cannot list its images exits $got, not 1"
grep -q '^esp32c6-wroom/amp2-n0  *REFUSED (the tree was not able to say which images' "$TMP/fleet.out" \
    || bad "a partition build that cannot list its images is not reported as a refused configure"
if grep -qE '^  esp32c6-wroom +amp_partition +NO JUDGE$' "$TMP/fleet.out"; then
    bad "a partition build that cannot list its images is reported as an image with no judge"
fi
mv "$F/amp.images" "$F/esp32c6-wroom-amp2-n0.images"

# Only a partition's later nodes are passed over: another partition's node 0 and a node whose
# partition the tree does not declare are each captured.
cp "$TMP/tree/CMakePresets.json" "$TMP/presets.keep"
sed -i 's|^    { "name": "esp32c6-wroom-amp2-n1", "generator": "Ninja", "binaryDir": "b3" },$|&\
    { "name": "esp32c6-wroom-amp3-n0", "generator": "Ninja", "binaryDir": "b7" },\
    { "name": "esp32c6-wroom-amp3-n1", "generator": "Ninja", "binaryDir": "b8" },\
    { "name": "esp32c6-wroom-solo-n1", "generator": "Ninja", "binaryDir": "b9" },|' \
    "$TMP/tree/CMakePresets.json"
grep -q 'esp32c6-wroom-solo-n1' "$TMP/tree/CMakePresets.json" || fail "the planted presets were not added"
cp "$F/esp32c6-wroom-amp2-n0.images" "$F/esp32c6-wroom-amp3-n0.images"
printf 'hello|kernel|tests/integration/check_qemu_hello.sh||-\n' > "$F/esp32c6-wroom-solo-n1.images"
fleet "$C6_BUS" esp32c6-wroom
for row in 'esp32c6-wroom amp3-n0 ampping_n0 1 plantedamp3n0' 'esp32c6-wroom solo-n1 hello 0 plantedsolon1'; do
    grep -qxF "$row" "$F/flashed" || bad "the esp32c6-wroom pass did not flash [$row]"
done
if grep -qE '^esp32c6-wroom amp[23]-n1 ' "$F/flashed"; then
    bad "a partition's node 1 preset was flashed as an image of its own"
fi
cp "$TMP/presets.keep" "$TMP/tree/CMakePresets.json"

# A tree whose presets cannot be listed fails the pass instead of declaring no variant.
printf '{\n' > "$TMP/tree/CMakePresets.json"
fleet "$RX_BUS" rx72m
got=$?
[ "$got" -eq 1 ] || bad "a pass over a tree whose presets cannot be listed exits $got, not 1"
grep -q '^rx72m  *REFUSED (the tree was not able to list its presets' "$TMP/fleet.out" \
    || bad "a tree whose presets cannot be listed is not reported"
cp "$TMP/presets.keep" "$TMP/tree/CMakePresets.json"

# Every variant the tree declares for a board, each under its own tag.
{
    printf 'hello|kernel|tests/integration/check_qemu_hello.sh||-\n'
    printf 'cxxtest|kernel|tests/integration/check_qemu_cxxtest.sh||-\n'
} > "$F/esp32-wroom.images"
{
    cat "$F/esp32-wroom.images"
    printf 'slaypeer|kernel|tests/integration/check_slaypeer.sh||-\n'
} > "$F/esp32-wroom-smp.images"
ESP_BUS='1a86:7523 CH340'
fleet "$ESP_BUS" esp32-wroom
got=$?
[ "$got" -eq 0 ] || bad "a pass capturing every esp32-wroom variant exits $got, not 0"
for row in 'esp32-wroom - hello 0 planted' 'esp32-wroom - cxxtest 0 planted' \
           'esp32-wroom smp hello 0 plantedsmp' 'esp32-wroom smp cxxtest 0 plantedsmp' \
           'esp32-wroom smp slaypeer 0 plantedsmp'; do
    grep -qxF "$row" "$F/flashed" || bad "the esp32-wroom pass did not flash [$row]"
done
grep -qE '^  esp32-wroom +cxxtest \(smp\) +captured$' "$TMP/fleet.out" \
    || bad "the esp32-wroom coverage table does not show cxxtest (smp) captured"
printf 'slaypeer|kernel|-||-\n' >> "$F/esp32-wroom-smp.images"
fleet "$ESP_BUS" esp32-wroom
got=$?
[ "$got" -eq 1 ] || bad "a pass where an smp image names no judge exits $got, not 1"
grep -qE '^  esp32-wroom +slaypeer \(smp\) +NO JUDGE$' "$TMP/fleet.out" \
    || bad "an smp image that names no judge is not reported NO JUDGE"

# A capture whose judge rests on a bench fitting: the rig declares it or the clause is owed, and
# no rig line at all declares nothing.
# <rig line or empty>: rig_wired f411disco under a rig carrying it.
wired_f411() {
    { cat "$TMP/rig.conf"; printf '%s\n' "$1"; } > "$TMP/rig-wired.conf"
    (
        KICKOS_RIG="$TMP/rig-wired.conf"
        . "$TMP/tools/bench/rig.sh"
        rig_find "$TMP/tree" && rig_wired f411disco
    )
}
[ -z "$(wired_f411 '')" ] || bad "a rig with no RIG_WIRED_F411DISCO declares a fitting"
[ "$(wired_f411 "$(printf 'RIG_WIRED_F411DISCO="  spi1-loopback\tlan9252 "')")" = "spi1-loopback lan9252" ] \
    || bad "rig_wired does not read RIG_WIRED_F411DISCO as its space-separated names"
[ -z "$(wired_f411 'RIG_WIRED_BLACKPILL=spi1-loopback')" ] \
    || bad "rig_wired declares another board's fitting on f411disco"
# <rig line>: rig_wired frdmk64f under a rig carrying it, with its refusal on stdout.
wired_k64() {
    { cat "$TMP/rig.conf"; printf '%s\n' "$1"; } > "$TMP/rig-wired.conf"
    (
        KICKOS_RIG="$TMP/rig-wired.conf"
        . "$TMP/tools/bench/rig.sh"
        rig_find "$TMP/tree" && rig_wired frdmk64f 2>&1
    )
}
[ "$(wired_k64 'RIG_WIRED_FRDMK64F=lan9252')" = lan9252 ] \
    || bad "rig_wired does not read a single frdmk64f fitting"
if _k64="$(wired_k64 'RIG_WIRED_FRDMK64F="dspi0-loopback lan9252"')"; then
    bad "rig_wired accepts lan9252 and dspi0-loopback declared together on frdmk64f"
fi
case "$_k64" in
    REFUSING:*) ;;
    *) bad "rig_wired does not name its refusal of two exclusive fittings: $_k64" ;;
esac

F411_BUS='0483:3748 STLINK'
printf 'f411spi|kernel|tests/integration/check_f411spi.sh||-\n' > "$F/f411disco.images"
mkdir -p "$F/build"
: > "$F/build/CMakeCache.txt"
cp tests/integration/app_captures/f411spi-unwired.capture "$F/f411spi.capture"
fleet "$F411_BUS" f411disco
got=$?
[ "$got" -eq 3 ] || bad "a pass on an unjumpered f411disco with no fitting declared exits $got, not 3"
grep -qE '^  f411disco +f411spi +captured, partly owed: loopback \(bench wiring absent\)$' \
    "$TMP/fleet.out" || bad "f411spi's loopback is not owed where the rig declares no jumper"
printf 'RIG_WIRED_F411DISCO=spi1-loopback\n' >> "$TMP/rig.conf"
fleet "$F411_BUS" f411disco
got=$?
[ "$got" -eq 1 ] || bad "a pass whose declared jumper echoes nothing exits $got, not 1"
grep -q '^f411disco/f411spi  *FAILED' "$TMP/fleet.out" \
    || bad "f411spi's mismatch is not a failure where the rig declares the jumper"
cp tests/integration/app_captures/f411spi.capture "$F/f411spi.capture"
fleet "$F411_BUS" f411disco
got=$?
[ "$got" -eq 0 ] || bad "a pass whose declared jumper echoes every word exits $got, not 0"
grep -qE '^  f411disco +f411spi +captured$' "$TMP/fleet.out" \
    || bad "f411spi is not captured whole where the rig declares the jumper and the words echo"
printf 'RIG_SESSION=%s\n' "$TMP/session" > "$TMP/rig.conf"
fleet "$F411_BUS" f411disco
got=$?
[ "$got" -eq 3 ] || bad "an echoing f411spi under a rig declaring no jumper exits $got, not 3"

# Two boards sharing nothing are captured at once, each capture of one waiting for the other's
# first; every image is built before the first flash, and one board's captures keep their order.
printf 'hello|kernel|tests/integration/check_qemu_hello.sh||-\n' > "$F/f411disco.images"
printf 'RIG_CONSOLE_RX72M=/dev/planted-a\nRIG_CONSOLE_F411DISCO=/dev/planted-b\n' >> "$TMP/rig.conf"
printf 'f411disco\n' > "$F/rx72m.peer"
printf 'rx72m\n' > "$F/f411disco.peer"
fleet "$RX_BUS
$F411_BUS" rx72m f411disco
got=$?
[ "$got" -eq 0 ] || bad "a pass capturing every image of two boards sharing nothing exits $got, not 0"
if grep -q '^alone ' "$F/events"; then
    bad "two boards sharing no probe and no console were captured one after the other"
fi
awk '$1 == "start" { s = 1 } $1 == "build" && s { bad = 1 } END { exit bad }' "$F/events" \
    || bad "an image was built after the first flash"
[ "$(grep '^rx72m ' "$F/flashed" | cut -d' ' -f2,3 | paste -sd ',' -)" = '- hello,- chaincheck_float,flat chaincheck_float' ] \
    || bad "the rx72m captures did not run in their queued order"
for row in 'rx72m +hello' 'f411disco +hello'; do
    grep -qE "^  $row +captured\$" "$TMP/fleet.out" || bad "the merged coverage table does not show [$row] captured"
done
rm -f "$F/rx72m.peer" "$F/f411disco.peer"

# The same two boards on one console cable are captured one after the other.
printf 'RIG_CONSOLE_F411DISCO=/dev/planted-a\n' >> "$TMP/rig.conf"
printf '0.3\n' > "$F/hold"
fleet "$RX_BUS
$F411_BUS" rx72m f411disco
got=$?
[ "$got" -eq 0 ] || bad "a pass over two boards sharing a console exits $got, not 0"
[ "$(grep -c '^start ' "$F/events")" -eq 4 ] || bad "the pass over two boards sharing a console did not capture four images"
awk '$1 == "start" { if (open) bad = 1; open = 1 } $1 == "end" { open = 0 } END { exit bad }' "$F/events" \
    || bad "two boards sharing a console cable were captured at the same time"
rm -f "$F/hold"

# blackpill's capture is told the J-Link Pro's serial, read off the bus.
printf 'hello|kernel|tests/integration/check_qemu_hello.sh||-\n' > "$F/blackpill.images"
printf 'hello|kernel|tests/integration/check_qemu_hello.sh||-\n' > "$F/picopi.images"
cp "$F/picopi.images" "$F/pizero2350.images"
JLINK_BUS='1366:1020 000177003338'
RP_BUS='2e8a:0003 E0C9'
fleet "$JLINK_BUS" blackpill
got=$?
[ "$got" -eq 0 ] || bad "a pass capturing blackpill on its J-Link Pro exits $got, not 0"
grep -qxF 'blackpill 000177003338' "$F/serials" 2>/dev/null \
    || bad "blackpill's capture is not told the J-Link Pro's serial read off the bus"

# A row a board may present and need not decides nothing: picopi in BOOTSEL is present with no
# USB console on the bus, and its J-Link Pro alone does not make it present.
fleet "$RP_BUS" picopi
got=$?
[ "$got" -eq 0 ] || bad "a pass over picopi in BOOTSEL exits $got, not 0: $(grep -m1 ABSENT "$TMP/fleet.out")"
grep -qx 'picopi E0C9' "$F/serials" \
    || bad "picopi's BOOTSEL serial is not handed to its capture: $(cat "$F/serials")"
fleet "$RP_BUS
2e8a:000f 5F04" picopi pizero2350
got=$?
[ "$got" -eq 0 ] || bad "a pass over picopi and pizero2350 in BOOTSEL together exits $got, not 0"
grep -qx 'picopi E0C9' "$F/serials" && grep -qx 'pizero2350 5F04' "$F/serials" \
    || bad "picopi and pizero2350 in BOOTSEL together are not each given their own serial: $(cat "$F/serials")"
fleet "$JLINK_BUS" picopi
got=$?
[ "$got" -eq 1 ] || bad "a pass over picopi with only its J-Link Pro on the bus exits $got, not 1"
grep -q '^picopi  *ABSENT (2e8a:0003 ' "$TMP/fleet.out" \
    || bad "picopi out of BOOTSEL is not reported ABSENT by its BOOTSEL row"

# Two boards on one J-Link Pro and two cables are captured one after the other.
printf 'RIG_CONSOLE_PICOPI=/dev/planted-c\nRIG_CONSOLE_BLACKPILL=/dev/planted-d\n' >> "$TMP/rig.conf"
printf '0.3\n' > "$F/hold"
fleet "$RP_BUS
$JLINK_BUS" picopi blackpill
got=$?
[ "$got" -eq 0 ] || bad "a pass over picopi and blackpill exits $got, not 0"
[ "$(grep -c '^start ' "$F/events")" -eq 2 ] || bad "the pass over picopi and blackpill did not capture two images"
awk '$1 == "start" { if (open) bad = 1; open = 1 } $1 == "end" { open = 0 } END { exit bad }' "$F/events" \
    || bad "picopi and blackpill, sharing the J-Link Pro, were captured at the same time"
rm -f "$F/hold"

# tools/bench/bench-present.sh over a planted sysfs bus and by-id directory: its own enumeration
# and glob scripts run, their paths rewritten into the fixture.
P="$TMP/present"
mkdir -p "$P/tools/bench"
for f in bench-present.sh rig.sh board-rows.sh; do
    cp "tools/bench/$f" "$P/tools/bench/$f"
done
cp tools/bench/bench-host.sh "$P/tools/bench/bench-host-real.sh"
cat > "$P/tools/bench/bench-host.sh" <<EOF
. "$P/tools/bench/bench-host-real.sh"
bench_run() {
    if [ "\$BENCH_REMOTE" = 1 ]; then
        echo "ssh: the planted bench host answers nothing" >&2
        return 255
    fi
    sed "s|/sys/bus/usb/devices|$P/sys|g; s|/dev/serial/by-id|$P/by-id|g" | bash -s \\
        | sed "s|$P/by-id|/dev/serial/by-id|g"
}
EOF
cat > "$P/tools/flash.sh" <<'EOF'
#!/bin/sh
echo 'BOARD CHIP ARCH BACKEND'
for b in blackpill f411disco picopi pizero2350 rx72m teensy41; do
    echo "$b chip arch backend"
done
EOF
chmod +x "$P/tools/flash.sh"
CABLE=/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_CABLE1
{
    printf 'RIG_BENCH_HOST=planted-bench\n'
    for k in PICOPI PIZERO2350 TEENSY41 BLACKPILL; do
        printf 'RIG_CONSOLE_%s=%s*\n' "$k" "$CABLE"
    done
} > "$P/rig.conf"

# <vid:pid[ serial]>...: the planted bus, one device per argument, with an empty by-id directory.
plant_bus() {
    rm -rf "$P/sys" "$P/by-id"
    mkdir -p "$P/sys" "$P/by-id"
    n=0
    for d in "$@"; do
        n=$((n + 1))
        mkdir "$P/sys/$n"
        printf '%s\n' "${d%%:*}" > "$P/sys/$n/idVendor"
        r=${d#*:}
        printf '%s\n' "${r%% *}" > "$P/sys/$n/idProduct"
        if [ "${r#* }" != "$r" ]; then
            printf '%s\n' "${r#* }" > "$P/sys/$n/serial"
        fi
    done
}
plant_byid() { # <name>...
    for d in "$@"; do
        : > "$P/by-id/$d"
    done
}
# <board>...: bench-present.sh's status asking this box, its output in $P/out.
present() {
    BENCH_HOST= KICKOS_RIG="$P/rig.conf" bash "$P/tools/bench/bench-present.sh" "$@" > "$P/out" 2>&1
}
has() { # <ERE> <what is wrong without it>
    grep -qE -e "$1" "$P/out" || bad "$2: $(tr '\n' '~' < "$P/out")"
}

plant_bus "$RP_BUS"
env -u BENCH_HOST KICKOS_RIG="$P/rig.conf" bash "$P/tools/bench/bench-present.sh" picopi > "$P/out" 2>&1
got=$?
[ "$got" -eq 2 ] || bad "bench-present with BENCH_HOST unset exits $got, not 2, though the rig names a bench host that answers nothing"
has '^=== bench   planted-bench \(from RIG_BENCH_HOST' "bench-present with BENCH_HOST unset does not ask RIG_BENCH_HOST"
present picopi
got=$?
[ "$got" -eq 0 ] || bad "bench-present with BENCH_HOST set empty exits $got, not 0, over picopi in BOOTSEL"
has '^=== bench   THIS BOX .*BENCH_HOST is set empty' "BENCH_HOST set empty does not ask this box by name"
has '^picopi +present +2e8a:0003 ' "picopi in BOOTSEL is not present"

plant_bus '2e8a:000f 5F04'
present pizero2350
has '^pizero2350 +present +2e8a:000f ' "pizero2350 in BOOTSEL is not present"
plant_bus '16c0:0478'
present teensy41
has '^teensy41 +present +16c0:0478 ' "teensy41 in HalfKay is not present"

plant_bus '0403:6001 CABLE1' '1d6b:0002'
plant_byid usb-FTDI_FT232R_USB_UART_CABLE1-if00-port0 usb-KickOS_KickOS_console_0001-if00
present picopi
got=$?
[ "$got" -eq 1 ] || bad "bench-present exits $got, not 1, over picopi out of BOOTSEL"
has '^ +seen +a KickOS USB CDC console at /dev/serial/by-id/usb-KickOS_KickOS_console_0001-if00; also a row of pizero2350, teensy41,' \
    "a KickOS USB console is not reported as one any of its boards may present"

rm -f "$P/by-id/usb-KickOS_KickOS_console_0001-if00"
present picopi pizero2350 teensy41 blackpill
has '^picopi +ABSENT +2e8a:0003 ' "picopi with no device on the bus is not ABSENT by its BOOTSEL row"
has '^ +reading +not in BOOTSEL: .* A console cable is not a board\.' \
    "picopi with only its console cable on the bus is not read as a running or missing board"
has '^ +reading +not in HalfKay: ' "teensy41 with only its console cable on the bus has no reading"
has '^blackpill +ABSENT +1366:1020 ' "blackpill with no J-Link Pro on the bus is not ABSENT"
has "^ +console +$CABLE-if00-port0 \\(pinned by RIG_CONSOLE_PICOPI\\)" "one cable named by four rows does not resolve to its one device"
has '^ +SHARED with blackpill, pizero2350, teensy41: ' "one cable named by four rows is not reported SHARED"
if grep -q 'AMBIGUOUS' "$P/out"; then
    bad "one cable named by four rows reads as AMBIGUOUS"
fi

plant_bus '1a86:7523'
present esp32-wroom
if grep -qE '^ +console +/dev/serial/by-id/usb-1a86_USB_Serial-if00-port0' "$P/out"; then
    bad "esp32-wroom absent from by-id resolves a console: $(tr '\n' '~' < "$P/out")"
fi
plant_byid usb-1a86_USB_Serial-if00-port0
present esp32-wroom
has '^ +console +/dev/serial/by-id/usb-1a86_USB_Serial-if00-port0' "esp32-wroom present in by-id does not resolve its console"

plant_bus '0403:6001 CABLE1' "$JLINK_BUS"
present blackpill
got=$?
[ "$got" -eq 0 ] || bad "bench-present exits $got, not 0, over blackpill on the J-Link Pro"
has '^blackpill +SHARED +1366:1020 the J-Link Pro on its SWD header, serial 000177003338; also a row of picopi,' \
    "the J-Link Pro is reported as blackpill's alone"
has '^=== 0 present, 0 absent, 1 not decidable' "blackpill on the shared J-Link Pro is decided"

[ "$rc" -eq 0 ] || exit 1
echo "PASS: an absent board fails the pass; every declared variant is captured under its own tag"
echo "  and label; a failure its board allows is owed and a pass of it fails the pass; a loopback"
echo "  is judged only where the rig declares its fitting; boards sharing nothing are captured at"
echo "  once and boards sharing a cable or a probe one after the other, every image built first;"
echo "  bench-present asks this box when BENCH_HOST is set empty, reads BOOTSEL, HalfKay, a KickOS"
echo "  console and a bare cable for what each is, and reports a probe or a cable more than one"
echo "  board names as SHARED"
