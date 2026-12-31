#!/usr/bin/env python3
"""Makes valid queries that test the plan builder in every combination.

    python3 tests/plan_interpreter/gen_plan_queries.py [number of random queries] [seed]

Run gen_plan_corpus.py afterwards to get the answers. Like that script, it needs psql and a running
Postgres. A query is only kept if Postgres can run it, always gives the same answer, and returns few
rows. The same arguments always make the same file.

It writes two files:
  - plan_generated.sql: lists that are combined with each other, like every subquery in every place
    over every FROM
  - plan_random.sql: random queries, which mix everything and nest deeper
"""
import itertools
import pathlib
import random
import re
import sys

from gen_plan_corpus import run

HERE = pathlib.Path(__file__).resolve().parent
MAX_ROWS = 60  # more rows make plan_corpus.inc big without testing more

# ==================================================================================================
# SUBQUERIES IN EVERY PLACE
#
# {k} and {v} are numbers from the outer query, and {b} is a boolean. All of them can be NULL.
# ==================================================================================================

# Subqueries that return one value. They never return more than one row, for any outer row: whether
# that is an error can depend on what the plan evaluates first. "errors" below tests it separately.
SCALARS = {
    "no FROM": [
        "(SELECT 3)",
        "(SELECT {k})",
        "(SELECT {v} + 1)",
        "(SELECT 5 WHERE {k} > 2)",
        "(SELECT (SELECT {k}))",
        "(SELECT COALESCE({v}, 0) WHERE {b})",
    ],
    "not correlated": [
        "(SELECT max(i.total) FROM orders i)",
        "(SELECT count(*) FROM no_rows i)",
        "(SELECT max(i.x) FROM no_rows i)",
        "(SELECT i.x FROM no_rows i)",
        "(SELECT i.id FROM customer i ORDER BY i.id DESC LIMIT 1)",
    ],
    "count": [
        "(SELECT count(*) FROM orders i WHERE i.user_id = {k})",
        "(SELECT count(i.total) FROM orders i WHERE i.user_id = {k})",
        "(SELECT count(DISTINCT i.total) FROM orders i WHERE i.user_id = {k})",
        "(SELECT count(*) + 1 FROM orders i WHERE i.user_id = {k})",
        "(SELECT count(*) FROM orders i WHERE i.total = {v})",
        "(SELECT count(*) FROM no_rows i WHERE i.id = {k})",
        "(SELECT count(i.total + {k}) FROM orders i WHERE i.id < 4)",
    ],
    "other aggregates": [
        "(SELECT max(i.total) FROM orders i WHERE i.user_id = {k})",
        "(SELECT min(i.age) FROM users i WHERE i.age > {v})",
        "(SELECT sum(i.total) FROM orders i WHERE i.user_id = {k})",
        "(SELECT sum(i.total + {k}) FROM orders i WHERE i.user_id = {k})",
        "(SELECT COALESCE(sum(i.total), 0) FROM orders i WHERE i.user_id = {k})",
        "(SELECT max(i.total) + {v} FROM orders i)",
    ],
    "not only =": [
        "(SELECT count(*) FROM orders i WHERE i.total < {v})",
        "(SELECT count(*) FROM users i WHERE i.id <> {k})",
        "(SELECT count(*) FROM customer i WHERE i.age IS NOT DISTINCT FROM {v})",
        "(SELECT count(*) FROM customer i WHERE i.id = {k} OR i.age = {v})",
        "(SELECT max(i.id) FROM orders i WHERE i.user_id = {k} AND i.total > {v} - 15)",
        "(SELECT count(*) FROM users i WHERE {b})",
    ],
    "GROUP BY, HAVING, DISTINCT": [
        "(SELECT sum(i.total) FROM orders i WHERE i.user_id = {k} GROUP BY i.user_id)",
        "(SELECT count(*) FROM orders i WHERE i.user_id = {k} HAVING count(*) > 1)",
        "(SELECT count(*) FROM orders i WHERE i.user_id = {k} HAVING max(i.total) > {v} - 15)",
        "(SELECT count(*) FROM orders i GROUP BY i.user_id HAVING i.user_id = {k})",
        "(SELECT DISTINCT i.user_id FROM orders i WHERE i.user_id = {k})",
    ],
    "at most one row": [
        "(SELECT i.age FROM users i WHERE i.id = {k})",
        "(SELECT i.age + {v} FROM customer i WHERE i.id = {k})",
        "(SELECT i.total FROM orders i WHERE i.user_id = {k} ORDER BY i.id LIMIT 1)",
        "(SELECT i.id FROM orders i WHERE i.user_id = {k} ORDER BY i.total DESC, i.id LIMIT 1 OFFSET 1)",
        "(SELECT i.id FROM orders i ORDER BY i.id LIMIT 1 OFFSET {k})",
    ],
    "FROM with more in it": [
        "(SELECT count(*) FROM orders i JOIN customer j ON j.id = i.user_id WHERE i.user_id = {k})",
        "(SELECT count(j.id) FROM orders i LEFT JOIN customer j ON j.id = i.user_id AND j.age = {v} WHERE i.user_id = {k})",
        "(SELECT sum(j.s) FROM (SELECT i.user_id, sum(i.total) AS s FROM orders i GROUP BY i.user_id) j WHERE j.user_id = {k})",
        "(SELECT max(j.t) FROM (SELECT i.total AS t FROM orders i WHERE i.user_id = {k}) j)",
        "(SELECT count(*) FROM (SELECT DISTINCT i.total FROM orders i WHERE i.total >= {v}) j)",
        "(SELECT max(j.t) FROM users i, LATERAL (SELECT max(m.total) AS t FROM orders m WHERE m.user_id = i.id AND m.total < {v} + 5) j)",
        "(SELECT count(*) FROM (SELECT 1 FROM orders i WHERE i.user_id = {k} LIMIT 1) j)",
    ],
    "subqueries in it": [
        "(SELECT count(*) FROM orders i WHERE EXISTS (SELECT 1 FROM customer j WHERE j.id = i.user_id AND j.id = {k}))",
        "(SELECT count(*) FROM orders i WHERE i.user_id = {k} AND i.id = (SELECT max(j.id) FROM orders j WHERE j.user_id = i.user_id))",
        "(SELECT sum((SELECT count(*) FROM customer j WHERE j.id = i.user_id AND j.id = {k})) FROM orders i)",
        "(SELECT max((SELECT j.age FROM customer j WHERE j.id = {k})) FROM orders i WHERE i.total > 25)",
        "(SELECT count(*) FROM orders i WHERE i.user_id NOT IN (SELECT j.id FROM customer j WHERE j.id <> {k}))",
        "(SELECT (SELECT count(*) FROM orders j WHERE j.user_id = i.id AND j.user_id = {k}) FROM users i WHERE i.id = {k})",
    ],
}

# Subqueries that return true, false or NULL.
BOOLEANS = {
    "EXISTS": [
        "EXISTS (SELECT 1)",
        "EXISTS (SELECT 1 WHERE {b})",
        "EXISTS (SELECT 1 FROM no_rows i)",
        "EXISTS (SELECT 1 FROM orders i WHERE i.user_id = {k})",
        "EXISTS (SELECT NULL FROM orders i WHERE i.user_id = {k} AND i.total > 15)",
        "EXISTS (SELECT 1 FROM orders i WHERE i.total < {v})",
        "EXISTS (SELECT 1 FROM users i WHERE i.id <> {k} AND i.age = {v})",
        "EXISTS (SELECT count(*) FROM orders i WHERE i.user_id = {k})",
        "EXISTS (SELECT count(*) FROM orders i WHERE i.user_id = {k} HAVING count(*) > 1)",
        "EXISTS (SELECT i.total FROM orders i WHERE i.user_id = {k} GROUP BY i.total)",
        "EXISTS (SELECT 1 FROM orders i WHERE i.user_id = {k} ORDER BY i.id LIMIT 1 OFFSET 1)",
        "EXISTS (SELECT 1 FROM orders i WHERE i.user_id = {k} LIMIT 0)",
        "EXISTS (SELECT 1 FROM orders i LEFT JOIN customer j ON j.id = i.user_id WHERE i.user_id = {k} AND j.id IS NULL)",
        "EXISTS (SELECT 1 FROM orders i WHERE i.user_id = {k} AND EXISTS (SELECT 1 FROM customer j WHERE j.id = i.user_id AND j.age = {v}))",
        "EXISTS (SELECT 1 FROM orders i WHERE i.user_id = {k} AND NOT EXISTS (SELECT 1 FROM customer j WHERE j.id = i.user_id))",
        "EXISTS (SELECT 1 FROM (SELECT i.total FROM orders i WHERE i.user_id = {k}) j WHERE j.total > 15)",
    ],
    "NOT EXISTS": [
        "NOT EXISTS (SELECT 1 WHERE {b})",
        "NOT EXISTS (SELECT 1 FROM orders i WHERE i.user_id = {k})",
        "NOT EXISTS (SELECT 1 FROM orders i WHERE i.user_id = {k} AND i.total <> {v})",
        "NOT EXISTS (SELECT 1 FROM users i WHERE i.age > {v})",
        "NOT EXISTS (SELECT 1 FROM no_rows i WHERE i.id = {k})",
        "NOT EXISTS (SELECT 1 FROM orders i WHERE i.user_id = {k} AND NOT EXISTS (SELECT 1 FROM customer j WHERE j.id = i.user_id))",
    ],
    "IN": [
        "{k} IN (SELECT i.user_id FROM orders i)",
        "{k} IN (SELECT i.id FROM customer i)",
        "{v} IN (SELECT i.total FROM orders i WHERE i.user_id = {k})",
        "{v} IN (SELECT i.age FROM customer i WHERE i.age IS NOT NULL)",
        "{v} IN (SELECT i.x FROM no_rows i)",
        "{k} + 1 IN (SELECT i.id FROM customer i)",
        "NULL IN (SELECT i.id FROM customer i WHERE i.id = {k})",
        "3 IN (SELECT i.id + {k} FROM users i)",
        "{k} IN (SELECT max(i.user_id) FROM orders i GROUP BY i.total)",
        "{v} IN (SELECT max(i.total) FROM orders i WHERE i.user_id = {k})",
        "{k} IN (SELECT DISTINCT i.user_id FROM orders i WHERE i.total > 15)",
        "{k} IN (SELECT i.user_id FROM orders i ORDER BY i.id LIMIT 3)",
        "{k} IN (SELECT i.user_id FROM orders i WHERE i.id IN (SELECT j.id FROM customer j))",
        "{b} IN (SELECT i.active FROM users i WHERE i.id < 3)",
        "({k}, {v}) IN (SELECT i.id, i.age FROM customer i)",
        "(SELECT max(i.id) FROM orders i WHERE i.user_id = {k}) IN (SELECT i.id FROM customer i)",
    ],
    "NOT IN": [
        "{k} NOT IN (SELECT i.user_id FROM orders i)",
        "{k} NOT IN (SELECT i.user_id FROM orders i WHERE i.user_id IS NOT NULL)",
        "{k} NOT IN (SELECT i.id FROM customer i)",
        "{v} NOT IN (SELECT i.total FROM orders i WHERE i.user_id = {k})",
        "{v} NOT IN (SELECT i.x FROM no_rows i)",
        "{v} NOT IN (SELECT i.age FROM customer i WHERE i.id <> {k})",
        "NULL NOT IN (SELECT i.id FROM customer i WHERE i.id = {k})",
        "{v} NOT IN (SELECT min(i.total) FROM orders i GROUP BY i.user_id)",
        "({k}, {v}) NOT IN (SELECT i.id, i.age FROM customer i)",
    ],
}

