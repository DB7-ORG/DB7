#!/usr/bin/env python3
"""Asks Postgres for the answers that plan_test.cpp expects.

Reads plan_tables.sql, plan_queries.sql and the valid queries of binder_corpus.inc, and writes
plan_corpus.inc. Run it after changing one of them:

    python3 tests/plan_interpreter/gen_plan_corpus.py

Needs psql and a running Postgres. Which one is up to the usual variables (PGHOST, PGUSER,
PGDATABASE, ...). Everything happens in a transaction that is rolled back, so nothing stays behind.
"""
import ast
import pathlib
import re
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
MARK = "@@plan_corpus@@"
# Postgres can't run these FULL JOINs, but the queries are valid, so there is no answer to test.
NO_ANSWER = "FULL JOIN is only supported with"


def read_queries():
    queries = []
    for line in (HERE / "plan_queries.sql").read_text().splitlines():
        line = line.strip().rstrip(";")
        if line and not line.startswith("--"):
            queries.append(line)
    own = len(queries)
    case = re.compile(r'\{"q\d+", ("(?:[^"\\]|\\.)*"), (nullptr|")')
    for line in (HERE.parent / "binder_corpus.inc").read_text().splitlines():
        match = case.match(line)
        if match and match[2] != "nullptr":
            queries.append(ast.literal_eval(match[1]))
    return queries, own


def copy(query):
    # COPY prints NULL as \N and escapes tabs and newlines, so a row is always one line.
    # The newline keeps a comment at the end of the query from hiding the bracket.
    return f"COPY ({query}\n) TO STDOUT;"


def run(tables_sql, table_names, queries, row_order=None, setting=None):
    """Returns the column names and types of the tables, and one (error message, rows) per COPY.

    row_order stores the rows of the tables in another order, and setting makes Postgres run the
    queries in another way. Neither may change an answer, unless more than one is right.
    """
    script = [
        "\\set ON_ERROR_ROLLBACK on",
        "\\pset format unaligned",
        "\\pset tuples_only on",
        "BEGIN;",
        "CREATE SCHEMA main;",
        "SET LOCAL search_path = main;",
        tables_sql,
    ]
    if setting:
        script.append(f"SET LOCAL {setting};")
    if row_order:
        for table in table_names:
            script += [f"CREATE TEMP TABLE old ON COMMIT DROP AS SELECT * FROM {table};",
                       f"TRUNCATE {table};",
                       f"INSERT INTO {table} SELECT * FROM old ORDER BY {row_order};",
                       "DROP TABLE old;"]
    for table in table_names:
        script += [
            f"\\echo {MARK} columns",
            "SELECT attname || ' ' || format_type(atttypid, NULL) FROM pg_attribute "
            f"WHERE attrelid = '{table}'::regclass AND attnum > 0 ORDER BY attnum;",
        ]
    for query in [f"SELECT * FROM {table}" for table in table_names] + queries:
        # \\warn marks where a query starts in the error output
        script += [f"\\echo {MARK} query", f"\\warn {MARK}", copy(query), f"\\echo {MARK} end"]
    script.append("ROLLBACK;")

    result = subprocess.run(["psql", "-X", "-q"], input="\n".join(script), text=True,
                            capture_output=True)
    if MARK not in result.stdout:
        sys.exit("psql failed:\n" + result.stderr)

    columns, answers, rows = [], [], None
    for line in result.stdout.splitlines():
        if line == f"{MARK} columns":
            rows = []
            columns.append(rows)
        elif line == f"{MARK} query":
            rows = []
        elif line == f"{MARK} end":
            answers.append(rows)
            rows = None
        elif rows is not None:
            rows.append(line)
    errors = []
    for part in result.stderr.split(MARK)[1:]:
        match = re.search(r"ERROR:\s*(.*)", part)
        errors.append(match[1] if match else None)
    if not len(answers) == len(errors) == len(table_names) + len(queries):
        sys.exit("can't match the answers to the queries:\n" + result.stderr)
    return columns, list(zip(errors, answers))


def has_order_by(query):
    """Whether the query itself has an ORDER BY, not only a subquery in it."""
    query = re.sub(r"'(?:[^']|'')*'", "''", query)
    while True:
        shorter = re.sub(r"\([^()]*\)", "", query)
        if shorter == query:
            return re.search(r"\border\s+by\b", query, re.IGNORECASE) is not None
        query = shorter


def c_string(text):
    text = text.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\t", "\\t")
    return f'"{text}"'


def main():
    tables_sql = (HERE / "plan_tables.sql").read_text()
    table_names = re.findall(r"CREATE TABLE (\w+)", tables_sql)
    queries, own = read_queries()
    columns, answers = run(tables_sql, table_names, queries)
    others = [run(tables_sql, table_names, queries, row_order, setting)[1]
              for row_order, setting in (("ctid DESC", "enable_hashagg = off"),
                                         ("md5(ctid::text)", "enable_sort = off"),
                                         ("md5(ctid::text) DESC", None))]

    out = [
        "// Made by gen_plan_corpus.py from the answers of a real Postgres. Don't edit.",
        "//",
        "// Rows are separated by \\n and columns by \\t. NULL is \\N, as in Postgres's COPY.",
        "// clang-format off",
        "",
        "const TableCase kPlanTables[] = {",
        "// {name, columns with their types, rows}",
    ]
    for name, cols, (_, rows) in zip(table_names, columns, answers):
        out.append(f"{{{c_string(name)}, {c_string(chr(10).join(cols))}, "
                   f"{c_string(chr(10).join(rows))}, {len(rows)}}},")
    out += ["};", "", "const PlanCase kPlanCases[] = {",
            "// {name, sql, rows, number of rows, whether their order matters}, or",
            "// {name, sql, nullptr, 0, false, error message}"]
    counts = {"rows": 0, "error": 0, "left out": 0, "with any order": 0, "in order": 0}
    first = len(table_names)
    for i, sql in enumerate(queries):
        error, rows = answers[first + i]
        other_answers = [other[first + i] for other in others]
        name = f"p{i + 1:03}" if i < own else f"corpus{i - own + 1:04}"
        if error and NO_ANSWER in error:
            counts["left out"] += 1
        elif any(bool(error) != bool(other_error) or
                 (not error and sorted(rows) != sorted(other_rows))
                 for other_error, other_rows in other_answers):
            # like LIMIT without ORDER BY: more than one answer is right
            counts["with any order"] += 1
            if i < own:
                print(f"left out, the answer depends on the order of the rows: {sql}")
        elif error:
            counts["error"] += 1
            out.append(f'{{"{name}", {c_string(sql)}, nullptr, 0, false, {c_string(error)}}},')
        else:
            counts["rows"] += 1
            # With equal sort keys, more than one order is right. Then the runs differ.
            in_order = has_order_by(sql) and all(rows == other_rows for _, other_rows in other_answers)
            counts["in order"] += in_order
            out.append(f'{{"{name}", {c_string(sql)}, {c_string(chr(10).join(rows))}, {len(rows)}, '
                       f'{"true" if in_order else "false"}}},')
    out += ["};", "// clang-format on", ""]
    (HERE / "plan_corpus.inc").write_text("\n".join(out))
    print(f"{len(queries)} queries: " + ", ".join(f"{n} {what}" for what, n in counts.items()))


if __name__ == "__main__":
    main()
