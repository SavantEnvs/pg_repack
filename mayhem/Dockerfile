# syntax=docker/dockerfile:1.7
# Commit image for pg_repack (PostgreSQL extension + client). Built on the org base.
FROM ghcr.io/savantenvs/base:20261023

ARG COMMIT
ARG REPO_URL
ARG SOURCE_DATE_EPOCH
ARG SANITIZER_FLAGS
ARG COVERAGE_FLAGS=
ARG MAYHEM_JOBS=

# PostgreSQL is pg_repack's host (the extension only runs inside a backend, the client links libpq).
# Built once, uninstrumented, from a pinned tarball into /opt/toolchains/deps (SPEC §6.2 item 19):
#   src/                       the PostgreSQL source
#   bin/ include/ share/ lib/  a normal `make install` (pg_config, initdb, postgres, libpq.a, server headers)
#   lib/libpostgres_backend.a  every backend object except main/main.o, so mayhem/harnesses can link an
#                              in-process single-user backend (with libpgport_srv.a / libpgcommon_srv.a)
# The install tree necessarily carries PostgreSQL's own loadable modules (plpgsql, encoding conversions);
# build.sh copies the runtime part of the tree under /mayhem, so nothing is loaded from /opt at run time.
USER root
ARG PG_VER=17.7
ARG PG_SHA256=ef9e343302eccd33112f1b2f0247be493cb5768313adeb558b02de8797a2e9b5
COPY --chown=0:0 mayhem/print-backend-objs.mk /tmp/print-backend-objs.mk
RUN d=/opt/toolchains/deps/postgresql-${PG_VER} && mkdir -p "$d/src" /tmp/pgb \
 && curl -fsSL -o /tmp/pg.tar.bz2 https://ftp.postgresql.org/pub/source/v${PG_VER}/postgresql-${PG_VER}.tar.bz2 \
 && echo "${PG_SHA256}  /tmp/pg.tar.bz2" | sha256sum -c - \
 && tar -xjf /tmp/pg.tar.bz2 --strip-components=1 -C "$d/src" && cd /tmp/pgb \
 && "$d/src/configure" --prefix="$d" --without-icu --without-readline --without-zlib \
        --without-zstd --without-lz4 --without-openssl --without-gssapi --without-ldap \
        CC=clang CFLAGS="-O1 -g -gdwarf-3 -fno-omit-frame-pointer" \
 && make -j"$(nproc)" -s && make -s install \
 && objs=$(make -s -C src/backend -f Makefile -f /tmp/print-backend-objs.mk print-backend-objs) \
 && ar rcs "$d/lib/libpostgres_backend.a" $(echo $objs | tr ' ' '\n' | grep '\.o$' | grep -v '/main/main\.o$') \
 && cp src/port/libpgport_srv.a src/common/libpgcommon_srv.a "$d/lib/" \
 && cd / && rm -rf /tmp/pgb /tmp/pg.tar.bz2 /tmp/print-backend-objs.mk && chmod -R a+rX "$d"
ENV PG_DEPS=/opt/toolchains/deps/postgresql-17.7

USER mayhem
WORKDIR /mayhem
COPY --chown=2000:2000 . /mayhem

RUN if [ -x /opt/mayhem/ccache/prefill ]; then /opt/mayhem/ccache/prefill bash mayhem/build.sh; \
    else bash mayhem/build.sh; fi

RUN if [ -f mayhem/test.sh ]; then bash mayhem/test.sh; else echo "no mayhem/test.sh — repo ships no functional tests"; fi

LABEL org.opencontainers.image.source="${REPO_URL}" \
      org.opencontainers.image.revision="${COMMIT}" \
      rlenv.tier="commit" \
      rlenv.source_date_epoch="${SOURCE_DATE_EPOCH}" \
      rlenv.user="mayhem"

USER mayhem
WORKDIR /mayhem
