/*
 * pgfz.c - see pgfz.h. Mirrors PostgresSingleUserMain()/PostgresMain() (src/backend/tcop/postgres.c,
 * PostgreSQL 17) up to the query loop, which is replaced by pgfz_run().
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <ftw.h>
#include "postgres.h"

#include <ftw.h>
#include <locale.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "access/xact.h"
#include "access/xlog.h"
#include "executor/spi.h"
#include "fmgr.h"
#include "libpq/pqsignal.h"
#include "miscadmin.h"
#include "postmaster/postmaster.h"
#include "storage/ipc.h"
#include "storage/proc.h"
#include "tcop/tcopprot.h"
#include "utils/guc.h"
#include "utils/memutils.h"
#include "utils/snapmgr.h"
#include "utils/timeout.h"
#include "utils/timestamp.h"

#include "pgfz.h"

/* defined by src/backend/main/main.c, which the harness replaces */
const char *progname;

static char copy_src[MAXPGPATH];
static char copy_dst[MAXPGPATH];

static int
copy_one(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
	char		dst[MAXPGPATH * 2];
	FILE	   *in, *out;
	char		buf[65536];
	size_t		n;

	snprintf(dst, sizeof(dst), "%s%s", copy_dst, path + strlen(copy_src));
	if (flag == FTW_D)
		return (mkdir(dst, 0700) == 0 || ftw->level == 0) ? 0 : -1;
	if (flag != FTW_F)
		return 0;
	if ((in = fopen(path, "rb")) == NULL || (out = fopen(dst, "wb")) == NULL)
		return -1;
	while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
		if (fwrite(buf, 1, n, out) != n)
			return -1;
	fclose(in);
	if (fclose(out) != 0)
		return -1;
	return chmod(dst, 0600);
}

static int
rm_one(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
	return remove(path);
}

static void
remove_datadir(void)
{
	if (copy_dst[0])
		nftw(copy_dst, rm_one, 32, FTW_DEPTH | FTW_PHYS);
}

/*
 * The backend chdir()s into its data directory, so make libFuzzer's (or the standalone driver's)
 * relative file/corpus arguments absolute first.
 */
static void
absolutize_args(int *argc, char ***argv)
{
	char		cwd[MAXPGPATH];
	char	  **nargv;
	int			i, n = 0;

	if (getcwd(cwd, sizeof(cwd)) == NULL)
		return;
	nargv = calloc(*argc + 2, sizeof(char *));
	for (i = 0; i < *argc; i++)
	{
		char	   *a = (*argv)[i];

		if (i > 0 && a[0] != '-' && a[0] != '/' && access(a, F_OK) == 0)
		{
			char	   *abs = malloc(strlen(cwd) + strlen(a) + 2);

			sprintf(abs, "%s/%s", cwd, a);
			a = abs;
		}
		nargv[n++] = a;
	}
	nargv[n] = NULL;
	*argc = n;
	*argv = nargv;
}

void
pgfz_init(int *argc, char ***argv)
{
	const char *tmp = getenv("TMPDIR");
	char		bindir[MAXPGPATH];
	/*
	 * checkDataDir() sets umask 077 for the backend. Restore the caller's umask at the end, or
	 * every corpus and crash file libFuzzer writes is 0600 and unreadable to Mayhem (its runs then
	 * fail with "An internal error occurred" before the first input).
	 */
	mode_t		saved_umask = umask(022);

	umask(saved_umask);

	absolutize_args(argc, argv);

	progname = "postgres";
	MyProcPid = getpid();	/* as main() does */
	MemoryContextInit();
	setlocale(LC_ALL, "C");

	InitStandaloneProcess((*argv)[0]);	/* sets my_exec_path */

	/* template data directory: <prefix>/bin/<harness> -> <prefix>/../datadir */
	strlcpy(bindir, my_exec_path, sizeof(bindir));
	get_parent_directory(bindir);
	snprintf(copy_src, sizeof(copy_src), "%s/../../datadir", bindir);
	snprintf(copy_dst, sizeof(copy_dst), "%s/pgfz-XXXXXX", tmp && tmp[0] ? tmp : "/tmp");
	if (mkdtemp(copy_dst) == NULL || nftw(copy_src, copy_one, 32, FTW_PHYS) != 0)
	{
		fprintf(stderr, "pgfz: cannot copy template data directory %s to %s\n", copy_src, copy_dst);
		abort();
	}
	atexit(remove_datadir);

	InitializeGUCOptions();
	if (!SelectConfigFiles(copy_dst, progname))
		abort();
	checkDataDir();
	ChangeToDataDir();
	CreateDataDirLockFile(false);
	LocalProcessControlFile(false);
	process_shared_preload_libraries();
	InitializeMaxBackends();
	process_shmem_requests();
	InitializeShmemGUCs();
	InitializeWalConsistencyChecking();
	CreateSharedMemoryAndSemaphores();
	PgStartTime = GetCurrentTimestamp();
	InitProcess();

	/* PostgresMain() */
	SetProcessingMode(InitProcessing);
	pqsignal(SIGPIPE, SIG_IGN);
	pqsignal(SIGUSR1, procsignal_sigusr1_handler);
	pqsignal(SIGUSR2, SIG_IGN);
	BaseInit();
	sigprocmask(SIG_SETMASK, &UnBlockSig, NULL);
	InitPostgres("postgres", InvalidOid, "postgres", InvalidOid, 0, NULL);
	SetProcessingMode(NormalProcessing);
	MemoryContextSwitchTo(TopMemoryContext);
	/*
	 * Load pg_repack.so now, as `shared_preload_libraries` would, so its coverage counters are
	 * registered before fuzzing starts (and it is not first loaded by some later input).
	 */
	load_file("$libdir/pg_repack", false);
	/* inputs raise NOTICEs/WARNINGs by the thousand; FATAL and PANIC are still reported */
	if (!getenv("PGFZ_VERBOSE"))
		SetConfigOption("log_min_messages", "fatal", PGC_SUSET, PGC_S_OVERRIDE);
	umask(saved_umask);
}

int
pgfz_run(void (*fn) (void *), void *arg)
{
	volatile int ok = 1;

	StartTransactionCommand();
	PG_TRY();
	{
		PushActiveSnapshot(GetTransactionSnapshot());
		if (SPI_connect() != SPI_OK_CONNECT)
			elog(ERROR, "SPI_connect failed");
		fn(arg);
		SPI_finish();
	}
	PG_CATCH();
	{
		/* what PostgresMain() does when a query fails, minus reporting the error */
		HOLD_INTERRUPTS();
		disable_all_timeouts(false);
		QueryCancelPending = false;
		error_context_stack = NULL;
		if (getenv("PGFZ_VERBOSE"))
			EmitErrorReport();
		AbortCurrentTransaction();
		MemoryContextSwitchTo(TopMemoryContext);
		FlushErrorState();
		RESUME_INTERRUPTS();
		ok = 0;
	}
	PG_END_TRY();
	if (ok)
		AbortCurrentTransaction();	/* never keep what an input did */
	MemoryContextSwitchTo(TopMemoryContext);
	return ok;
}