# {s} is a scalar subquery. {o} are the output columns, and {f} is everything from FROM to WHERE.
SCALAR_PLACES = {
    "SELECT": [
        "SELECT {o}, {s} FROM {f}",
        "SELECT {o}, {s} + {k} FROM {f}",
        "SELECT {o}, {s} IS NULL, COALESCE({s}, -1) FROM {f}",
        "SELECT {o}, CASE WHEN {b} THEN {s} ELSE {v} END FROM {f}",
        "SELECT {o}, CASE WHEN {s} > 1 THEN 'many' WHEN {s} IS NULL THEN 'none' ELSE 'few' END FROM {f}",
        "SELECT {o}, NULLIF({s}, {k}), {s} IN (1, 2, {v}) FROM {f}",
        "SELECT DISTINCT {s} FROM {f}",
    ],
    "WHERE": [
        "SELECT {o} FROM {f} WHERE {s} > 1",
        "SELECT {o} FROM {f} WHERE {s} IS NULL",
        "SELECT {o} FROM {f} WHERE {s} = {k} OR {b}",
        "SELECT {o} FROM {f} WHERE NOT ({s} >= {v})",
        "SELECT {o} FROM {f} WHERE {s} BETWEEN 1 AND 20 AND {k} < 6",
        "SELECT {o} FROM {f} WHERE {s} IS DISTINCT FROM {v}",
        "SELECT {o} FROM {f} WHERE {s} IN (SELECT y.id FROM customer y)",
    ],
    "ORDER BY": [
        "SELECT {o} FROM {f} ORDER BY {s} DESC, {o}",
        "SELECT {o} FROM {f} ORDER BY {s}, {o} LIMIT 3",
        "SELECT {o}, {s} AS z FROM {f} ORDER BY z, {o} LIMIT 2 OFFSET 1",
    ],
    "GROUP BY, HAVING and aggregates": [
        "SELECT count(*), sum({v}) FROM {f} GROUP BY {s}",
        "SELECT sum({s}), count({s}), count(*) FROM {f}",
        "SELECT {b}, max({s}) FROM {f} GROUP BY {b}",
        "SELECT count(DISTINCT {s}) FROM {f}",
        "SELECT {k}, {v}, count(*), {s} FROM {f} GROUP BY {k}, {v}, {b}",
        "SELECT {k}, {v} FROM {f} GROUP BY {k}, {v}, {b} HAVING {s} > 1",
        "SELECT {k}, {v} FROM {f} GROUP BY {k}, {v}, {b} ORDER BY {s} DESC, {k}, {v}",
        "SELECT {b} FROM {f} GROUP BY {b} HAVING sum({s}) > 2",
    ],
    "ON": [
        "SELECT {o}, y.id FROM {f} JOIN customer y ON y.id = {s}",
        "SELECT {o}, y.id FROM {f} LEFT JOIN customer y ON y.id = {k} AND {s} > 1",
        "SELECT {o}, y.id FROM {f} RIGHT JOIN customer y ON y.id = {k} AND {s} > 1",
    ],
    "another subquery": [
        "SELECT {o}, (SELECT count(*) FROM customer y WHERE y.id > {s}) FROM {f}",
        "SELECT {o} FROM {f} WHERE EXISTS (SELECT 1 FROM customer y WHERE y.id = {k} AND y.age > {s})",
        "SELECT {o}, z.a FROM {f}, LATERAL (SELECT {s} AS a) z",
        "SELECT {o}, z.a FROM {f} LEFT JOIN LATERAL (SELECT y.id AS a FROM customer y WHERE y.id < {s}) z ON true",
        "SELECT z.a, count(*) FROM (SELECT {s} AS a FROM {f}) z GROUP BY z.a",
        "SELECT {o}, (SELECT count(*) FROM (SELECT 1 FROM customer y LIMIT {s}) z) FROM {f}",
    ],
}

BOOLEAN_PLACES = {
    "SELECT": [
        "SELECT {o}, {s} FROM {f}",
        "SELECT {o}, NOT ({s}), ({s}) IS NULL FROM {f}",
        "SELECT {o}, ({s}) AND {b}, ({s}) OR {b} FROM {f}",
        "SELECT {o}, CASE WHEN {s} THEN 1 WHEN {b} THEN 2 ELSE 3 END FROM {f}",
        "SELECT {o}, CASE WHEN {b} THEN {s} END FROM {f}",
        "SELECT {o}, COALESCE({s}, {b}) FROM {f}",
        "SELECT DISTINCT {s} FROM {f}",
    ],
    "WHERE": [
        "SELECT {o} FROM {f} WHERE {s}",
        "SELECT {o} FROM {f} WHERE NOT ({s})",
        "SELECT {o} FROM {f} WHERE ({s}) IS NULL",
        "SELECT {o} FROM {f} WHERE {s} AND {k} > 1",
        "SELECT {o} FROM {f} WHERE {s} OR {v} > 25",
        "SELECT {o} FROM {f} WHERE ({s}) = {b}",
        "SELECT {o} FROM {f} WHERE {s} AND EXISTS (SELECT 1 FROM customer y WHERE y.id = {k})",
        "SELECT {o} FROM {f} WHERE {s} OR {k} IN (SELECT y.id FROM customer y)",
    ],
    "ORDER BY": [
        "SELECT {o} FROM {f} ORDER BY {s}, {o}",
        "SELECT {o}, {s} AS z FROM {f} ORDER BY z DESC, {o} LIMIT 3",
    ],
    "GROUP BY, HAVING and aggregates": [
        "SELECT count(*), sum({v}) FROM {f} GROUP BY {s}",
        "SELECT sum(CASE WHEN {s} THEN 1 ELSE 0 END), count({s}) FROM {f}",
        "SELECT {k}, {v}, {s} FROM {f} GROUP BY {k}, {v}, {b}",
        "SELECT {k}, {v}, count(*) FROM {f} GROUP BY {k}, {v}, {b} HAVING {s}",
    ],
    "ON": [
        "SELECT {o}, y.id FROM {f} JOIN customer y ON y.id = {k} AND {s}",
        "SELECT {o}, y.id FROM {f} LEFT JOIN customer y ON y.id = {k} AND {s}",
        "SELECT {o}, y.id FROM {f} RIGHT JOIN customer y ON y.id = {k} AND {s}",
        "SELECT {o}, y.id FROM {f} LEFT JOIN customer y ON y.id = {k} OR {s}",
    ],
    "another subquery": [
        "SELECT {o}, (SELECT count(*) FROM customer y WHERE y.id = {k} OR {s}) FROM {f}",
        "SELECT {o} FROM {f} WHERE EXISTS (SELECT 1 FROM customer y WHERE y.id = {k} AND {s})",
        "SELECT {o}, z.a FROM {f}, LATERAL (SELECT {s} AS a) z",
        "SELECT z.a, count(*) FROM (SELECT {s} AS a FROM {f}) z GROUP BY z.a",
    ],
}

