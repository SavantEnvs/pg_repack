/*
 * fuzz_indexdef - pg_repack's index-definition handling, through its SQL interface.
 *
 * The input is the tail of a CREATE INDEX statement on the fixture table fz.t:
 *     CREATE INDEX fz_idx ON fz.t <input>
 * e.g. "USING btree (b DESC NULLS LAST, lower(d) COLLATE \"C\") INCLUDE (c) WHERE a > 0".
 * If PostgreSQL accepts it, the harness calls the pg_repack functions that re-parse the index's
 * pg_get_indexdef() text (lib/repack.c parse_indexdef/skip_* via repack_indexdef and
 * repack_get_order_by), as the pg_repack client does for every index of a table it repacks.
 * Everything runs in a transaction that is rolled back (pgfz.h).
 */
#include "postgres.h"

#include "executor/spi.h"
#include "mb/pg_wchar.h"
#include "nodes/parsenodes.h"
#include "tcop/tcopprot.h"

#include "pgfz.h"

static const char *const queries[] = {
	"SELECT repack.repack_indexdef('fz.fz_idx'::regclass, 'fz.t'::regclass, NULL, false)",
	"SELECT repack.repack_indexdef('fz.fz_idx'::regclass, 'fz.t'::regclass, 'pg_default', true)",
	"SELECT repack.get_order_by('fz.fz_idx'::regclass, 'fz.t'::regclass)",
	"SELECT repack.get_create_index_type('fz.fz_idx'::regclass, 'repack.pk_fz')",
};

static void
run_input(void *arg)
{
	const char *sql = arg;
	List	   *parsed;
	RawStmt    *raw;
	int			i;

	/* exactly one CREATE INDEX statement: the input cannot append other commands */
	parsed = pg_parse_query(sql);
	if (list_length(parsed) != 1)
		elog(ERROR, "pgfz: not a single statement");
	raw = linitial_node(RawStmt, parsed);
	if (!IsA(raw->stmt, IndexStmt))
		elog(ERROR, "pgfz: not CREATE INDEX");

	if (SPI_execute(sql, false, 0) != SPI_OK_UTILITY)
		elog(ERROR, "pgfz: CREATE INDEX failed");
	for (i = 0; i < lengthof(queries); i++)
		SPI_execute(queries[i], true, 0);
}

int
LLVMFuzzerInitialize(int *argc, char ***argv)
{
	pgfz_init(argc, argv);
	return 0;
}

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static const char prefix[] = "CREATE INDEX fz_idx ON fz.t ";
	char	   *sql;

	/* SQL text cannot contain NUL bytes; such an input is not a statement */
	if (memchr(data, 0, size) != NULL)
		return -1;
	/*
	 * A client's query text is checked against the database encoding when it arrives
	 * (pq_getmsgstring -> pg_client_to_server); SPI skips that, so do the same check here.
	 */
	if (!pg_verifymbstr((const char *) data, size, true))
		return -1;
	sql = malloc(sizeof(prefix) + size);
	memcpy(sql, prefix, sizeof(prefix) - 1);
	memcpy(sql + sizeof(prefix) - 1, data, size);
	sql[sizeof(prefix) - 1 + size] = '\0';
	pgfz_run(run_input, sql);
	free(sql);
	return 0;
}
