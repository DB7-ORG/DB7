#!/usr/bin/env python3
"""Adds the generated tests to plan_corpus.inc. Needs no Postgres: the answers are already in
plan_generated_answers.inc.

    python3 tests/plan_interpreter/add_generated_tests.py

Running it again changes nothing. gen_plan_corpus.py does the same and more, but needs Postgres.
"""
import pathlib
import re
import sys

HERE = pathlib.Path(__file__).resolve().parent
TABLES, CASES = "const TableCase kPlanTables[] = {", "const PlanCase kPlanCases[] = {"
GENERATED = re.compile(r'\{"[gr]\d+", ')


def tables(lines):
    """The lines with the tables and their rows."""
    start = lines.index(TABLES)
    return [line for line in lines[start:lines.index("};", start)] if line.startswith("{")]


def main():
    corpus = HERE / "plan_corpus.inc"
    old = corpus.read_text().splitlines()
    new = (HERE / "plan_generated_answers.inc").read_text().splitlines()
    if TABLES not in old or CASES not in old:
        sys.exit("plan_corpus.inc doesn't look as expected, so nothing was changed")
    if tables(old) != tables(new):
        sys.exit("The tables in plan_corpus.inc are not the ones that the answers were made with,\n"
                 "so the answers would be wrong. Nothing was changed.")

    tests = [line for line in new if GENERATED.match(line)]
    kept = [line for line in old if not GENERATED.match(line)]
    # after the tests of plan_queries.sql and before the ones of binder_corpus.inc
    at = kept.index("};", kept.index(CASES))
    for i in range(kept.index(CASES), at):
        if kept[i].startswith('{"corpus'):
            at = i
            break
    corpus.write_text("\n".join(kept[:at] + tests + kept[at:]) + "\n")
    count = sum(line.startswith("{") for line in kept) - len(tables(old))
    print(f"plan_corpus.inc: kept your {count} tests and added {len(tests)}")


if __name__ == "__main__":
    main()