# What {o}, {f}, {k}, {v} and {b} are.
OUTERS = {
    "users": ("u.id", "users u", "u.id", "u.age", "u.active"),
    "orders, where the key can be NULL": ("o.id", "orders o", "o.user_id", "o.total", "(o.total > 15)"),
    "LEFT JOIN": ("u.id, o.id", "users u LEFT JOIN orders o ON o.user_id = u.id", "u.id", "o.total", "u.active"),
    "RIGHT JOIN": ("u.id, o.id", "users u RIGHT JOIN orders o ON o.user_id = u.id", "u.id", "u.age", "u.active"),
    "FULL JOIN": ("c.id, u.id", "customer c FULL JOIN users u ON u.id = c.id", "c.id", "u.age", "u.active"),
    "subquery in FROM": ("d.k", "(SELECT u.id AS k, u.age + 0 AS v, u.id < 4 AS b FROM users u) d", "d.k", "d.v", "d.b"),
    "GROUP BY in FROM": ("d.k", "(SELECT o.user_id AS k, max(o.total) AS v FROM orders o GROUP BY o.user_id) d", "d.k", "d.v", "(d.v > 25)"),
    "LATERAL": ("u.id, d.v", "users u LEFT JOIN LATERAL (SELECT max(o.total) AS v FROM orders o WHERE o.user_id = u.id) d ON true", "u.id", "d.v", "u.active"),
    "no rows": ("n.id", "no_rows n", "n.id", "n.x", "(n.x > 1)"),
}


def fill(text, **values):
    for name, value in values.items():
        text = text.replace("{" + name + "}", value)
    return text


def subqueries_everywhere():
    for kind, subqueries, places in (("one value", SCALARS, SCALAR_PLACES),
                                     ("true or false", BOOLEANS, BOOLEAN_PLACES)):
        for outer, (o, f, k, v, b) in OUTERS.items():
            for place in places:
                queries = []
                for shape in places[place]:
                    for subquery in itertools.chain(*subqueries.values()):
                        queries.append(fill(shape, s=subquery, o=o, f=f, k=k, v=v, b=b))
                yield f"subqueries: {kind}, in {place}, over {outer}", queries


def aggregates_of_the_outer_query():
    """An aggregate in a subquery belongs to the outer query if it only uses outer columns."""
    subqueries = list(itertools.chain(*SCALARS.values(), *BOOLEANS.values()))
    outers = [("u.active", "users u", "u.id", "u.age"),
              ("o.user_id", "orders o", "o.id", "o.total"),
              ("u.id", "users u LEFT JOIN orders o ON o.user_id = u.id", "o.user_id", "o.total")]
    for key, f, k, v in outers:
        queries = []
        for subquery in subqueries:
            if "{k}" not in subquery and "{v}" not in subquery:
                continue
            for new_k, new_v in ((f"max({k})", f"min({v})"), (f"count({v})", f"sum({v})")):
                s = fill(subquery, k=new_k, v=new_v, b=f"(count({k}) > 1)")
                queries.append(f"SELECT {key}, {s} FROM {f} GROUP BY {key}")
                queries.append(f"SELECT {s} FROM {f}")
                queries.append(f"SELECT {key} FROM {f} GROUP BY {key} HAVING ({s}) IS NOT NULL ORDER BY {s}, {key}")
        yield f"subqueries that use an aggregate of the outer query, over {f}", queries


def two_subqueries():
    """Two in one query, where mixing up their results changes the answer."""
    k, v, b = "u.id", "u.age", "u.active"
    scalars = [fill(group[i], k=k, v=v, b=b) for group in SCALARS.values() for i in (0, -1)]
    booleans = [fill(group[i], k=k, v=v, b=b) for group in BOOLEANS.values() for i in (0, 3, -1)]
    yield "two subqueries: one value and one value", [
        q for a, c in itertools.permutations(scalars, 2) for q in (
            f"SELECT u.id, {a}, {c} FROM users u",
            f"SELECT u.id FROM users u WHERE {a} < {c}")]
    yield "two subqueries: one value and true or false", [
        q for a, c in itertools.product(scalars, booleans) for q in (
            f"SELECT u.id, {a}, {c} FROM users u",
            f"SELECT u.id, {a} FROM users u WHERE {c}",
            f"SELECT u.id FROM users u WHERE {c} OR {a} > 1")]
    yield "two subqueries: true or false, and true or false", [
        q for a, c in itertools.permutations(booleans, 2) for q in (
            f"SELECT u.id, ({a}) = ({c}) FROM users u",
            f"SELECT u.id FROM users u WHERE {a} AND {c}",
            f"SELECT u.id FROM users u WHERE {a} OR {c}",
            f"SELECT u.id FROM users u WHERE NOT ({a} AND {c})")]


# ==================================================================================================
# THE OTHER PARTS OF A QUERY
# ==================================================================================================

JOINS = ("JOIN", "LEFT JOIN", "RIGHT JOIN", "FULL JOIN")


def joins():
    # what one ON can be, for tables a(id, ..) and b
    pairs = [("users", "orders", "b.user_id = a.id", "a.age", "b.total"),
             ("orders", "users", "b.id = a.user_id", "a.total", "b.age"),
             ("orders", "customer", "b.id = a.user_id", "a.total", "b.age"),
             ("customer", "users", "b.age = a.age", "a.age", "b.age"),
             ("users", "no_rows", "b.id = a.id", "a.age", "b.x"),
             ("no_rows", "users", "b.id = a.id", "a.x", "b.age"),
             ("users", "users", "b.age = a.age", "a.age", "b.age")]
    for left, right, on, x, y in pairs:
        queries = []
        ons = [on, f"{on} AND {x} > 25", f"{on} AND {y} > 25", f"{on} AND {x} < {y}", f"{on} AND {y} IS NULL",
               f"{on} AND a.id <> b.id", f"{on} AND 1 = 2", f"{x} < {y}", f"{on} OR {x} = {y}", "true", "false",
               f"{x} > 25", f"NOT ({on})", f"{x} IS NOT DISTINCT FROM {y}"]
        wheres = ["", f" WHERE {x} > 25", f" WHERE {y} > 25", " WHERE b.id IS NULL", " WHERE a.id IS NULL",
                  f" WHERE {x} > 25 OR {y} > 25", f" WHERE COALESCE({x}, 0) >= COALESCE({y}, 0)", f" WHERE NOT ({on})"]
        for join, condition, where in itertools.product(JOINS, ons, wheres):
            queries.append(f"SELECT a.id, b.id FROM {left} a {join} {right} b ON {condition}{where}")
        for join, condition in itertools.product(JOINS, ons):
            f = f"{left} a {join} {right} b ON {condition}"
            queries += [f"SELECT count(*), count(a.id), count(b.id), sum({x}), max({y}) FROM {f}",
                        f"SELECT {x}, count(b.id) FROM {f} GROUP BY {x}",
                        f"SELECT DISTINCT {x}, {y} FROM {f}",
                        f"SELECT * FROM {f}",
                        f"SELECT b.* FROM {f} WHERE a.id > 1",
                        f"SELECT a.id, b.id FROM {f} ORDER BY b.id DESC, a.id LIMIT 4"]
        yield f"joins: {left} and {right}", queries

    queries = []
    for first, second in itertools.product(JOINS + ("CROSS JOIN",), repeat=2):
        for on1 in ("b.user_id = a.id", "b.user_id = a.id AND a.age > 25", "b.user_id = a.id AND b.total > 15"):
            for on2 in ("c.id = a.id", "c.id = b.user_id", "c.id = b.id AND a.age = c.age", "c.id = a.id AND b.id IS NULL",
                        "c.age = b.total"):
                one = first if first == "CROSS JOIN" else None
                two = second if second == "CROSS JOIN" else None
                f = (f"users a {first} orders b" + ("" if one else f" ON {on1}") +
                     f" {second} customer c" + ("" if two else f" ON {on2}"))
                for where in ("", " WHERE a.id > 1 OR c.id > 1", " WHERE b.id IS NULL"):
                    queries.append(f"SELECT a.id, b.id, c.id FROM {f}{where}")
    yield "joins: three tables", queries

    queries = []
    for first, second in itertools.product(JOINS, repeat=2):
        inner = f"SELECT b.id AS o, b.user_id AS k, c.id AS c FROM orders b {second} customer c ON c.id = b.user_id"
        for on in ("d.k = a.id", "d.c = a.id", "d.k = a.id AND d.c IS NULL", "d.k = a.id AND a.age > 25"):
            for where in ("", " WHERE d.o IS NULL", " WHERE a.id IS NOT NULL AND d.c IS NOT NULL"):
                queries.append(f"SELECT a.id, d.o, d.c FROM users a {first} ({inner}) d ON {on}{where}")
                queries.append(f"SELECT a.id, d.o, d.c FROM ({inner}) d {first} users a ON {on}{where}")
    yield "joins: with a join in a subquery", queries

    queries = []
    for a, b in itertools.product(("a.id = 1", "a.age > 25", "a.id = c.id"), ("b.total > 15", "b.user_id = a.id", "b.id = c.id")):
        for c in ("c.id > 1", "c.age IS NULL", "true"):
            for op in ("AND", "OR"):
                queries.append(f"SELECT a.id, b.id, c.id FROM users a, orders b, customer c WHERE a.id = b.id AND ({a} {op} {b}) AND {c}")
                queries.append(f"SELECT count(*), sum(b.total) FROM users a, orders b, customer c WHERE ({a} {op} {b}) AND {c}")
        for join in JOINS:
            on = "ON b.user_id = c.id"
            queries.append(f"SELECT a.id, b.id, c.id FROM users a, orders b {join} customer c {on} WHERE a.id = b.id AND ({a} OR {b})")
    yield "joins: with commas", queries


