/*
 * cli_argv - pg_repack's command line (bin/pg_repack.c main -> pgut_getopt, option parsing and
 * validation in bin/pgut/pgut-fe.c and bin/pgut/pgut.c), driven from a file.
 *
 * Usage: cli_argv <file>. Each line of the file (NUL bytes also split) is one argument after
 * "pg_repack". The PG* environment variables pg_repack reads are cleared, and the arguments
 *     -w -h <nonexistent socket dir> -p 1
 * are appended (later options win), so every run stops at the first connection attempt instead of
 * reaching a server or prompting for a password. pg_repack exits through exit() on bad options and
 * on the connection failure, which is why this is a file-input (AFL) target and not libFuzzer.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ARGS 64

int pg_repack_main(int argc, char *argv[]);

int
main(int argc, char **argv)
{
	static const char *const pgenv[] = {"PGHOST", "PGHOSTADDR", "PGPORT", "PGDATABASE", "PGUSER",
		"PGPASSWORD", "PGPASSFILE", "PGSERVICE", "PGSERVICEFILE", "PGOPTIONS", "PGCONNECT_TIMEOUT",
	"PGSSLMODE", "PGAPPNAME", NULL};
	char	   *buf, *p, *end;
	char	   *args[MAX_ARGS + 8];
	long		len;
	int			n = 0, i;
	FILE	   *f;

	if (argc != 2)
	{
		fprintf(stderr, "usage: %s <file>\n", argv[0]);
		return 2;
	}
	if ((f = fopen(argv[1], "rb")) == NULL)
		return 2;
	fseek(f, 0, SEEK_END);
	len = ftell(f);
	fseek(f, 0, SEEK_SET);
	buf = malloc(len + 1);
	if (fread(buf, 1, len, f) != (size_t) len)
		return 2;
	fclose(f);
	buf[len] = '\0';

	for (i = 0; pgenv[i]; i++)
		unsetenv(pgenv[i]);

	args[n++] = argv[0];		/* pg_repack locates itself from argv[0] */
	p = buf;
	end = buf + len;
	while (p < end && n < MAX_ARGS)
	{
		char	   *q = p;

		while (q < end && *q != '\n' && *q != '\0')
			q++;
		*q = '\0';
		args[n++] = p;
		p = q + 1;
	}
	args[n++] = "-w";
	args[n++] = "-h";
	args[n++] = "/nonexistent/pg_repack-fuzz";
	args[n++] = "-p";
	args[n++] = "1";
	args[n] = NULL;
	return pg_repack_main(n, args);
}
