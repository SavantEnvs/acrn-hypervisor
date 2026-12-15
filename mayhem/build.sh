#!/usr/bin/env bash
#
# mayhem/build.sh — build this repo's fuzz harness(es). EDIT per repo.
#
# Runs inside the commit image (mayhem/Dockerfile) as `mayhem` in /mayhem. The base image
# (ghcr.io/savantenvs/base) already exports the build contract — use these, don't redefine:
#   CC, CXX             stock clang / clang++
#   LIB_FUZZING_ENGINE  -fsanitize=fuzzer   (link into each harness that has a LLVMFuzzer entry)
#   SANITIZER_FLAGS     -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
#                       (ASan + UBSan, both set to HALT — so Mayhem catches memory AND UB defects)
#   DEBUG_FLAGS         -g -gdwarf-3   (DWARF debug info — always on for fuzz/standalone builds,
#                       independent of the sanitizer off-switch; DWARF version must be < 4)
#   RUST_DEBUG_FLAGS    -C debuginfo=2 -C force-frame-pointers=yes -C llvm-args=-gdwarf-3
#                       (thread through RUSTFLAGS on every cargo-fuzz build)
#   GO_DEBUG_FLAGS      -gcflags=all=-N -l
#                       (thread through go build / go-fuzz-build so the linked ELF keeps symbols)
#   SRC                 /mayhem (the repo source)
#
# Contract: build EVERYTHING here — one runnable binary per fuzz harness, AND the project's test
# suite (so mayhem/test.sh only has to RUN it, never compile). Keep it ADDITIVE (build upstream as
# upstream documents; don't edit upstream files). IMPORTANT: build the PROJECT ITSELF with
# $SANITIZER_FLAGS and $DEBUG_FLAGS (not just the harness) so the fuzzed code is instrumented
# AND carries DWARF < 4 symbols — otherwise ASan/UBSan only see the harness, not the library
# you're trying to find bugs in, and backtraces won't resolve project source lines. Build the TEST
# suite with the project's NORMAL flags (a clean, independent build) so test.sh stays an honest
# functional oracle and won't false-fail on benign UB. Leave the test binary/runner where test.sh
# expects it.
set -euo pipefail

# clang rejects SOURCE_DATE_EPOCH='' (empty) — it must be unset or a valid integer.
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH

# Build knobs come from the ENVIRONMENT (overridable), with sane defaults — no if-statements,
# just parameter-expansion fallbacks. Default sanitizers are the base's ASan+UBSan (halting); override
# per build via the Dockerfile's `--build-arg SANITIZER_FLAGS="..."`.
# NB: SANITIZER_FLAGS uses `=` (no colon) on purpose — `=` only fills when the var is UNSET, so an
# explicit EMPTY value (`--build-arg SANITIZER_FLAGS=`) is honored and builds with NO sanitizers
# (useful when you want the program's natural crash / full backtrace, not an ASan report). The other
# knobs use `:=` (default on empty too). MAYHEM_JOBS sets build parallelism (falls back to nproc).
: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
# DEBUG_FLAGS carries DWARF debug info INDEPENDENTLY of the sanitizer off-switch (so an empty
# SANITIZER_FLAGS still yields DWARF symbols). DWARF MUST be < 4 (Mayhem triage can't read >=4); clang-19's
# plain `-g` emits DWARF-5, so `-gdwarf-3` is explicit. Apply $DEBUG_FLAGS to the fuzz/harness/standalone
# builds (NOT the test/oracle build). Rust/Go carry the same intent via their language flags below.
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${RUST_DEBUG_FLAGS:=-C debuginfo=2 -C force-frame-pointers=yes -C llvm-args=-gdwarf-3}"
: "${GO_DEBUG_FLAGS:=-gcflags=all=-N -l}"
: "${CC:=clang}" ; : "${CXX:=clang++}" ; : "${LIB_FUZZING_ENGINE:=-fsanitize=fuzzer}"
: "${MAYHEM_JOBS:=$(nproc)}"
# COVERAGE_FLAGS: empty by default → no effect on the normal oracle build. Set it via the Dockerfile's
# `--build-arg COVERAGE_FLAGS="-fprofile-instr-generate -fcoverage-mapping"` to instrument the TEST
# build for source-coverage measurement (how much of the project the test suite actually exercises —
# a quality signal for the oracle; complements the anti-reward-hack sabotage check). APPEND it to the
# test build's compile+link flags in step 3 (NOT the fuzz build); after `test.sh` runs, merge with
# `llvm-profdata` and report with `llvm-cov`. Empty value is honored (`=`, not `:=`).
: "${COVERAGE_FLAGS=}"
export SANITIZER_FLAGS DEBUG_FLAGS RUST_DEBUG_FLAGS GO_DEBUG_FLAGS CC CXX LIB_FUZZING_ENGINE MAYHEM_JOBS COVERAGE_FLAGS