def lateral():
    inner = [
        "SELECT o.id AS x FROM orders o WHERE o.user_id = u.id",
        "SELECT o.id AS x FROM orders o WHERE o.total > u.age",
        "SELECT o.id + u.id AS x FROM orders o WHERE o.user_id = u.id AND o.total > 15",
        "SELECT count(*) AS x FROM orders o WHERE o.user_id = u.id",
        "SELECT max(o.total) AS x FROM orders o WHERE o.user_id = u.id",
        "SELECT max(o.total) AS x FROM orders o WHERE o.user_id = u.id HAVING count(*) > 1",
        "SELECT count(*) AS x FROM orders o WHERE o.user_id = u.id GROUP BY o.total",
        "SELECT o.total AS x FROM orders o WHERE o.user_id = u.id GROUP BY o.total HAVING count(*) < u.id",
        "SELECT DISTINCT o.total AS x FROM orders o WHERE o.total <= u.age",
        "SELECT o.id AS x FROM orders o WHERE o.user_id = u.id ORDER BY o.id DESC LIMIT 1",
        "SELECT o.id AS x FROM orders o ORDER BY o.id LIMIT u.id - 1",
        "SELECT o.id AS x FROM orders o ORDER BY o.id LIMIT 2 OFFSET u.id",
        "SELECT u.age AS x",
        "SELECT u.age + 1 AS x WHERE u.active",
        "SELECT x FROM no_rows WHERE id = u.id",
        "SELECT c.id AS x FROM orders o JOIN customer c ON c.id = o.user_id WHERE o.user_id = u.id",
        "SELECT c.id AS x FROM orders o LEFT JOIN customer c ON c.id = o.user_id AND c.age = u.age WHERE o.user_id = u.id",
        "SELECT o.id AS x FROM orders o WHERE o.user_id = u.id AND EXISTS (SELECT 1 FROM customer c WHERE c.id = u.id AND c.age = o.total)",
        "SELECT o.id AS x FROM orders o WHERE o.user_id = u.id AND o.total = (SELECT max(p.total) FROM orders p WHERE p.user_id = u.id)",
        "SELECT (SELECT count(*) FROM customer c WHERE c.age = u.age) AS x",
        "SELECT e.y AS x FROM (SELECT o.total AS y FROM orders o WHERE o.user_id = u.id) e WHERE e.y > 10",
        "SELECT e.y AS x FROM orders o, LATERAL (SELECT c.id AS y FROM customer c WHERE c.id = o.user_id AND c.id = u.id) e",
        "SELECT u.id AS x FROM no_rows",
    ]
    outer = [
        "SELECT u.id, d.x FROM users u, LATERAL ({i}) d",
        "SELECT u.id, d.x FROM users u CROSS JOIN LATERAL ({i}) d",
        "SELECT u.id, d.x FROM users u JOIN LATERAL ({i}) d ON true",
        "SELECT u.id, d.x FROM users u JOIN LATERAL ({i}) d ON d.x > u.id",
        "SELECT u.id, d.x FROM users u LEFT JOIN LATERAL ({i}) d ON true",
        "SELECT u.id, d.x FROM users u LEFT JOIN LATERAL ({i}) d ON d.x > u.id",
        "SELECT u.id, d.x FROM users u LEFT JOIN LATERAL ({i}) d ON u.active",
        "SELECT u.id FROM users u LEFT JOIN LATERAL ({i}) d ON true WHERE d.x IS NULL",
        "SELECT u.id, d.x FROM users u LEFT JOIN LATERAL ({i}) d ON true WHERE d.x > 2 OR u.id = 4",
        "SELECT u.active, count(d.x), sum(d.x) FROM users u LEFT JOIN LATERAL ({i}) d ON true GROUP BY u.active",
        "SELECT u.id, d.x FROM users u LEFT JOIN LATERAL ({i}) d ON true ORDER BY d.x DESC, u.id LIMIT 4",
        "SELECT u.id, (SELECT count(d.x) FROM (SELECT 1 AS a) z, LATERAL ({i}) d) FROM users u",
        "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM customer z, LATERAL ({i}) d WHERE d.x = z.id)",
        "SELECT u.id, d.x, e.y FROM users u LEFT JOIN LATERAL ({i}) d ON true LEFT JOIN LATERAL (SELECT max(t.total) AS y FROM orders t WHERE t.id < d.x) e ON true",
        "SELECT u.id, d.x, c.id FROM customer c JOIN users u ON u.id = c.id LEFT JOIN LATERAL ({i}) d ON d.x <> c.id",
        "SELECT u.id, d.x FROM (SELECT id, age, active FROM users WHERE id <> 3) u, LATERAL ({i}) d",
        "SELECT u.id, d.x FROM (SELECT user_id AS id, sum(total) AS age, true AS active FROM orders GROUP BY user_id) u LEFT JOIN LATERAL ({i}) d ON true",
        "SELECT DISTINCT d.x FROM users u, LATERAL ({i}) d",
    ]
    yield "LATERAL", [fill(o, i=i) for o, i in itertools.product(outer, inner)]


def aggregates():
    functions = ["count(*)", "count({x})", "count(DISTINCT {x})", "sum({x})", "sum(DISTINCT {x})", "min({x})", "max({x})",
                 "avg({x})", "sum({x}) + count(*)", "COALESCE(sum({x}), 0)", "max({x}) - min({x})", "count(*) > 1",
                 "CASE WHEN count({x}) = 0 THEN 'none' ELSE 'some' END", "sum(CASE WHEN {x} > 20 THEN 1 ELSE 0 END)",
                 "count(NULLIF({x}, 30))", "sum(-{x})"]
    sources = [("users", ["age", "id + age", "age % 7"], ["active", "age", "id < 4", "id % 2, active"]),
               ("orders", ["total", "COALESCE(total, 1)", "user_id"], ["user_id", "total", "total > 15", "user_id, total"]),
               ("customer", ["age"], ["age", "id > 1"]),
               ("no_rows", ["x"], ["id", "id + x"]),
               ("(SELECT DISTINCT total AS t, user_id AS k FROM orders) d", ["d.t"], ["d.k"]),
               ("users u LEFT JOIN orders o ON o.user_id = u.id", ["o.total"], ["u.id", "u.active", "o.user_id"])]
    for source, xs, keys in sources:
        queries = []
        for function, x in itertools.product(functions, xs):
            a = fill(function, x=x)
            queries += [f"SELECT {a} FROM {source}",
                        f"SELECT {a} FROM {source} WHERE {x} > 20",
                        f"SELECT {a} FROM {source} WHERE false",
                        f"SELECT {a} FROM {source} HAVING count(*) > 5",
                        f"SELECT 7 FROM {source} HAVING ({a}) IS NOT NULL"]
            for key in keys:
                queries += [f"SELECT {key}, {a} FROM {source} GROUP BY {key}",
                            f"SELECT {a} FROM {source} GROUP BY {key}",
                            f"SELECT DISTINCT {a} FROM {source} GROUP BY {key}",
                            f"SELECT {key}, {a} FROM {source} WHERE {x} <> 30 GROUP BY {key}",
                            f"SELECT {key} FROM {source} GROUP BY {key} HAVING ({a}) IS NOT NULL",
                            f"SELECT {key}, {a} FROM {source} GROUP BY {key} ORDER BY {a} DESC, {key}",
                            f"SELECT {key}, {a} AS a FROM {source} GROUP BY {key} HAVING count(*) > 1 ORDER BY a, {key} LIMIT 2"]
        yield f"aggregates over {source}", queries


def order_limit_distinct():
    sources = [("users", ["id", "age", "active", "-id", "age * 2", "age IS NULL", "COALESCE(age, 0)"], "id"),
               ("orders", ["user_id", "total", "note", "total - user_id", "id % 3"], "id"),
               ("(SELECT total AS t, id AS i FROM orders ORDER BY id DESC LIMIT 6) d", ["d.t", "d.i"], "d.i"),
               ("users u JOIN orders o ON o.user_id = u.id", ["u.age", "o.total", "u.id + o.id"], "o.id")]
    limits = ["", " LIMIT 0", " LIMIT 1", " LIMIT 3", " LIMIT 100", " OFFSET 2", " OFFSET 100", " LIMIT 2 OFFSET 1",
              " LIMIT 2 OFFSET 5", " LIMIT (SELECT 2)", " LIMIT (SELECT count(*) FROM customer) OFFSET (SELECT 1)",
              " LIMIT 1 + 1 OFFSET 4 - 3", " LIMIT NULL::int OFFSET 1"]
    for source, columns, key in sources:
        queries = []
        for column, way, limit in itertools.product(columns, ("", " DESC"), limits):
            queries += [f"SELECT {key} FROM {source} ORDER BY {column}{way}, {key}{limit}",
                        f"SELECT {key}, {column} AS c FROM {source} ORDER BY c{way}, 1 DESC{limit}",
                        f"SELECT DISTINCT {column} FROM {source} ORDER BY 1{way}{limit}",
                        f"SELECT {column}, count(*) FROM {source} GROUP BY {column} ORDER BY {column}{way}{limit}"]
        for a, b in itertools.permutations(columns, 2):
            for way1, way2 in itertools.product(("", " DESC"), repeat=2):
                queries += [f"SELECT {key} FROM {source} ORDER BY {a}{way1}, {b}{way2}, {key}",
                            f"SELECT {key} FROM {source} ORDER BY {a}{way1}, {b}{way2}, {key} LIMIT 3",
                            f"SELECT DISTINCT {a}, {b} FROM {source} ORDER BY 2{way1}, 1{way2} LIMIT 4"]
        yield f"ORDER BY, LIMIT and DISTINCT over {source}", queries

    inner = [f"SELECT id, age FROM users{order}{limit}" for order, limit in itertools.product(
        (" ORDER BY id", " ORDER BY id DESC", " ORDER BY age, id", " ORDER BY age DESC, id"), limits[1:])]
    yield "ORDER BY and LIMIT in a subquery", [fill(o, i=i) for o in (
        "SELECT d.id FROM ({i}) d", "SELECT count(*), sum(d.age) FROM ({i}) d", "SELECT d.id FROM ({i}) d WHERE d.age > 20",
        "SELECT d.id FROM ({i}) d ORDER BY d.id LIMIT 2", "SELECT c.id, d.id FROM customer c LEFT JOIN ({i}) d ON d.id = c.id",
        "SELECT d.age, count(*) FROM ({i}) d GROUP BY d.age", "SELECT DISTINCT d.age FROM ({i}) d") for i in inner]


