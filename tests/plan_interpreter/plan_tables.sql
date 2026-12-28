-- The data for the plan tests. After a change, run tests/gen_plan_corpus.py again.
-- Only integer, bigint, boolean, text and numeric columns.
--
-- On purpose: NULLs everywhere, duplicate values, users without orders, orders without a user,
-- and a table with no rows.

CREATE TABLE users (id int, name text, age int, active boolean);
INSERT INTO users VALUES
  (1, 'Ana', 30, true),
  (2, 'Bob', 25, false),
  (3, 'Cat', 30, NULL),
  (4, NULL, NULL, true),
  (5, 'Eve', 41, true),
  (6, 'ana', 5, false);

CREATE TABLE orders (id int, user_id int, total int, note text);
INSERT INTO orders VALUES
  (1, 1, 10, 'first'),
  (2, 1, 20, NULL),
  (3, 2, 20, 'x'),
  (4, NULL, 5, 'lost'),
  (5, 9, 30, 'gone'),
  (6, 5, NULL, '18'),
  (7, 5, 41, 'first'),
  (8, 3, 30, 'c');

CREATE TABLE customer (id int, age int);
INSERT INTO customer VALUES (1, 30), (5, 41), (6, NULL), (7, 30);

CREATE TABLE no_rows (id int, x int);
