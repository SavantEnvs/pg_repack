CREATE EXTENSION pg_repack
CREATE SCHEMA fz
CREATE TABLE fz.t (a int PRIMARY KEY, b text, c int, d text COLLATE "C", "Quoted ""Col""" text, e int[], f tsvector, g point, h jsonb)
CREATE INDEX t_b_idx ON fz.t (b DESC NULLS LAST, a)
CREATE INDEX t_expr_idx ON fz.t (lower(b) text_pattern_ops) WHERE c > 0
CREATE UNIQUE INDEX t_c_d_idx ON fz.t (c, d COLLATE "C" DESC) INCLUDE (b)
CREATE INDEX t_e_idx ON fz.t USING gin (e)
CREATE INDEX t_g_idx ON fz.t USING gist (g)
CREATE TABLE fz.child () INHERITS (fz.t)
CREATE TABLE fz.nopk (x int, y text)
CREATE TABLE fz."Weird ""Name""" (id bigint PRIMARY KEY, v text)
SELECT repack.create_index_type('fz.t_pkey'::regclass, 'fz.t'::regclass)
SELECT repack.create_log_table('fz.t'::regclass)
SELECT repack.create_table('fz.t'::regclass, 'pg_default')
DO $$ BEGIN EXECUTE repack.get_create_trigger('fz.t'::regclass, 'fz.t_pkey'::regclass); EXECUTE repack.get_enable_trigger('fz.t'::regclass); END $$
INSERT INTO fz.t (a, b, c, d) SELECT i, 'row' || i, i % 7, md5(i::text) FROM generate_series(1, 50) i
UPDATE fz.t SET b = b || 'x' WHERE a % 5 = 0
DELETE FROM fz.t WHERE a % 11 = 0