def expressions():
    """NULL, true and false in every operator, on rows and in WHERE."""
    numbers = ["age", "id", "30", "NULL::int", "age + 1", "COALESCE(age, 7)", "NULLIF(age, 30)", "-age", "id * 10", "age % 4"]
    compare = ["=", "<>", "<", "<=", ">", ">=", "IS DISTINCT FROM", "IS NOT DISTINCT FROM"]
    booleans = [f"{a} {op} {b}" for op in compare for a, b in (("age", "30"), ("id", "age"), ("age", "NULL::int"))]
    booleans += ["active", "NOT active", "NULL::boolean", "true", "false", "age IS NULL", "name IS NOT NULL", "name LIKE '%a'",
                 "name NOT LIKE 'A%'", "age IN (5, 30)", "age NOT IN (5, 30)", "age IN (5, NULL)", "age NOT IN (5, NULL)",
                 "age BETWEEN 5 AND 30", "age NOT BETWEEN 25 AND 30", "name = 'Ana'", "name || 'x' = 'Bobx'"]
    yield "expressions: comparing", [q for a, op, b in itertools.product(numbers, compare, numbers) if a != b for q in (
        f"SELECT id, {a} {op} {b} FROM users", f"SELECT id FROM users WHERE {a} {op} {b}")]
    yield "expressions: arithmetic", [f"SELECT id, {a} {op} {b} FROM users" for a, op, b in itertools.product(
        numbers, ("+", "-", "*"), numbers)] + [
        f"SELECT id, {a} {op} {b} FROM users" for a, op, b in itertools.product(
            numbers, ("/", "%"), ("7", "-3", "id", "(id + 1)", "NULL::int"))]
    yield "expressions: AND, OR and NOT", [q for a, b in itertools.combinations(booleans, 2) for q in (
        f"SELECT id, {a} AND {b}, {a} OR {b} FROM users", f"SELECT id FROM users WHERE NOT ({a} AND {b})",
        f"SELECT id FROM users WHERE {a} OR {b}")]
    values = ["age", "id", "NULL::int", "0"]
    yield "expressions: CASE, COALESCE and NULLIF", [q for c, a, b in itertools.product(booleans, values, values) if a != b for q in (
        f"SELECT id, CASE WHEN {c} THEN {a} ELSE {b} END FROM users",)] + [
        f"SELECT id, CASE WHEN {c} THEN 1 WHEN {d} THEN 2 END FROM users" for c, d in itertools.permutations(booleans[::3], 2)] + [
        f"SELECT id, COALESCE({a}, {b}), NULLIF({a}, {b}), COALESCE(NULLIF({a}, {b}), {c}) FROM users"
        for a, b, c in itertools.product(numbers, numbers, values) if a != b]


def names():
    """The same name for different things: the innermost one counts."""
    queries = """
SELECT id FROM users WHERE EXISTS (SELECT 1 FROM orders WHERE id = 7)
SELECT id FROM users WHERE EXISTS (SELECT 1 FROM orders WHERE user_id = users.id AND id > 2)
SELECT id FROM users WHERE id IN (SELECT user_id FROM orders WHERE age > 20)
SELECT id FROM users WHERE id IN (SELECT id FROM orders WHERE total = age)
SELECT id FROM users WHERE id IN (SELECT age FROM orders)
SELECT id, (SELECT max(age) FROM customer) FROM users
SELECT id, (SELECT max(age) FROM customer WHERE id = users.id) FROM users
SELECT id, (SELECT max(customer.age) FROM customer WHERE users.age = age) FROM users
SELECT id, (SELECT count(*) FROM customer WHERE active) FROM users
SELECT id, (SELECT sum(total) FROM orders WHERE user_id = users.id AND active) FROM users
SELECT u.id FROM users u WHERE u.id = (SELECT max(u.id) FROM orders u WHERE u.user_id = 5) - 2
SELECT u.id, (SELECT max(u.id) FROM users u WHERE u.id < 4) FROM users u
SELECT u.id, (SELECT u.age FROM customer u WHERE u.id = 5) FROM users u
SELECT u.id, (SELECT (SELECT max(u.age) FROM users u) FROM customer u WHERE u.id = 5) FROM users u
SELECT u.id, (SELECT count(*) FROM orders o WHERE o.user_id = u.id AND EXISTS (SELECT 1 FROM customer u WHERE u.id = o.user_id)) FROM users u
SELECT users.id FROM users, (SELECT id AS k FROM users) d WHERE d.k = users.id
SELECT a.id, b.id FROM users a, users b WHERE a.id = b.id + 1
SELECT a.id, (SELECT max(b.id) FROM users b WHERE b.age = a.age AND b.id <> a.id) FROM users a
SELECT a.id, (SELECT max(a.id) FROM users b WHERE b.id = a.id) FROM users a GROUP BY a.id
SELECT id AS age, age AS id FROM users ORDER BY id, age
SELECT id AS age, age AS id FROM users ORDER BY users.id
SELECT -id AS id FROM users ORDER BY id
SELECT -id AS id FROM users ORDER BY -id
SELECT -id AS id FROM users ORDER BY users.id
SELECT age AS id FROM users GROUP BY age ORDER BY id
SELECT id % 2 AS age, count(*) FROM users GROUP BY id % 2
SELECT id % 2 AS id, sum(age) FROM users GROUP BY id % 2 ORDER BY 1
SELECT d.id FROM (SELECT age AS id, id AS age FROM users) d WHERE d.age > 2
SELECT d.a, d.b FROM (SELECT id AS b, age AS a FROM users) d
SELECT d.id, e.id FROM (SELECT id FROM users WHERE id < 3) d, (SELECT id FROM orders WHERE id > 6) e
SELECT d.id, e.id FROM (SELECT d.id FROM users d) d JOIN (SELECT d.id FROM orders d) e ON d.id = e.id
SELECT d.id FROM (SELECT d.id FROM (SELECT d.id + 1 AS id FROM users d) d WHERE d.id > 2) d WHERE d.id < 6
SELECT *, id FROM users
SELECT id, *, age + 1 FROM users
SELECT users.*, users.* FROM users
SELECT u.*, c.* FROM users u JOIN customer c ON c.id = u.id
SELECT *, (SELECT count(*) FROM orders o WHERE o.user_id = u.id) FROM users u
SELECT * FROM users u, LATERAL (SELECT u.id, u.id + 1 AS id2) d
SELECT * FROM (SELECT * FROM users) a JOIN (SELECT * FROM orders) b ON a.id = b.user_id
SELECT * FROM (SELECT u.id, o.id AS o FROM users u LEFT JOIN orders o ON o.user_id = u.id) d WHERE d.o IS NULL
SELECT d.count FROM (SELECT count(*) FROM users) d
SELECT d.max + 1 FROM (SELECT max(age) FROM users) d
SELECT d.sum, d.count FROM (SELECT sum(total), count(*) FROM orders GROUP BY user_id) d
SELECT id id, age "Age" FROM users
SELECT "Age" FROM (SELECT age "Age" FROM users) d WHERE "Age" > 5
SELECT ID, Age FROM USERS WHERE Id < 4
""".strip().splitlines()
    yield "names", queries


def deep():
    """Three and four levels, where a subquery uses any mix of the levels around it."""
    levels = [("users u", "u.id", "u.age"), ("orders o", "o.user_id", "o.total"), ("customer c", "c.id", "c.age")]
    wraps = {
        "EXISTS": "EXISTS (SELECT 1 FROM {t} WHERE {c})",
        "NOT EXISTS": "NOT EXISTS (SELECT 1 FROM {t} WHERE {c})",
        "IN": "{k} IN (SELECT {x} FROM {t} WHERE {c})",
        "NOT IN": "{k} NOT IN (SELECT {x} FROM {t} WHERE {c})",
        "count": "(SELECT count(*) FROM {t} WHERE {c}) > 0",
        "max": "(SELECT max({x}) FROM {t} WHERE {c}) = {k}",
    }
    links2 = {"to the first": "o.user_id = u.id", "to none": "o.total > 15", "with <": "o.total < u.age"}
    links3 = {"to the second": "c.id = o.user_id", "to the first": "c.id = u.id", "to both": "c.id = o.user_id AND c.age = u.age",
              "to both with <": "c.id <= o.id AND c.age > u.age"}
    queries = []
    for (_, w2), (_, w3), l2, l3 in itertools.product(wraps.items(), wraps.items(), links2.values(), links3.values()):
        third = fill(w3, t="customer c", k="o.user_id", x="c.id", c=l3)
        second = fill(w2, t="orders o", k="u.id", x="o.user_id", c=f"{l2} AND {third}")
        queries.append(f"SELECT u.id FROM users u WHERE {second}")
        queries.append(f"SELECT u.id, {second} FROM users u")
    yield "three levels", queries
    queries = []
    for w2, w3, w4 in itertools.product(wraps.values(), repeat=3):
        for l3, l4 in itertools.product(("c.id = o.user_id", "c.id = u.id"), ("n.id = c.id", "n.id = o.id", "n.id = u.id", "n.id = c.id AND n.age = u.age")):
            fourth = fill(w4, t="users n", k="c.id", x="n.id", c=l4)
            third = fill(w3, t="customer c", k="o.user_id", x="c.id", c=f"{l3} AND {fourth}")
            second = fill(w2, t="orders o", k="u.id", x="o.user_id", c=f"o.total > 5 AND {third}")
            queries.append(f"SELECT u.id FROM users u WHERE {second}")
    yield "four levels", queries


