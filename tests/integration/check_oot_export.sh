#!/bin/sh
# SPDX-License-Identifier: CECILL-C
# Copyright (c) 2026 Philippe Leduc
#
# CI gate for the dependency-inversion acceptance criterion: install the KickOS sim package,
# then configure, build and run a standalone out-of-tree app against it via find_package(KickOS)
# and a plain add_executable linking KickOS::kernel and KickOS::system_default. The run must
# print the app's line and end with main's status through the default composition. A second
# project's composition runs a program KickOS ships, `program: uart`, which no line of its
# CMakeLists.txt names. Both then build and run with the source tree under
# add_subdirectory(KickOS). The MCU half of the same criterion is check_oot_export_mcu.sh.
#
# usage: check_oot_export.sh <kickos-build-dir> <kickos-source-dir> <cmake> <generator>

set -eu
. "$(dirname "$0")/../lib/gate.sh"

KICKOS_BUILD="$1"
KICKOS_SRC="$2"
CMAKE="${3:-cmake}"
GEN="${4:-Ninja}"

scratch_dir

# Must match examples/oot-app/main.cc.
APP_LINE='[oot] hello from an out-of-tree KickOS app'
APP_STATUS=42

# The provisioning THIS build resolved, read from the header it generated, and handed to the
# child configure, where oot_provisioning.cc asserts the installed headers state the same. A
# deleted board_config.h install rule otherwise leaves config/system.h's fleet defaults
# standing and the app compiles against a geometry the libraries do not have.
BOARD_CFG="$KICKOS_BUILD/generated/include/kickos/board_config.h"
[ -f "$BOARD_CFG" ] || fail "no generated board_config.h at $BOARD_CFG"
knob() {
  awk -v k="$1" '$1 == "#define" && $2 == k { print $3; exit }' "$BOARD_CFG"
}
EXPECT_BUDGET_THREADS="$(knob KICKOS_BUDGET_THREADS)"
EXPECT_USER_STACK_SIZE="$(knob KICKOS_USER_STACK_SIZE)"
[ -n "$EXPECT_BUDGET_THREADS" ] || fail "$BOARD_CFG states no KICKOS_BUDGET_THREADS"
[ -n "$EXPECT_USER_STACK_SIZE" ] || fail "$BOARD_CFG states no KICKOS_USER_STACK_SIZE"

echo "== installing KickOS package to $TMP/prefix =="
"$CMAKE" --install "$KICKOS_BUILD" --prefix "$TMP/prefix" >/dev/null \
  || fail "cmake --install failed"

echo "== the installed export manifest and its descriptions =="
installed_manifest "$KICKOS_BUILD" "$KICKOS_SRC" "$TMP/prefix"

echo "== the names a user links, under KickOS:: =="
package_toolchain "$TMP/prefix"
package_names "$KICKOS_BUILD" "$KICKOS_SRC" "$CMAKE" "$TMP/prefix" "$TMP/names" \
  -DCMAKE_TOOLCHAIN_FILE="$PACKAGE_TC"

echo "== a configure with the PC's compiler alone is refused, naming the toolchain file =="
if "$CMAKE" -S "$KICKOS_SRC/examples/oot-app" -B "$TMP/bare" -G "$GEN" \
  -DCMAKE_PREFIX_PATH="$TMP/prefix" >"$TMP/bare.log" 2>&1; then
  fail "an out-of-tree configure without the package's toolchain file is accepted"
fi
grep -qF -- "-DCMAKE_TOOLCHAIN_FILE=$PACKAGE_TC" "$TMP/bare.log" || {
  sed -n '1,20p' "$TMP/bare.log" >&2
  fail "the refusal of a configure without the package's toolchain file does not name the file"
}

echo "== configuring out-of-tree app via find_package(KickOS) =="
"$CMAKE" -S "$KICKOS_SRC/examples/oot-app" -B "$TMP/build" -G "$GEN" \
  -DCMAKE_PREFIX_PATH="$TMP/prefix" -DCMAKE_TOOLCHAIN_FILE="$PACKAGE_TC" \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DKICKOS_HOST_FLAGS=-Wl,--defsym=oot_host_flag=1 \
  -DCMAKE_PROJECT_INCLUDE="$KICKOS_SRC/tests/integration/oot_provisioning.cmake" \
  -DKICKOS_EXPECT_BUDGET_THREADS="$EXPECT_BUDGET_THREADS" \
  -DKICKOS_EXPECT_USER_STACK_SIZE="$EXPECT_USER_STACK_SIZE" >/dev/null \
  || fail "out-of-tree configure (find_package) failed"

echo "== building out-of-tree app =="
"$CMAKE" --build "$TMP/build" >/dev/null || fail "out-of-tree build failed"

APP="$TMP/build/oot_app"
[ -x "$APP" ] || fail "out-of-tree app binary not produced"

