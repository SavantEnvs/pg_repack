/*
 * fuzz_functions - pg_repack's C functions (lib/repack.c) called through SQL with fuzzed arguments.
 *
 * The input is a little program: each step takes one byte choosing an operation, then its
 * arguments. An OID argument is one byte: values below 0x80 pick one of the fixture's relation
 * OIDs (tables, indexes, toast tables, pg_repack's log/table/type objects, catalogs), 0x80..0xfe
 * take the next 4 input bytes as a raw OID, and 0xff gives InvalidOid. Integers are 4 bytes and
 * strings are a length byte plus that many bytes. All arguments are passed as SPI parameters, never
 * spliced into SQL text. The operations are the extension's C entry points (get_order_by,
 * repack_indexdef, repack_swap, repack_drop, repack_index_swap, disable_autovacuum,
 * get_table_and_inheritors, repack_apply/copy_data with pg_repack's own SQL for fz.t) and DML on
 * fz.t, which fires the C trigger repack_trigger into the log table. Steps that raise an SQL error
 * end the input. Everything runs in a transaction that is rolled back (pgfz.h).
 */
#include "postgres.h"

#include "catalog/pg_type_d.h"
#include "executor/spi.h"
#include "mb/pg_wchar.h"
#include "utils/builtins.h"
#include "utils/memutils.h"

#include "pgfz.h"

#define MAX_STEPS 16
#define MAX_OIDS 128

static Oid	fixture_oids[MAX_OIDS];
static int	n_fixture_oids;

/* pg_repack's own SQL for fz.t, read from the repack.tables view at startup */
static char *sql_peek, *sql_insert, *sql_delete, *sql_update, *sql_pop, *copy_data;

typedef struct Reader
{
	const uint8_t *p;
	size_t		left;
} Reader;

static bool
rd_bytes(Reader *r, void *dst, size_t n)
{
	if (r->left < n)
		return false;
	memcpy(dst, r->p, n);
	r->p += n;
	r->left -= n;
	return true;
}

static bool
rd_u8(Reader *r, uint8_t *v)
{
	return rd_bytes(r, v, 1);
}

static bool
rd_i32(Reader *r, int32 *v)
{
	return rd_bytes(r, v, 4);
}

static bool
rd_oid(Reader *r, Datum *d)
{
	uint8_t		b;
	uint32		raw;

	if (!rd_u8(r, &b))
		return false;
	if (b < 0x80)
	{
		*d = ObjectIdGetDatum(n_fixture_oids ? fixture_oids[b % n_fixture_oids] : InvalidOid);
		return true;
	}
	if (b == 0xff)
	{
		*d = ObjectIdGetDatum(InvalidOid);
		return true;
	}
	if (!rd_bytes(r, &raw, 4))
		return false;
	*d = ObjectIdGetDatum((Oid) raw);
	return true;
}

/* a text/name argument; NUL bytes end the string, as they would in any SQL client */
static bool
rd_str(Reader *r, char *buf, size_t bufsz)
{
	uint8_t		len;

	if (!rd_u8(r, &len) || len >= bufsz || !rd_bytes(r, buf, len))
		return false;
	buf[len] = '\0';
	/* a client's parameter text is verified against the database encoding on arrival; SPI is not */
	return pg_verifymbstr(buf, strlen(buf), true);
}

static void
call(const char *sql, int nargs, Oid *types, Datum *values)
{
	SPI_execute_with_args(sql, nargs, types, values, NULL, false, 0);
}