def subqueries_in_from():
    inner = ["SELECT id AS a, age AS b FROM users", "SELECT user_id AS a, total AS b FROM orders WHERE total > 5",
             "SELECT user_id AS a, count(*) AS b FROM orders GROUP BY user_id", "SELECT DISTINCT total AS a, 1 AS b FROM orders",
             "SELECT max(id) AS a, min(age) AS b FROM users", "SELECT 1 AS a, NULL::int AS b", "SELECT id AS a, x AS b FROM no_rows",
             "SELECT u.id AS a, o.total AS b FROM users u LEFT JOIN orders o ON o.user_id = u.id",
             "SELECT u.id AS a, (SELECT count(*) FROM orders o WHERE o.user_id = u.id) AS b FROM users u",
             "SELECT id AS a, age AS b FROM users WHERE id IN (SELECT user_id FROM orders)",
             "SELECT id AS a, age AS b FROM users ORDER BY id DESC LIMIT 3"]
    outer = ["SELECT * FROM ({i}) d", "SELECT d.b, d.a + 1 FROM ({i}) d WHERE d.a > 1", "SELECT count(*), sum(d.b) FROM ({i}) d",
             "SELECT d.b, count(*) FROM ({i}) d GROUP BY d.b", "SELECT DISTINCT d.b FROM ({i}) d", "SELECT d.a FROM ({i}) d ORDER BY d.b, d.a LIMIT 2",
             "SELECT 1 FROM ({i}) d", "SELECT * FROM (SELECT * FROM ({i}) e WHERE e.b IS NOT NULL) d WHERE d.a < 6",
             "SELECT d.a, (SELECT count(*) FROM customer c WHERE c.id = d.a) FROM ({i}) d",
             "SELECT c.id, d.b FROM customer c LEFT JOIN ({i}) d ON d.a = c.id", "SELECT c.id, d.b FROM customer c FULL JOIN ({i}) d ON d.a = c.id",
             "SELECT c.id FROM customer c WHERE c.id IN (SELECT d.a FROM ({i}) d)", "SELECT c.id FROM customer c WHERE c.age NOT IN (SELECT d.b FROM ({i}) d)",
             "SELECT c.id, (SELECT max(d.b) FROM ({i}) d WHERE d.a = c.id) FROM customer c"]
    yield "subqueries in FROM", [fill(o, i=i) for o, i in itertools.product(outer, inner)]
    yield "subqueries in FROM: joined with each other", [
        f"SELECT d.a, d.b, e.a, e.b FROM ({i}) d {join} ({j}) e ON {on}" for i, j, join, on in itertools.product(
            inner, inner, JOINS, ("d.a = e.a", "d.b = e.a AND d.a IS NOT NULL"))]


def errors():
    """A subquery with more than one row has to be an error, and no other query may turn into one."""
    many = ["(SELECT total FROM orders)", "(SELECT total FROM orders WHERE total > 15)", "(SELECT o.total FROM orders o WHERE o.user_id = u.id)",
            "(SELECT o.id FROM orders o WHERE o.total >= u.age)", "(SELECT count(*) FROM orders GROUP BY user_id)", "(SELECT DISTINCT total FROM orders)",
            "(SELECT u.id FROM customer)", "(SELECT id FROM orders LIMIT 2)", "(SELECT 1 FROM users)"]
    one = ["(SELECT total FROM orders WHERE id = 3)", "(SELECT o.total FROM orders o WHERE o.user_id = u.id AND u.id NOT IN (1, 5))",
           "(SELECT id FROM orders LIMIT 0)", "(SELECT DISTINCT 1 FROM users)", "(SELECT 1 FROM users HAVING true)", "(SELECT total FROM orders WHERE false)"]
    places = ["SELECT u.id, {s} FROM users u", "SELECT u.id FROM users u WHERE {s} > 1", "SELECT u.id FROM users u WHERE {s} IS NULL",
              "SELECT u.id FROM users u ORDER BY {s}, u.id", "SELECT sum({s}) FROM users u", "SELECT count(*) FROM users u GROUP BY {s}",
              "SELECT u.id FROM users u JOIN customer c ON c.id = {s}", "SELECT d.x FROM (SELECT {s} AS x FROM users u) d", "SELECT u.id, {s} + {s} FROM users u",
              "SELECT u.id, (SELECT max({s}) FROM customer) FROM users u", "SELECT u.id FROM users u WHERE u.id IN ({s}, 1)"]
    yield "one row or an error", [fill(p, s=s) for p, s in itertools.product(places, many + one)]
    # Without outer rows, Postgres sometimes runs the subquery anyway and fails. Not failing is right
    # too, so those are left out.
    yield "no outer rows, so no error", [
        fill(p, s=s).replace("users u", "(SELECT id, x AS age FROM no_rows) u") for p, s in itertools.product(places, many)]


def limits_from_outside():
    numbers = ["u.id", "u.id - 1", "u.age / 10", "COALESCE(u.age, 0) % 3", "(SELECT u.id)", "(SELECT count(*) FROM orders p WHERE p.user_id = u.id)",
               "(SELECT max(p.id) FROM orders p WHERE p.user_id = u.id)", "CASE WHEN u.active THEN 1 ELSE 2 END"]
    places = ["SELECT u.id, (SELECT count(*) FROM (SELECT 1 FROM orders o {l}) d) FROM users u",
              "SELECT u.id, (SELECT sum(d.id) FROM (SELECT o.id FROM orders o ORDER BY o.id {l}) d) FROM users u",
              "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id {l})",
              "SELECT u.id FROM users u WHERE u.id IN (SELECT o.id FROM orders o ORDER BY o.id DESC {l})",
              "SELECT u.id, d.id FROM users u, LATERAL (SELECT o.id FROM orders o ORDER BY o.id {l}) d",
              "SELECT u.id, d.id FROM users u LEFT JOIN LATERAL (SELECT o.id FROM orders o WHERE o.user_id = u.id ORDER BY o.id {l}) d ON true",
              "SELECT u.id, d.t FROM users u LEFT JOIN LATERAL (SELECT DISTINCT o.total AS t FROM orders o ORDER BY o.total {l}) d ON true"]
    queries = [fill(p, l=l.format(n)) for p, n, l in itertools.product(places, numbers, ("LIMIT {}", "OFFSET {}", "LIMIT 2 OFFSET {}", "LIMIT {} OFFSET 1"))]
    queries += [f"SELECT u.id, (SELECT o.id FROM orders o ORDER BY o.id{w} LIMIT 1 OFFSET {n}) FROM users u" for n in numbers for w in ("", " DESC")]
    yield "LIMIT and OFFSET that use the outer query", queries


def not_used_yet():
    """Common SQL that plan_queries.sql didn't use when this was written."""
    brackets = [f"SELECT a.id, b.id, c.id FROM users a {first} (orders b {second} customer c ON c.id = b.user_id) ON {on}{where}"
                for first, second in itertools.product(JOINS, repeat=2)
                for on in ("b.user_id = a.id", "c.id = a.id", "b.user_id = a.id AND c.id IS NULL")
                for where in ("", " WHERE b.id IS NULL", " WHERE a.id > 1")]
    yield "maybe new: joins in brackets", brackets
    yield "maybe new: USING and NATURAL", [q for join in JOINS for q in (
        f"SELECT u.id, c.id FROM users u {join} customer c USING (id)", f"SELECT id FROM users u {join} customer c USING (id)",
        f"SELECT * FROM users u {join} customer c USING (id)", f"SELECT id, count(*) FROM users u {join} customer c USING (id) GROUP BY id",
        f"SELECT * FROM users u {join} customer c USING (id, age)", f"SELECT id FROM users u {join} customer c USING (id) ORDER BY id DESC",
        f"SELECT * FROM customer NATURAL {join} no_rows", f"SELECT id, age FROM users NATURAL {join} customer",
        f"SELECT * FROM (SELECT id, age FROM users) d NATURAL {join} customer", f"SELECT id, c.age FROM users u {join} customer c USING (id) WHERE id > 1")]
    yield "maybe new: NULLS FIRST and NULLS LAST", [q for c in ("age", "active", "age % 2", "(SELECT max(o.total) FROM orders o WHERE o.user_id = users.id)")
        for way in ("", " ASC", " DESC") for nulls in (" NULLS FIRST", " NULLS LAST") for limit in ("", " LIMIT 2", " LIMIT 2 OFFSET 1")
        for q in (f"SELECT id FROM users ORDER BY {c}{way}{nulls}, id{limit}", f"SELECT DISTINCT {c} FROM users ORDER BY 1{way}{nulls}{limit}")]
    sets = ["SELECT i.total FROM orders i", "SELECT i.total FROM orders i WHERE i.total IS NOT NULL", "SELECT i.total FROM orders i WHERE i.user_id = u.id",
            "SELECT i.x FROM no_rows i", "SELECT max(i.total) FROM orders i WHERE i.user_id = u.id"]
    yield "maybe new: ANY and ALL", [q for op, how, s in itertools.product(("=", "<>", "<", "<=", ">", ">="), ("ANY", "ALL"), sets) for q in (
        f"SELECT u.id, u.age {op} {how} ({s}) FROM users u", f"SELECT u.id FROM users u WHERE u.age {op} {how} ({s})",
        f"SELECT u.id FROM users u WHERE NOT (u.age {op} {how} ({s}))")]
    yield "maybe new: IS TRUE, IS FALSE and IS UNKNOWN", [q for c in ("u.active", "(u.age > 25)", "(u.id NOT IN (SELECT o.user_id FROM orders o))", "(EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id))")
        for how in ("IS TRUE", "IS NOT TRUE", "IS FALSE", "IS NOT FALSE", "IS UNKNOWN", "IS NOT UNKNOWN") for q in (
        f"SELECT u.id, {c} {how} FROM users u", f"SELECT u.id FROM users u WHERE {c} {how}")]
    yield "maybe new: names for the columns in an alias", [
        "SELECT d.a, d.b FROM (SELECT id, age FROM users) AS d(a, b)", "SELECT * FROM (SELECT id, age FROM users) d(a, b) WHERE a > 2",
        "SELECT d.a, d.age FROM (SELECT id, age FROM users) d(a)", "SELECT c.k FROM customer c(k, v) WHERE c.v = 30",
        "SELECT u.id, d.n FROM users u, LATERAL (SELECT count(*) FROM orders o WHERE o.user_id = u.id) d(n)",
        "SELECT u.id, (SELECT d.n FROM (SELECT count(*) FROM orders o WHERE o.user_id = u.id) d(n)) FROM users u"]
    yield "maybe new: GROUP BY with the number or name of a column", [
        f"SELECT {c} AS g, count(*) FROM {f} GROUP BY {g}" for c, f in (("age", "users"), ("age % 2", "users"), ("active", "users"), ("total", "orders"),
        ("(SELECT count(*) FROM orders o WHERE o.user_id = u.id)", "users u"), ("EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)", "users u"))
        for g in ("1", "g", "g ORDER BY 1", "1 HAVING count(*) > 1", "1 ORDER BY 2 DESC, g LIMIT 2")]