# The package ADVERTISES cxx_std_17 while the kernel is built at C++20, so every header
# it ships has to compile at the advertised level. The fourth argument is the C compiler for
# the C-facing half of the same package, and the fifth the definitions this package puts on
# the compile line above, which is why the arm runs after the app is built and not before.
package_defs "$TMP/build/compile_commands.json" "$TMP/defs"
"$(dirname "$0")/../static/check_public_headers.sh" "$TMP/prefix" "${CXX:-g++}" c++17 "${CC:-gcc}" \
  "$TMP/defs" \
  || fail "the installed headers do not compile at the level the package advertises"

# The raw kernel console write is poisoned in an app TU, under the definitions the package
# puts on the app's compile line; the measured macro is the spelling that still compiles.
echo "== an app TU that writes the kernel console raw does not compile =="
set --
while IFS= read -r _d; do
  set -- "$@" "$_d"
done < "$TMP/defs"
app_tu() { # <tag> <C++ source> <compiler argument>... -> 0 when it compiles
  _at_tag="$1"
  _at_src="$2"
  shift 2
  printf '%s\n' "$_at_src" | "${CXX:-g++}" -std=c++17 -fsyntax-only "$@" \
    -I"$TMP/prefix/include" -x c++ - 2>"$TMP/raw_$_at_tag.err"
}
app_tu measured '#include <kickos/sys.h>
int f() { return KICKOS_KCONSOLE_MEASURED(DROP, "x", 1); }' "$@" || {
  sed -n '1,4p' "$TMP/raw_measured.err" >&2
  fail "an app TU writing through KICKOS_KCONSOLE_MEASURED does not compile, so the refusals
      below would be the probe's own"
}
for _raw in 'call:#include <kickos/sys.h>
int f() { return kos_kconsole_write("x", 1, 0); }' 'number:#include <kickos/sys/abi.h>
int f() { return KOS_SYS_KCONSOLE_WRITE; }'; do
  _tag="${_raw%%:*}"
  if app_tu "$_tag" "${_raw#*:}" "$@"; then
    fail "an app TU writing the kernel console raw ($_tag) compiles, so the poison in
      <kickos/sys.h> and <kickos/sys/abi.h> is keyed on nothing an app TU defines"
  fi
  grep -q 'poisoned' "$TMP/raw_$_tag.err" || {
    sed -n '1,4p' "$TMP/raw_$_tag.err" >&2
    fail "an app TU writing the kernel console raw ($_tag) is refused, but not by the poison"
  }
done

# Our warning flags are this project's hygiene policy and not part of the interface, so
# nothing on the exported targets may carry one.
echo "== our warning policy must not reach the consumer's TUs =="
CDB="$TMP/build/compile_commands.json"
if [ -f "$CDB" ]; then
  # Anchored on a leading space so -Wl,... link options do not false-trip.
  if grep -qE ' -W(all|extra|shadow|undef|error)\b' "$CDB"; then
    grep -oE ' -W(all|extra|shadow|undef|error)\b' "$CDB" | sort -u
    fail "KickOS warning flags leaked onto an out-of-tree consumer's compile line"
  fi
else
  fail "no compile_commands.json: cannot check the consumer's flag posture"
fi

echo "== the app links a system target =="
tool_out "$TMP/app_syms" '^ *[0-9]+: ' "${READELF:-readelf}" -sW "$APP"
awk '($5 == "GLOBAL" || $5 == "LOCAL") && $7 != "UND" && $8 ~ /^kickos_link_one_system_target$/ { found = 1 }
     END { exit !found }' "$TMP/app_syms" \
  || fail "the out-of-tree app defines no kickos_link_one_system_target, so it links no system \
target and the run below would not witness the default composition"

grep -q ' oot_host_flag$' "$TMP/app_syms" \
  || fail "the consumer's KICKOS_HOST_FLAGS did not reach the final link"

echo "== running out-of-tree app through the default composition =="
"$(dirname "$0")/check_system_default.sh" "$APP" "$APP_LINE" "$APP_STATUS" \
  || fail "the out-of-tree app did not print its line and end with status $APP_STATUS"

