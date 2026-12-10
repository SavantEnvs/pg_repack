#!/usr/bin/env bash
# mayhem/build.sh — build pg_repack (extension + client) against the pinned PostgreSQL in
# $PG_DEPS (mayhem/Dockerfile), the in-process single-user-backend fuzz harnesses, and the template
# data directory they run on. Everything lands in mayhem/out/ (gitignored):
#   out/pg/            runtime PostgreSQL tree (bin, lib, share) + pg_repack, harnesses in out/pg/bin
#   out/datadir/       initdb'd cluster with pg_repack installed and the fixtures (harnesses/fixtures.sql)
# The harness binaries locate share/ and the datadir relative to themselves, so they stay in out/pg/bin.
set -euo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH
: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${CC:=clang}" ; : "${CXX:=clang++}" ; : "${LIB_FUZZING_ENGINE:=-fsanitize=fuzzer}"
: "${STANDALONE_FUZZ_MAIN:=/opt/mayhem/StandaloneFuzzTargetMain.c}"
: "${MAYHEM_JOBS:=$(nproc)}"
: "${PG_DEPS:=/opt/toolchains/deps/postgresql-17.7}"
export SANITIZER_FLAGS DEBUG_FLAGS CC CXX LIB_FUZZING_ENGINE MAYHEM_JOBS

cd "$SRC"
PG_CONFIG="$PG_DEPS/bin/pg_config"
OUT="$SRC/mayhem/out"
RT="$OUT/pg"
H="$SRC/mayhem/harnesses"

# SanCov for the fuzzed code (pg_repack), only when a sanitizer build is requested
COV=""
[ -n "$SANITIZER_FLAGS" ] && COV="-fsanitize=fuzzer-no-link"

