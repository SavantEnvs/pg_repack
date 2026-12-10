#!/usr/bin/env bash
#
# mayhem/test.sh — RUN this repo's OWN functional test suite (already built by mayhem/build.sh).
# exit 0 = pass. EDIT per repo. PATCH-grade oracle: after an agent patches the source, the grader
# rebuilds (build.sh) then runs this. DELETE this file if the repo has no meaningful tests.
#
# IMPORTANT:
#  * Must assert BEHAVIOR/OUTPUT, not just exit status. The oracle has to check asserted values /
#    golden-output diffs / known-answer results — so a PATCH that "fixes" a bug by making the program
#    exit(0) (or any no-op) FAILS here. Running inputs and checking only "exit 0 / didn't crash" is
#    NOT a functional test (it's trivially reward-hackable) — use the project's real assertion suite.
#  * Do NOT build here — mayhem/build.sh already compiled the test suite (with the project's normal
#    flags). This script only RUNS the pre-built tests and reports counts. If the test runner is
#    missing, that's a build.sh bug — fail loudly rather than silently rebuilding.
#  * REQUIRED OUTPUT — a CTRF (https://ctrf.io) summary so Mayhem/the PATCH grader reads the counts:
#      - writes a CTRF JSON report to ${CTRF_REPORT:-$SRC/ctrf-report.json}, and
#      - prints a one-line `CTRF {...}` marker to stdout (same JSON, compact).
#    Only `results.summary` (with tests/passed/failed/pending/skipped/other) is required.
#    Use the emit_ctrf helper below; it computes tests = passed+failed+skipped and sets the exit
#    code (0 iff failed==0). Map your framework's output to passed/failed/skipped.
set -uo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH
: "${MAYHEM_JOBS:=$(nproc)}"   # build parallelism; env-overridable, falls back to nproc (use -j"$MAYHEM_JOBS")
cd "$SRC"

# emit_ctrf <tool> <passed> <failed> [skipped] [pending] [other]
# Writes a CTRF report (file + stdout `CTRF {...}` marker) and returns non-zero iff failed>0.
emit_ctrf() {
  local tool="$1" passed="$2" failed="$3" skipped="${4:-0}" pending="${5:-0}" other="${6:-0}"
  local tests=$(( passed + failed + skipped + pending + other ))
  cat > "${CTRF_REPORT:-$SRC/ctrf-report.json}" <<JSON
{
  "results": {
    "tool": { "name": "$tool" },
    "summary": {
      "tests": $tests,
      "passed": $passed,
      "failed": $failed,
      "pending": $pending,
      "skipped": $skipped,
      "other": $other
    }
  }
}
JSON
  printf 'CTRF {"results":{"tool":{"name":"%s"},"summary":{"tests":%d,"passed":%d,"failed":%d,"pending":%d,"skipped":%d,"other":%d}}}\n' \
    "$tool" "$tests" "$passed" "$failed" "$pending" "$skipped" "$other"
  [ "$failed" -eq 0 ]
}

# pg_repack's own regression suite (regress/, pg_regress golden-output diffs) against a throwaway
# PostgreSQL cluster run from mayhem/out/pg-test (built by build.sh with pg_repack's normal flags).
PG_DEPS="${PG_DEPS:-/opt/toolchains/deps/postgresql-17.7}"
TT="$SRC/mayhem/out/pg-test"
for f in "$TT/bin/postgres" "$TT/bin/pg_repack" "$TT/lib/pg_repack.so"; do
  [ -x "$f" ] || [ -f "$f" ] || { echo "test.sh: $f missing — run mayhem/build.sh" >&2; emit_ctrf pg_regress 0 1; exit 1; }
done
W="$(mktemp -d "${TMPDIR:-/tmp}/pg_repack-test.XXXXXX")"
export PGHOST="$W" PGPORT=54329 PGUSER=postgres PGDATABASE=postgres
export PATH="$TT/bin:$PATH"
cleanup() { "$TT/bin/pg_ctl" -D "$W/data" -m immediate stop >/dev/null 2>&1; rm -rf "$W"; }
trap cleanup EXIT
"$TT/bin/initdb" -D "$W/data" -U postgres -A trust -E UTF8 --locale=C --no-sync >"$W/initdb.log" 2>&1 \
  || { cat "$W/initdb.log"; emit_ctrf pg_regress 0 1; exit 1; }
"$TT/bin/pg_ctl" -D "$W/data" -w -l "$W/server.log" \
  -o "-k $W -p $PGPORT -c listen_addresses= -c fsync=off -c wal_level=logical -c max_wal_senders=2" start >/dev/null \
  || { cat "$W/server.log"; emit_ctrf pg_regress 0 1; exit 1; }
# tablespaces the tablespace test expects (regress/create_tablespaces.sh, under the scratch dir)
for ts in testts 1testts 'test ts' 'test"ts'; do
  mkdir -p "$W/ts/$ts"
  q=${ts//\"/\"\"}
  psql -qX -c "CREATE TABLESPACE \"$q\" LOCATION '$W/ts/$ts'" >/dev/null
done

out="$W/regress.out"
make -C regress PG_CONFIG="$PG_DEPS/bin/pg_config" installcheck >"$out" 2>&1
rc=$?
cat "$out"
[ -f regress/regression.diffs ] && head -100 regress/regression.diffs
passed=$(grep -cE '^(ok|test) .*\.\.\. ok|^ok [0-9]+ ' "$out" || true)
failed=$(grep -cE '^not ok [0-9]+ |\.\.\. FAILED' "$out" || true)
# pg_regress exits non-zero without a per-test line when it cannot run at all
if [ "$rc" -ne 0 ] && [ "$failed" -eq 0 ]; then failed=1; fi
emit_ctrf pg_regress "$passed" "$failed" 0