# ==================================================================================================
# RANDOM QUERIES
# ==================================================================================================

# The types: "int" is a number, "avg" is a number that is only shown or compared, "text" is only
# compared with = because its order depends on the locale, and "note" can be sorted too.
TABLES = {
    "users": {"id": "int", "name": "text", "age": "int", "active": "bool"},
    "orders": {"id": "int", "user_id": "int", "total": "int", "note": "note"},
    "customer": {"id": "int", "age": "int"},
    "no_rows": {"id": "int", "x": "int"},
}
SORTABLE = ("int", "bool", "note")


class Level:
    """The columns that one SELECT adds: (sql, type). After GROUP BY, only the groups are left."""

    def __init__(self, columns, grouped_from=None):
        self.columns = columns
        self.grouped_from = grouped_from  # the columns that an aggregate can use

    def of(self, *types):
        return [sql for sql, type in self.columns if type in types]


class RandomQueries:
    def __init__(self, seed):
        self.random = random.Random(seed)
        self.aliases = 0

    def chance(self, percent):
        return self.random.random() * 100 < percent

    def pick(self, *choices):
        """Picks from (weight, function) pairs and calls it."""
        choices = [c for c in choices if c]
        return self.random.choices([c[1] for c in choices], [c[0] for c in choices])[0]()

    def one(self, items):
        return self.random.choice(items)

    def alias(self, letter):
        self.aliases += 1
        return f"{letter}{self.aliases}"

    def query(self):
        self.aliases = 0
        return self.select(self.one((1, 2, 2, 3, 3)), [])[0]

    # ---- FROM ------------------------------------------------------------------------------------

    def table(self, depth, levels):
        """Returns the sql and columns of one item in FROM. levels is what it can use."""
        if depth > 0 and self.chance(35):
            alias = self.alias("d")
            sql, types = self.select(depth - 1, levels, names=True)
            return f"({sql}) {alias}", [(f"{alias}.{name}", type) for name, type in types]
        name = self.random.choices(list(TABLES), (40, 35, 20, 5))[0]
        alias = self.alias(name[0])
        return f"{name} {alias}", [(f"{alias}.{c}", type) for c, type in TABLES[name].items()]

    def from_clause(self, depth, levels):
        sql, columns = self.table(depth, levels)
        for _ in range(self.random.choices((0, 1, 2), (50, 38, 12))[0]):
            if depth > 0 and self.chance(25):  # LATERAL
                alias = self.alias("l")
                inner, types = self.select(depth - 1, levels + [Level(columns)], names=True)
                new = [(f"{alias}.{name}", type) for name, type in types]
                join = self.one((", ", " CROSS JOIN ", " JOIN ", " LEFT JOIN ", " LEFT JOIN "))
                sql += f"{join}LATERAL ({inner}) {alias}"
                if join in (" JOIN ", " LEFT JOIN "):
                    here = levels + [Level(columns + new)]
                    sql += " ON " + ("true" if self.chance(60) else self.boolean(depth - 1, here))
                columns = columns + new
                continue
            right, new = self.table(depth, levels)
            join = self.random.choices(("JOIN", "LEFT JOIN", "RIGHT JOIN", "FULL JOIN", "CROSS JOIN"), (30, 35, 15, 12, 8))[0]
            left_keys, right_keys = Level(columns).of("int"), Level(new).of("int")
            if join == "CROSS JOIN" or not left_keys or not right_keys:
                sql += f" CROSS JOIN {right}"
            else:
                on = f"{self.one(left_keys)} = {self.one(right_keys)}"
                if self.chance(40):
                    here = levels + [Level(columns + new)]
                    extra = self.boolean(depth - 1 if join != "FULL JOIN" else 0, here)
                    on += f" {'AND' if join == 'FULL JOIN' or self.chance(80) else 'OR'} {extra}"
                sql += f" {join} {right} ON {on}"
            columns = columns + new
        return sql, columns

    # ---- SELECT ----------------------------------------------------------------------------------

    def select(self, depth, levels, names=False, types=None, limit=True):
        """Returns the sql, and the names and types of the columns.

        names gives every column a name, and types says which types they must have.
        """
        if self.chance(4) and levels:
            source, columns = "", []
        else:
            source, columns = self.from_clause(depth, levels)
        level = Level(columns)
        here = levels + [level]
        where = ""
        if self.chance(50):
            where = " WHERE " + self.boolean(depth, here)
            if levels and self.chance(60):
                where += " AND " + self.link(levels, level)
        elif levels and self.chance(70):
            where = " WHERE " + self.link(levels, level)

        group = having = ""
        kind = self.random.choices(("rows", "group", "all"), (62, 28, 10))[0] if columns else "rows"
        if kind != "rows":
            keys = []
            if kind == "group":
                simple = [c for c in columns if c[1] != "avg"]
                keys = self.random.sample(simple, min(len(simple), self.one((1, 1, 2)))) if simple else []
                if keys and self.chance(20):
                    keys.append((self.expression("int", max(depth - 1, 0), here), "int"))
                if keys:
                    group = " GROUP BY " + ", ".join(sql for sql, _ in keys)
            # A longer expression is only the same as its group if it is written the same.
            level = Level(keys, grouped_from=columns)
            here = levels + [level]
            if self.chance(30):
                having = " HAVING " + self.boolean(depth, here)

        if types is None:
            types = [self.random.choices(("int", "bool", "text", "note", "avg"), (60, 18, 8, 8, 6))[0]
                     for _ in range(self.random.choices((1, 2, 3), (35, 45, 20))[0])]
        items = [self.expression(type, depth, here) for type in types]
        columns_out = [(f"c{i + 1}", type) for i, type in enumerate(types)]
        text = ", ".join(f"{item} AS {name}" if names else item for item, (name, _) in zip(items, columns_out))
        distinct = "DISTINCT " if self.chance(12) else ""
        sql = f"SELECT {distinct}{text}" + (f" FROM {source}" if source else "") + where + group + having

        # Sorted by every column, equal rows are the same, so LIMIT always keeps the same ones.
        if limit and all(type in SORTABLE for type in types) and self.chance(30):
            order = [f"{i + 1}{self.one(('', '', ' DESC'))}" for i in range(len(types))]
            self.random.shuffle(order)
            if not distinct and self.chance(30):
                order.insert(0, self.expression("int", max(depth - 1, 0), here) + self.one(("", " DESC")))
            sql += " ORDER BY " + ", ".join(order)
            if self.chance(60):
                sql += self.one((" LIMIT 1", " LIMIT 2", " LIMIT 3", " LIMIT 3 OFFSET 1", " OFFSET 1", " LIMIT 5 OFFSET 2",
                                 " LIMIT (SELECT count(*) FROM customer)", " LIMIT 2 OFFSET (SELECT 1)"))
        return sql, columns_out

    def link(self, levels, level):
        """A condition between this query and one of the queries around it."""
        outer = [c for around in levels[-2:] for c in around.of("int")]
        inner = level.of("int")
        if not outer or not inner:
            return self.boolean(0, levels + [level])
        op = self.random.choices(("=", "<", ">=", "<>", "IS NOT DISTINCT FROM"), (70, 9, 9, 6, 6))[0]
        return f"{self.one(inner)} {op} {self.one(outer)}"

    # ---- expressions -----------------------------------------------------------------------------

    def column(self, type, levels):
        """A column of that type. Mostly from this query, sometimes from one around it."""
        near, far = levels[-1].of(type), [c for around in levels[:-1] for c in around.of(type)]
        if far and (not near or self.chance(25)):
            return self.one(far)
        return self.one(near) if near else None

    def aggregate(self, type, depth, levels):
        """An aggregate over this query, or None. It must use a column of this query."""
        columns = levels[-1].grouped_from
        if columns is None:
            return None
        below = levels[:-1] + [Level(columns)]
        numbers = Level(columns).of("int")
        if type == "note":
            notes = Level(columns).of("note")
            return f"{self.one(('min', 'max'))}({self.one(notes)})" if notes else None
        if not numbers:
            return "count(*)" if type == "int" else None
        number = self.one(numbers)
        if type == "avg":
            return f"avg({number})"
        if self.chance(25):
            number = f"{number} + {self.expression('int', max(depth - 1, 0), below)}"
        elif self.chance(15):
            number = f"CASE WHEN {self.boolean(max(depth - 1, 0), below)} THEN {number} END"
        distinct = "DISTINCT " if self.chance(12) else ""
        return self.one(("count(*)", f"count({distinct}{number})", f"sum({distinct}{number})", f"min({number})", f"max({number})"))

    def expression(self, type, depth, levels):
        if type == "bool":
            return self.boolean(depth, levels) if self.chance(75) else self.column("bool", levels) or "true"
        if levels[-1].grouped_from is not None and self.chance(65):
            aggregate = self.aggregate(type, depth, levels)
            if aggregate:
                return aggregate
        column = self.column(type, levels)
        if type == "avg":
            return column or self.scalar("avg", max(depth, 1), levels)
        if type in ("text", "note"):
            constant = self.one(("'first'", "'x'", "'zz'"))
            if not column:
                return constant
            return self.pick((60, lambda: column), (20, lambda: f"COALESCE({column}, {constant})"),
                             (10, lambda: f"NULLIF({column}, {constant})"), (10, lambda: f"{column} || '!'"))
        column = column or str(self.random.randint(0, 9))
        smaller = max(depth - 1, 0)
        return self.pick(
            (45, lambda: column),
            (8, lambda: str(self.one((0, 1, 2, 3, 5, 6, 20, 30)))),
            (10, lambda: f"{column} {self.one('+-')} {self.expression('int', smaller, levels)}"),
            (3, lambda: f"-{column}"),
            (3, lambda: f"{column} * 2"),
            (5, lambda: f"COALESCE({self.expression('int', smaller, levels)}, {self.one((0, -1, 7))})"),
            (3, lambda: f"NULLIF({column}, {self.expression('int', smaller, levels)})"),
            (6, lambda: f"CASE WHEN {self.boolean(smaller, levels)} THEN {self.expression('int', smaller, levels)}"
                        f"{self.one(('', f' ELSE {column}'))} END"),
            depth > 0 and (32, lambda: self.scalar("int", depth, levels)))

    def scalar(self, type, depth, levels):
        """A subquery with one column and at most one row."""
        def aggregate():
            source, columns = self.from_clause(depth - 1, levels)
            level = Level(columns)
            where = self.link(levels, level) if self.chance(80) else ""
            if self.chance(30):
                where += (" AND " if where else "") + self.boolean(depth - 1, levels + [level])
            here = levels + [Level([], grouped_from=columns)]
            item = self.aggregate(type, depth - 1, here) or "count(*)"
            having = f" HAVING count(*) {self.one(('> 0', '> 1', '< 3'))}" if self.chance(8) else ""
            return f"(SELECT {item} FROM {source}" + (f" WHERE {where}" if where else "") + f"{having})"

        def by_id():
            name = self.one(("users", "orders", "customer"))
            alias = self.alias(name[0])
            level = Level([(f"{alias}.{c}", t) for c, t in TABLES[name].items()])
            outer = [c for around in levels for c in around.of("int")] or ["3"]
            item = self.expression("int", depth - 1, levels + [level])
            return f"(SELECT {item} FROM {name} {alias} WHERE {alias}.id = {self.one(outer)})"

        def first():
            sql, _ = self.select(depth - 1, levels, types=["int"], limit=False)
            return f"({sql} ORDER BY 1{self.one(('', ' DESC'))} LIMIT 1{self.one(('', '', ' OFFSET 1'))})"

        if type == "avg":
            return aggregate()
        return self.pick((60, aggregate), (18, by_id), (18, first),
                         (4, lambda: f"(SELECT {self.expression('int', depth - 1, levels + [Level([])])})"))

    def boolean(self, depth, levels):
        smaller = max(depth - 1, 0)

        def number():
            return self.expression("int", smaller, levels)

        def exists():
            return f"{self.one(('', '', 'NOT '))}EXISTS ({self.select(depth - 1, levels)[0]})"

        def in_subquery():
            if self.chance(15):
                left, types = f"({number()}, {number()})", ["int", "int"]
            else:
                left, types = number(), ["int"]
            return f"{left} {self.one(('IN', 'IN', 'NOT IN'))} ({self.select(depth - 1, levels, types=types)[0]})"

        def text():
            column = self.column("text", levels) or self.column("note", levels)
            if not column:
                return f"{number()} IS NOT NULL"
            return f"{column} {self.one(('LIKE', 'NOT LIKE'))} {self.one(LIKES)}"

        active = self.column("bool", levels)
        return self.pick(
            (34, lambda: f"{number()} {self.one(('=', '<>', '<', '<=', '>', '>='))} {number()}"),
            (6, lambda: f"{number()} IS {self.one(('', 'NOT '))}NULL"),
            (4, lambda: f"{number()} IS {self.one(('', 'NOT '))}DISTINCT FROM {number()}"),
            (5, lambda: f"{number()} {self.one(('', 'NOT '))}IN ({self.one(('1, 5', '2, 30, 41', '20, NULL', '1, 2, 3'))})"),
            (4, lambda: f"{number()} BETWEEN {self.one((0, 1, 2))} AND {number()}"),
            (4, text),
            active and (6, lambda: active),
            (8, lambda: f"({self.boolean(smaller, levels)} AND {self.boolean(smaller, levels)})"),
            (9, lambda: f"({self.boolean(smaller, levels)} OR {self.boolean(smaller, levels)})"),
            (6, lambda: f"NOT ({self.boolean(smaller, levels)})"),
            depth > 0 and (24, exists),
            depth > 0 and (22, in_subquery))