# 1) two runtime PostgreSQL trees, copied so nothing is loaded from /opt/toolchains at run time:
#    out/pg-test  pg_repack built with its NORMAL flags: the test suite's server, and the server that
#                 creates the template data directory
#    out/pg       pg_repack.so built with $SANITIZER_FLAGS + SanCov: loaded by the fuzz harnesses
TT="$OUT/pg-test"
for d in "$RT" "$TT"; do
  rm -rf "$d"
  mkdir -p "$d/lib"
  cp -a "$PG_DEPS/bin" "$PG_DEPS/share" "$d/"
  cp -a "$PG_DEPS"/lib/*.so "$d/lib/"
done

# 2) pg_repack, extension and client. PGXS appends COPT to CFLAGS and LDFLAGS; `make clean`
#    between the two builds so objects never mix.
make -s -C lib PG_CONFIG="$PG_CONFIG" clean
make -s -C bin PG_CONFIG="$PG_CONFIG" clean
make -s -C lib PG_CONFIG="$PG_CONFIG" -j"$MAYHEM_JOBS" COPT="${COVERAGE_FLAGS:-}"
make -s -C bin PG_CONFIG="$PG_CONFIG" -j"$MAYHEM_JOBS" COPT="${COVERAGE_FLAGS:-}"
cp lib/pg_repack.so "$TT/lib/"
cp lib/pg_repack.control lib/pg_repack--*.sql "$TT/share/extension/"
cp bin/pg_repack "$TT/bin/"
make -s -C lib PG_CONFIG="$PG_CONFIG" clean
make -s -C lib PG_CONFIG="$PG_CONFIG" -j"$MAYHEM_JOBS" COPT="$SANITIZER_FLAGS $COV $DEBUG_FLAGS"
cp lib/pg_repack.so "$RT/lib/"
cp lib/pg_repack.control lib/pg_repack--*.sql "$RT/share/extension/"

# 3) harnesses: an in-process single-user backend (whole PostgreSQL backend archive, symbols
#    exported for loadable modules such as pg_repack.so and plpgsql.so)
INC="-I$("$PG_CONFIG" --includedir-server) -I$H"
BACKEND="-Wl,--whole-archive $PG_DEPS/lib/libpostgres_backend.a -Wl,--no-whole-archive \
  $PG_DEPS/lib/libpgcommon_srv.a $PG_DEPS/lib/libpgport_srv.a -Wl,--export-dynamic -lm -ldl -lpthread"
OBJ="$OUT/obj"; mkdir -p "$OBJ"
$CXX $SANITIZER_FLAGS $DEBUG_FLAGS -c "$SRC/mayhem/lsan_off.cc" -o "$OBJ/lsan_off.o"
$CC $SANITIZER_FLAGS $DEBUG_FLAGS -c "$STANDALONE_FUZZ_MAIN" -o "$OBJ/standalone_main.o"
$CC $SANITIZER_FLAGS $COV $DEBUG_FLAGS $INC -c "$H/pgfz.c" -o "$OBJ/pgfz.o"
for t in fuzz_indexdef fuzz_functions; do
  $CC $SANITIZER_FLAGS $COV $DEBUG_FLAGS $INC -c "$H/$t.c" -o "$OBJ/$t.o"
  $CXX $SANITIZER_FLAGS $DEBUG_FLAGS $LIB_FUZZING_ENGINE "$OBJ/$t.o" "$OBJ/pgfz.o" "$OBJ/lsan_off.o" \
    $BACKEND -o "$RT/bin/$t"
  $CXX $SANITIZER_FLAGS $DEBUG_FLAGS "$OBJ/standalone_main.o" "$OBJ/$t.o" "$OBJ/pgfz.o" "$OBJ/lsan_off.o" \
    $BACKEND -o "$RT/bin/$t-standalone"
done

# 3b) the client's command line: an AFL target (pg_repack exits through exit()), the client
#     compiled with afl-clang-fast + sanitizers, main renamed so mayhem/harnesses/cli_argv.c
#     can feed it argv from a file. libpq and its helpers are linked statically from $PG_DEPS.
CLI_CC="${AFL_CC:-afl-clang-fast}"
CLIINC="-I$("$PG_CONFIG" --includedir) -I$("$PG_CONFIG" --includedir-server) -I$("$PG_CONFIG" --includedir)/internal -Ibin/pgut"
REPACK_VERSION=$(grep '"version":' META.json | head -1 | sed -e 's/[ 	]*"version":[ 	]*"\(.*\)",/\1/')
for f in bin/pg_repack.c bin/pgut/pgut.c bin/pgut/pgut-fe.c mayhem/harnesses/cli_argv.c; do
  extra=""; [ "$f" = bin/pg_repack.c ] && extra="-Dmain=pg_repack_main"
  AFL_QUIET=1 $CLI_CC $SANITIZER_FLAGS $DEBUG_FLAGS $CLIINC -DREPACK_VERSION="$REPACK_VERSION" $extra \
    -c "$f" -o "$OBJ/cli_$(basename "${f%.c}").o"
done
AFL_QUIET=1 $CLI_CC $SANITIZER_FLAGS $DEBUG_FLAGS "$OBJ"/cli_pg_repack.o "$OBJ"/cli_pgut.o \
  "$OBJ"/cli_pgut-fe.o "$OBJ"/cli_cli_argv.o "$OBJ/lsan_off.o" \
  "$PG_DEPS/lib/libpq.a" "$PG_DEPS/lib/libpgcommon_shlib.a" "$PG_DEPS/lib/libpgport_shlib.a" \
  -lm -lpthread -lstdc++ -o "$RT/bin/cli_argv"

# 4) template data directory: pg_repack installed + fixtures, made by the normal-flags tree (initdb
#    needs a non-root build user, as PostgreSQL itself does)
rm -rf "$OUT/datadir"
"$TT/bin/initdb" -D "$OUT/datadir" -U postgres -A trust -E UTF8 --locale=C --no-sync >/dev/null
cat >> "$OUT/datadir/postgresql.conf" <<CONF
shared_buffers = 16MB
max_connections = 5
max_worker_processes = 1
max_wal_senders = 0
autovacuum = off
fsync = off
full_page_writes = off
huge_pages = off
dynamic_shared_memory_type = mmap
CONF
"$TT/bin/postgres" --single -D "$OUT/datadir" postgres < "$H/fixtures.sql" > "$OUT/fixtures.log" 2>&1
if grep -q "ERROR" "$OUT/fixtures.log"; then cat "$OUT/fixtures.log" >&2; exit 1; fi
# the harnesses copy this template into a private 0700 directory per process; make it readable to
# whichever uid runs them (PostgreSQL's own initdb leaves it 0700 to the build user)
chmod -R a+rX "$OUT/datadir"
echo "build.sh: harnesses in $RT/bin"
