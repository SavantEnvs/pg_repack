/*
 * pgfz.h - an in-process PostgreSQL single-user backend for libFuzzer harnesses.
 *
 * pgfz_init() starts a standalone backend (as `postgres --single` would) on a private copy of the
 * template data directory that mayhem/build.sh prepared (pg_repack installed, fixture tables in
 * schema fz), connected to database "postgres" as the superuser "postgres".
 *
 * pgfz_run() runs one callback inside a transaction that is ALWAYS rolled back, with SPI connected,
 * so each input sees the same database: nothing an input does survives it. SQL errors (ereport
 * ERROR) are PostgreSQL's normal outcome for bad input; they are caught with PostgreSQL's own
 * PG_TRY/PG_CATCH and discarded, exactly as the backend's main loop does. A crash in the server or
 * in pg_repack is not caught.
 */
#ifndef PGFZ_H
#define PGFZ_H
#include <stddef.h>
#include <stdint.h>

void pgfz_init(int *argc, char ***argv);
/* returns 1 if fn completed, 0 if it raised an SQL error */
int pgfz_run(void (*fn)(void *), void *arg);
#endif