LIKES = ("'%a'", "'A%'", "'_ob'", "'%i%'", "'%'")


# ==================================================================================================
# KEEPING THE GOOD ONES
# ==================================================================================================

LISTS = (joins, lateral, aggregates, order_limit_distinct, expressions, names, subqueries_in_from, subqueries_everywhere,
         aggregates_of_the_outer_query, two_subqueries, deep, limits_from_outside, errors, not_used_yet)


def check(queries, may_fail=False):
    """Returns the queries that make good tests, whether they have rows or an error, and why the
    others were left out."""
    tables_sql = (HERE / "plan_tables.sql").read_text()
    names = re.findall(r"CREATE TABLE (\w+)", tables_sql)
    # the same settings as in gen_plan_corpus.py
    runs = [run(tables_sql, names, queries, *how)[1][len(names):] for how in (
        (None, None), ("ctid DESC", "enable_hashagg = off"), ("md5(ctid::text)", "enable_sort = off"),
        ("md5(ctid::text) DESC", None))]
    good, left_out = [], {}
    for query, *answers in zip(queries, *runs):
        error, rows = answers[0]
        if any(bool(e) != bool(error) or (not error and sorted(r) != sorted(rows)) for e, r in answers):
            why = "more than one answer is right"
        elif error and not (may_fail and "more than one row" in error):
            why = re.sub(r'"[^"]*"|\S+\.\S+', "..", error)
        elif not error and len(rows) > MAX_ROWS:
            why = "too many rows"
        else:
            good.append((query, bool(error or rows)))
            continue
        left_out[why] = left_out.get(why, 0) + 1
    return good, left_out


def shape(query):
    """The query without its numbers and aliases."""
    return re.sub(r"\b\d+\b", "0", re.sub(r"\b([a-z])\d+\b", r"\1", query))


def main():
    count = int(sys.argv[1]) if len(sys.argv) > 1 else 10000
    seed = int(sys.argv[2]) if len(sys.argv) > 2 else 1

    seen, out = set(), []
    for title, queries in itertools.chain(*(make() for make in LISTS)):
        new = [q for q in dict.fromkeys(queries) if q not in seen]
        seen.update(new)
        good, bad = check(new, may_fail=title == "one row or an error")
        # Almost nothing can go wrong in a query without rows, so only some of them are kept.
        empty = [query for query, has_answer in good if not has_answer]
        kept = set(empty if title == "no outer rows, so no error" else empty[::5])
        good = [query for query, has_answer in good if has_answer or query in kept]
        out += ["", f"-- {title}"] + good
        print(f"{len(good):6} {title}" + (f"   (left out: {bad})" if bad else ""))
    write("plan_generated.sql", out)

    make = RandomQueries(seed)
    found, empty, left_out = {}, 0, {}
    while len(found) < count:
        batch = {}
        while len(batch) < 2000:
            query = make.query()
            if len(query) <= 700 and shape(query) not in found:
                batch.setdefault(shape(query), query)
        good, bad = check(list(batch.values()))
        for why, n in bad.items():
            left_out[why] = left_out.get(why, 0) + n
        for query, has_answer in good:
            # An answer without rows says little, so only some of them are kept.
            if not has_answer:
                if empty >= len(found) * 0.05:
                    continue
                empty += 1
            if len(found) < count:
                found[shape(query)] = query
    # the short ones first, because they are easier to debug
    print(f"random: left out {left_out}")
    write("plan_random.sql", sorted(found.values(), key=lambda q: (len(q), q)))


def write(name, lines):
    (HERE / name).write_text("\n".join(
        ["-- Made by gen_plan_queries.py. Don't edit: put your own queries in plan_queries.sql."] + lines) + "\n")
    print(f"{sum(1 for line in lines if line and not line.startswith('--'))} queries in {name}")


if __name__ == "__main__":
    main()