cd "$SRC"

OUT="$SRC/mayhem/out"            # intermediates (gitignored via mayhem/.gitignore)
CRASHLOG="$SRC/misc/debug_tools/acrn_crashlog"
DM="$SRC/devicemodel"
CL_INC=(-I"$CRASHLOG/common/include" -I"$CRASHLOG/acrnprobe/include" -I/usr/include/libxml2)
CL_LIBS=(-lxml2 -lcrypto -lblkid -lext2fs -lcom_err -lsystemd -lpthread -lrt)
DM_INC=(-I"$DM/include" -I"$DM/include/public")
# upstream's own defines for these trees (crashlog Makefile: -D_GNU_SOURCE -std=gnu11 -fcommon;
# devicemodel Makefile: -D_GNU_SOURCE -DNO_OPENSSL -std=gnu11 -fno-delete-null-pointer-checks -fwrapv;
# -fwrapv makes signed overflow wrap by definition, as in upstream's acrn-dm build)
CL_DEFS=(-D_GNU_SOURCE -std=gnu11 -fcommon)
DM_DEFS=(-D_GNU_SOURCE -DNO_OPENSSL -std=gnu11 -fno-delete-null-pointer-checks -fwrapv)
# acrnprobe's sources minus main.c (the harness/selftest provide main)
CL_SRCS=("$CRASHLOG"/common/*.c)
for f in "$CRASHLOG"/acrnprobe/*.c; do [ "$(basename "$f")" = main.c ] || CL_SRCS+=("$f"); done
DM_SRCS=("$DM/core/sw_load_elf.c" "$DM/core/sw_load_common.c")

# compile_lib <outdir> <cc> <flags...> -- <defs/includes...> -- <sources...>
compile_set() {
  local dir="$1" cc="$2"; shift 2
  local flags=() defs=()
  while [ "$1" != "--" ]; do flags+=("$1"); shift; done; shift
  while [ "$1" != "--" ]; do defs+=("$1"); shift; done; shift
  mkdir -p "$dir"
  local objs=()
  for src in "$@"; do
    local o="$dir/$(basename "${src%.c}").o"
    # shellcheck disable=SC2086
    "$cc" -c ${flags[@]+"${flags[@]}"} "${defs[@]}" "$src" -o "$o"
    objs+=("$o")
  done
  rm -f "$dir/lib.a"; ar rcs "$dir/lib.a" "${objs[@]}"
}

read -r -a SAN <<<"$SANITIZER_FLAGS"
read -r -a DBG <<<"$DEBUG_FLAGS"
read -r -a COV <<<"$COVERAGE_FLAGS"

# lsan_off.o: disables LeakSanitizer in every fuzz/standalone binary (build-time hook)
mkdir -p "$OUT"
"$CXX" ${SAN[@]+"${SAN[@]}"} "${DBG[@]}" -c "$SRC/mayhem/lsan_off.cc" -o "$OUT/lsan_off.o"
afl-clang-fast++ ${SAN[@]+"${SAN[@]}"} "${DBG[@]}" -c "$SRC/mayhem/lsan_off.cc" -o "$OUT/lsan_off_afl.o"

# 1) libFuzzer target: acrnprobe Android history_event parser (project code sanitized + SanCov)
compile_set "$OUT/cl-fuzz" "$CC" ${SAN[@]+"${SAN[@]}"} "${DBG[@]}" -fsanitize=fuzzer-no-link -- "${CL_DEFS[@]}" "${CL_INC[@]}" -- "${CL_SRCS[@]}"
"$CC" ${SAN[@]+"${SAN[@]}"} "${DBG[@]}" $LIB_FUZZING_ENGINE "${CL_DEFS[@]}" "${CL_INC[@]}" \
  "$SRC/mayhem/harnesses/fuzz_android_event.c" "$OUT/cl-fuzz/lib.a" "$OUT/lsan_off.o" "${CL_LIBS[@]}" \
  -lstdc++ -o "$SRC/fuzz_android_event"
"$CC" ${SAN[@]+"${SAN[@]}"} "${DBG[@]}" "${CL_DEFS[@]}" "${CL_INC[@]}" "$STANDALONE_FUZZ_MAIN" \
  "$SRC/mayhem/harnesses/fuzz_android_event.c" "$OUT/cl-fuzz/lib.a" "$OUT/lsan_off.o" "${CL_LIBS[@]}" \
  -lstdc++ -o "$SRC/fuzz_android_event-standalone"

# 2) AFL file-input targets (one process per input: both code paths keep never-reset global state)
compile_set "$OUT/cl-afl" afl-clang-fast ${SAN[@]+"${SAN[@]}"} "${DBG[@]}" -- "${CL_DEFS[@]}" "${CL_INC[@]}" -- "${CL_SRCS[@]}"
afl-clang-fast ${SAN[@]+"${SAN[@]}"} "${DBG[@]}" "${CL_DEFS[@]}" "${CL_INC[@]}" \
  "$SRC/mayhem/harnesses/afl_load_conf.c" "$OUT/cl-afl/lib.a" "$OUT/lsan_off_afl.o" "${CL_LIBS[@]}" \
  -lstdc++ -o "$SRC/afl_load_conf"
compile_set "$OUT/dm-afl" afl-clang-fast ${SAN[@]+"${SAN[@]}"} "${DBG[@]}" -- "${DM_DEFS[@]}" "${DM_INC[@]}" -- "${DM_SRCS[@]}"
afl-clang-fast ${SAN[@]+"${SAN[@]}"} "${DBG[@]}" "${DM_DEFS[@]}" "${DM_INC[@]}" \
  "$SRC/mayhem/harnesses/afl_elf_loader.c" "$SRC/mayhem/harnesses/dm_shim.c" "$OUT/dm-afl/lib.a" \
  "$OUT/lsan_off_afl.o" -lstdc++ -o "$SRC/afl_elf_loader"
# acrn-dm virtio-blk as a guest drives it: the real virtqueue core + device, the PCI core / host
# block backend / acrn-dm services replaced by mayhem/harnesses/virtio_shim.c
VBLK_SRCS=("$DM/hw/pci/virtio/virtio.c" "$DM/hw/pci/virtio/virtio_block.c" "$DM/lib/dm_string.c")
compile_set "$OUT/vblk-afl" afl-clang-fast ${SAN[@]+"${SAN[@]}"} "${DBG[@]}" -- "${DM_DEFS[@]}" "${DM_INC[@]}" -- "${VBLK_SRCS[@]}"
afl-clang-fast ${SAN[@]+"${SAN[@]}"} "${DBG[@]}" "${DM_DEFS[@]}" "${DM_INC[@]}" \
  "$SRC/mayhem/harnesses/afl_virtio_blk.c" "$SRC/mayhem/harnesses/virtio_shim.c" "$OUT/vblk-afl/lib.a" \
  "$OUT/lsan_off_afl.o" -lcrypto -lpthread -lstdc++ -o "$SRC/afl_virtio_blk"

# 3) Known-answer self-tests with NORMAL flags (no sanitizers) — mayhem/test.sh only runs them
compile_set "$OUT/cl-test" "$CC" -O1 ${COV[@]+"${COV[@]}"} -- "${CL_DEFS[@]}" "${CL_INC[@]}" -- "${CL_SRCS[@]}"
"$CC" -O1 ${COV[@]+"${COV[@]}"} "${CL_DEFS[@]}" "${CL_INC[@]}" "$SRC/mayhem/tests/crashlog_selftest.c" \
  "$OUT/cl-test/lib.a" "${CL_LIBS[@]}" -o "$OUT/crashlog_selftest"
compile_set "$OUT/dm-test" "$CC" -O1 ${COV[@]+"${COV[@]}"} -- "${DM_DEFS[@]}" "${DM_INC[@]}" -- "${DM_SRCS[@]}"
"$CC" -O1 ${COV[@]+"${COV[@]}"} "${DM_DEFS[@]}" "${DM_INC[@]}" "$SRC/mayhem/tests/elf_loader_selftest.c" \
  "$SRC/mayhem/harnesses/dm_shim.c" "$OUT/dm-test/lib.a" -o "$OUT/elf_loader_selftest"
compile_set "$OUT/vblk-test" "$CC" -O1 ${COV[@]+"${COV[@]}"} -- "${DM_DEFS[@]}" "${DM_INC[@]}" -- "${VBLK_SRCS[@]}"
"$CC" -O1 ${COV[@]+"${COV[@]}"} "${DM_DEFS[@]}" "${DM_INC[@]}" "$SRC/mayhem/tests/virtio_blk_selftest.c" \
  "$SRC/mayhem/harnesses/virtio_shim.c" "$OUT/vblk-test/lib.a" -lcrypto -lpthread -o "$OUT/virtio_blk_selftest"

echo "build.sh: done"