# The client and composition of user/apps/common/uartloop, for a CMakeLists.txt.
uart_project() {
  cat <<EOF
add_executable(uartloop "$KICKOS_SRC/user/apps/common/uartloop/main.cc")
kickos_compose(uartloop_system "$KICKOS_SRC/user/apps/common/uartloop/system.yaml")
target_link_libraries(uartloop PRIVATE KickOS::kickos uartloop_system)
EOF
}
echo "== a composition that runs the package's uart program =="
mkdir -p "$TMP/uart-src"
{
  echo 'cmake_minimum_required(VERSION 3.24)'
  echo 'project(kickos_uart_app LANGUAGES C CXX)'
  echo 'find_package(KickOS REQUIRED)'
  uart_project
} >"$TMP/uart-src/CMakeLists.txt"
{
  "$CMAKE" -S "$TMP/uart-src" -B "$TMP/uart" -G "$GEN" -DCMAKE_PREFIX_PATH="$TMP/prefix" \
      -DCMAKE_TOOLCHAIN_FILE="$PACKAGE_TC" \
    && "$CMAKE" --build "$TMP/uart"
} >"$TMP/uart.log" 2>&1 || {
  grep -m5 -i -A6 'error' "$TMP/uart.log" >&2
  fail "a composition naming program: uart does not build against the package"
}
"$(dirname "$0")/check_sim_uartloop.sh" "$TMP/uart/uartloop" || fail "the package's uart program does not serve"

# The same apps with the source tree as a subdirectory of the consumer's project, where the top
# of the build is the consumer's and not KickOS's.
echo "== configuring the same apps with add_subdirectory(KickOS) =="
mkdir -p "$TMP/subdir-src"
cat >"$TMP/subdir-src/CMakeLists.txt" <<EOF
cmake_minimum_required(VERSION 3.24)
project(kickos_subdir_app LANGUAGES C CXX)
set(KICKOS_BUILD_APPS OFF CACHE BOOL "")
set(KICKOS_BUILD_TESTS OFF CACHE BOOL "")
add_subdirectory("$KICKOS_SRC" kickos)
add_executable(subdir_app "$KICKOS_SRC/examples/oot-app/main.cc"
               "$KICKOS_SRC/tests/integration/oot_provisioning.cc")
target_compile_definitions(subdir_app PRIVATE KICKOS_EXPECT_BUDGET_THREADS=$EXPECT_BUDGET_THREADS
                           KICKOS_EXPECT_USER_STACK_SIZE=$EXPECT_USER_STACK_SIZE)
target_link_libraries(subdir_app PRIVATE KickOS::kickos KickOS::system_default)
$(uart_project)
EOF
cache_of() {
  sed -n "s/^$1:[A-Z]*=//p" "$KICKOS_BUILD/CMakeCache.txt"
}
SUB_TC="$(cache_of CMAKE_TOOLCHAIN_FILE)"
[ -n "$SUB_TC" ] || fail "$KICKOS_BUILD/CMakeCache.txt names no CMAKE_TOOLCHAIN_FILE"
"$CMAKE" -S "$TMP/subdir-src" -B "$TMP/subdir" -G "$GEN" \
  -DCMAKE_MAKE_PROGRAM="$(cache_of CMAKE_MAKE_PROGRAM)" -DCMAKE_TOOLCHAIN_FILE="$SUB_TC" \
  -DKICKOS_BOARD="$(cache_of KICKOS_BOARD)" -DKICKOS_UBSAN="$(cache_of KICKOS_UBSAN)" \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
  >"$TMP/subdir.configure.log" 2>&1 || {
  sed -n '/CMake Error/,$p' "$TMP/subdir.configure.log" | sed -n '1,30p' >&2
  fail "add_subdirectory(KickOS) does not configure"
}
"$CMAKE" --build "$TMP/subdir" --target subdir_app uartloop >"$TMP/subdir.build.log" 2>&1 || {
  grep -m5 -E 'error|Error' "$TMP/subdir.build.log" >&2
  fail "add_subdirectory(KickOS) does not build the apps"
}
"$(dirname "$0")/check_sim_uartloop.sh" "$TMP/subdir/uartloop" \
  || fail "the uart program does not serve in a subdirectory build"
"$(dirname "$0")/check_system_default.sh" "$TMP/subdir/subdir_app" "$APP_LINE" "$APP_STATUS" \
  || fail "the add_subdirectory app did not print its line and end with status $APP_STATUS"

echo "== a subdirectory build keeps the warning flags and drops -Werror =="
SUB_CDB="$TMP/subdir/compile_commands.json"
grep -q ' -Wall ' "$SUB_CDB" || fail "no TU in $SUB_CDB carries -Wall, so the -Werror check \
below reads lines the warning flags never reach"
if grep -qE ' -Werror\b' "$SUB_CDB"; then
  fail "KickOS built as a consumer's subdirectory turns its warnings into errors"
fi

if [ "$(cache_of KICKOS_UBSAN)" = ON ]; then
  echo "== a UBSan build's programs, the consumer's own included, take the sanitizer =="
  for _db in "$CDB" "$SUB_CDB"; do
    grep 'examples/oot-app/main.cc' "$_db" | grep -q -- '-fsanitize-trap=undefined' \
      || fail "the consumer's main.cc in $_db is compiled without the sanitizer"
  done
fi

echo "PASS: the find_package(KickOS) and add_subdirectory(KickOS) apps ran and ended with main's status"
