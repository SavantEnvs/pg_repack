# Appended to PostgreSQL's src/backend/Makefile by mayhem/Dockerfile: prints the absolute paths of the
# objects the `postgres` executable links, so they can be archived for the in-process harnesses.
print-backend-objs:
	@for f in $(call expand_subsys,$(OBJS)); do realpath "$$f"; done