static void
run_input(void *arg)
{
	Reader	   *r = arg;
	int			step;

	for (step = 0; step < MAX_STEPS; step++)
	{
		uint8_t		op;
		Datum		v[7];
		int32		i32;
		char		s1[256];
		Oid			t_oo[2] = {OIDOID, OIDOID};
		Oid			t_o[1] = {OIDOID};

		if (!rd_u8(r, &op))
			return;
		switch (op % 13)
		{
			case 0:
				if (!rd_oid(r, &v[0]) || !rd_oid(r, &v[1]))
					return;
				call("SELECT repack.get_order_by($1, $2)", 2, t_oo, v);
				break;
			case 1:
				{
					Oid			t[4] = {OIDOID, OIDOID, NAMEOID, BOOLOID};
					uint8_t		b;

					if (!rd_oid(r, &v[0]) || !rd_oid(r, &v[1]) || !rd_u8(r, &b))
						return;
					if (b & 1)
					{
						if (!rd_str(r, s1, NAMEDATALEN))
							return;
						v[2] = CStringGetDatum(s1);
						v[3] = BoolGetDatum((b & 2) != 0);
						call("SELECT repack.repack_indexdef($1, $2, $3, $4)", 4, t, v);
					}
					else
					{
						v[2] = BoolGetDatum((b & 2) != 0);
						t[2] = BOOLOID;
						call("SELECT repack.repack_indexdef($1, $2, NULL, $3)", 3, t, v);
					}
				}
				break;
			case 2:
				if (!rd_oid(r, &v[0]))
					return;
				call("SELECT repack.repack_swap($1)", 1, t_o, v);
				break;
			case 3:
				{
					Oid			t[2] = {OIDOID, INT4OID};

					if (!rd_oid(r, &v[0]) || !rd_i32(r, &i32))
						return;
					v[1] = Int32GetDatum(i32);
					call("SELECT repack.repack_drop($1, $2)", 2, t, v);
				}
				break;
			case 4:
				if (!rd_oid(r, &v[0]))
					return;
				call("SELECT repack.repack_index_swap($1)", 1, t_o, v);
				break;
			case 5:
				if (!rd_oid(r, &v[0]))
					return;
				call("SELECT repack.disable_autovacuum($1::regclass)", 1, t_o, v);
				break;
			case 6:
				if (!rd_oid(r, &v[0]))
					return;
				call("SELECT repack.get_table_and_inheritors($1::regclass)", 1, t_o, v);
				break;
			case 7:
				{
					/* repack_apply(sql_peek, sql_insert, sql_delete, sql_update, sql_pop, count, relid) */
					Oid			t[7] = {CSTRINGOID, CSTRINGOID, CSTRINGOID, CSTRINGOID, CSTRINGOID,
					INT4OID, OIDOID};

					if (sql_peek == NULL || !rd_i32(r, &i32) || !rd_oid(r, &v[6]))
						return;
					v[0] = CStringGetDatum(sql_peek);
					v[1] = CStringGetDatum(sql_insert);
					v[2] = CStringGetDatum(sql_delete);
					v[3] = CStringGetDatum(sql_update);
					v[4] = CStringGetDatum(sql_pop);
					v[5] = Int32GetDatum(i32);
					call("SELECT repack.repack_apply($1, $2, $3, $4, $5, $6, $7)", 7, t, v);
				}
				break;
			case 8:
				{
					Oid			t[2] = {OIDOID, TEXTOID};

					if (copy_data == NULL || !rd_oid(r, &v[0]))
						return;
					v[1] = PointerGetDatum(cstring_to_text(copy_data));
					call("SELECT repack.copy_data($1, $2)", 2, t, v);
				}
				break;
			case 9:
				{
					Oid			t[3] = {INT4OID, TEXTOID, INT4OID};
					int32		c;

					if (!rd_i32(r, &i32) || !rd_str(r, s1, sizeof(s1)) || !rd_i32(r, &c))
						return;
					v[0] = Int32GetDatum(i32);
					v[1] = PointerGetDatum(cstring_to_text(s1));
					v[2] = Int32GetDatum(c);
					call("INSERT INTO fz.t (a, b, c) VALUES ($1, $2, $3)", 3, t, v);
				}
				break;
			case 10:
				{
					Oid			t[3] = {INT4OID, TEXTOID, INT4OID};
					int32		na;

					if (!rd_i32(r, &i32) || !rd_str(r, s1, sizeof(s1)) || !rd_i32(r, &na))
						return;
					v[0] = Int32GetDatum(i32);
					v[1] = PointerGetDatum(cstring_to_text(s1));
					v[2] = Int32GetDatum(na);
					call("UPDATE fz.t SET b = $2, a = $3 WHERE a = $1", 3, t, v);
				}
				break;
			case 11:
				{
					Oid			t[1] = {INT4OID};

					if (!rd_i32(r, &i32))
						return;
					v[0] = Int32GetDatum(i32);
					call("DELETE FROM fz.t WHERE a = $1", 1, t, v);
				}
				break;
			case 12:
				{
					Oid			t[2] = {OIDOID, TEXTOID};

					if (!rd_oid(r, &v[0]) || !rd_str(r, s1, sizeof(s1)))
						return;
					v[1] = PointerGetDatum(cstring_to_text(s1));
					call("SELECT repack.get_assign($1, $2), repack.get_compare_pkey($1, $2), "
						 "repack.get_drop_columns($1, $2), repack.get_storage_param($1), "
						 "repack.get_alter_col_storage($1), repack.get_columns_for_create_as($1), "
						 "repack.get_index_columns($1), repack.get_create_index_type($1, 'repack.pk_fz')",
						 2, t, v);
				}
				break;
		}
	}
}

static char *
dup_col(int col)
{
	char	   *v = SPI_getvalue(SPI_tuptable->vals[0], SPI_tuptable->tupdesc, col);

	return v ? MemoryContextStrdup(TopMemoryContext, v) : NULL;
}

static void
load_fixture(void *arg)
{
	uint64		i;

	if (SPI_execute("SELECT c.oid FROM pg_catalog.pg_class c "
					"WHERE c.relnamespace IN ('fz'::regnamespace, 'repack'::regnamespace) "
					"   OR c.oid IN ('pg_class'::regclass, 'pg_index'::regclass, 'pg_attribute'::regclass) "
					"ORDER BY c.oid LIMIT 128", true, 0) == SPI_OK_SELECT)
	{
		for (i = 0; i < SPI_processed && n_fixture_oids < MAX_OIDS; i++)
		{
			bool		isnull;
			Datum		d = SPI_getbinval(SPI_tuptable->vals[i], SPI_tuptable->tupdesc, 1, &isnull);

			if (!isnull)
				fixture_oids[n_fixture_oids++] = DatumGetObjectId(d);
		}
	}
	if (SPI_execute("SELECT sql_peek, sql_insert, sql_delete, sql_update, sql_pop, copy_data "
					"FROM repack.tables WHERE relid = 'fz.t'::regclass", true, 0) == SPI_OK_SELECT &&
		SPI_processed == 1)
	{
		sql_peek = dup_col(1);
		sql_insert = dup_col(2);
		sql_delete = dup_col(3);
		sql_update = dup_col(4);
		sql_pop = dup_col(5);
		copy_data = dup_col(6);
	}
}

int
LLVMFuzzerInitialize(int *argc, char ***argv)
{
	pgfz_init(argc, argv);
	if (!pgfz_run(load_fixture, NULL) || n_fixture_oids == 0 || sql_peek == NULL)
	{
		fprintf(stderr, "fuzz_functions: fixture not found in the template data directory (%d oids, log SQL %s)\n", n_fixture_oids, sql_peek ? "found" : "missing");
		abort();
	}
	return 0;
}

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	Reader		r = {data, size};

	pgfz_run(run_input, &r);
	return 0;
}
