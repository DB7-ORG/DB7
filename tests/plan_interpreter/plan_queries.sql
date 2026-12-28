-- One query per line. After a change, run tests/gen_plan_corpus.py again.
-- Queries that the transformer doesn't support yet are fine: they are skipped until it does.
-- Rows are compared without their order, so ORDER BY only matters together with LIMIT.

-- subqueries without FROM
SELECT c.id,(SELECT c1.age) a FROM customer c JOIN customer c1 ON c1.id = c.id WHERE c.id = 5
SELECT c.id,(SELECT 5 WHERE c.id = 6) a FROM customer c JOIN customer c1 ON c1.id = c.id WHERE c.id = 5 AND EXISTS(SELECT 1)
SELECT c.id,(SELECT 5 WHERE c.id = 6) a FROM customer c
SELECT (SELECT 1)
SELECT (SELECT 1 WHERE 1 = 2)
SELECT 1 WHERE EXISTS (SELECT 1 WHERE 1 = 2)
SELECT (SELECT (SELECT 7))

-- scalar subqueries
SELECT id, (SELECT max(total) FROM orders) FROM users
SELECT id, (SELECT max(o.total) FROM orders o WHERE o.user_id = u.id) FROM users u
SELECT id, (SELECT count(*) FROM orders o WHERE o.user_id = u.id) FROM users u
SELECT id, (SELECT x FROM no_rows) FROM users
SELECT id, (SELECT o.total FROM orders o WHERE o.user_id = u.id) FROM users u
SELECT id, (SELECT o.total FROM orders o WHERE o.user_id = u.id) FROM users u WHERE id > 5
SELECT (SELECT total FROM orders)
SELECT (SELECT total FROM orders) FROM no_rows
SELECT id FROM users u WHERE age > (SELECT avg(age) FROM users)
SELECT id FROM users u WHERE age = (SELECT max(v.age) FROM users v WHERE v.active = u.active)
SELECT id FROM users u WHERE u.age::bigint = (SELECT u.age) + 0
SELECT id FROM users u WHERE (SELECT count(*) FROM orders o WHERE o.user_id = u.id) = 0
SELECT id, (SELECT u.age + o.total FROM orders o WHERE o.id = u.id) FROM users u
SELECT id, (SELECT 1 FROM no_rows) + 1 FROM users
SELECT (SELECT max(id) FROM users) + (SELECT max(id) FROM orders)
SELECT id, (SELECT (SELECT u.age + o.total) FROM orders o WHERE o.id = u.id) FROM users u
SELECT id, (SELECT (SELECT u.age) FROM orders o WHERE o.id = u.id) FROM users u

-- EXISTS
SELECT id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)
SELECT id FROM users u WHERE NOT EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)
SELECT id FROM users u WHERE NOT EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id) OR u.age > 30
SELECT id, EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id) FROM users u
SELECT id, EXISTS (SELECT 1 FROM orders o WHERE o.total = u.age) FROM users u
SELECT id, NOT EXISTS (SELECT NULL FROM orders o WHERE o.total = u.age) FROM users u
SELECT id FROM users WHERE EXISTS (SELECT 1 FROM no_rows)
SELECT id FROM users WHERE EXISTS (SELECT max(id) FROM no_rows)
SELECT id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE EXISTS (SELECT 1 FROM customer c WHERE c.id = u.id))
SELECT id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE EXISTS (SELECT 1 FROM customer c WHERE c.id = u.id AND c.age = o.total))
SELECT id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id AND o.total > (SELECT avg(total) FROM orders p WHERE p.user_id = o.user_id))
SELECT id FROM users u WHERE EXISTS (SELECT 1 FROM (SELECT o.id FROM orders o WHERE o.user_id = u.id) d)
SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders u WHERE u.id = 7) AND u.id < 3

-- several subqueries, where mixing up two results changes the answer
SELECT id, (SELECT 11), (SELECT 22) + (SELECT max(age) FROM customer), EXISTS (SELECT 33) FROM users WHERE EXISTS (SELECT 44) AND age > (SELECT 26)
SELECT id FROM users WHERE id > (SELECT 2) AND id < (SELECT 5)
SELECT id, EXISTS (SELECT 1 FROM no_rows), EXISTS (SELECT 1 FROM users) FROM users
SELECT id, (SELECT min(total) FROM orders o WHERE o.user_id = u.id), (SELECT max(total) FROM orders o WHERE o.user_id = u.id) FROM users u
SELECT d.p, d.q FROM (SELECT (SELECT 66) p, (SELECT 77) q FROM users) d

-- IN with a subquery
SELECT id FROM users WHERE id IN (SELECT user_id FROM orders)
SELECT id FROM users WHERE id NOT IN (SELECT user_id FROM orders)
SELECT id FROM users WHERE id NOT IN (SELECT user_id FROM orders WHERE user_id IS NOT NULL)
SELECT id, id IN (SELECT user_id FROM orders) FROM users
SELECT id, age IN (SELECT x FROM no_rows) FROM users
SELECT id FROM users u WHERE u.age IN (SELECT o.total FROM orders o WHERE o.user_id = u.id)
SELECT id, u.age NOT IN (SELECT o.total FROM orders o WHERE o.user_id = u.id) FROM users u

-- subqueries inside CASE, GROUP BY, aggregates and ON
SELECT id, CASE WHEN EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id) THEN 'yes' ELSE 'no' END FROM users u
SELECT count(*) FROM users u GROUP BY (SELECT u.active)
SELECT sum((SELECT max(total) FROM orders o WHERE o.user_id = u.id)) FROM users u
SELECT u.id, o.id FROM users u JOIN orders o ON o.user_id = u.id AND o.total = (SELECT max(total) FROM orders)

-- joins
SELECT u.id, o.id FROM users u JOIN orders o ON o.user_id = u.id
SELECT u.id, o.id FROM users u LEFT JOIN orders o ON o.user_id = u.id
SELECT u.id, o.id FROM users u RIGHT JOIN orders o ON o.user_id = u.id
SELECT u.id, o.id FROM users u FULL JOIN orders o ON o.user_id = u.id
SELECT u.id, o.id FROM users u LEFT JOIN orders o ON o.user_id = u.id AND o.total > 15
SELECT u.id, o.id FROM users u LEFT JOIN orders o ON o.user_id = u.id WHERE o.total > 15
SELECT u.id, o.id FROM users u, orders o WHERE o.user_id = u.id
SELECT u.id, c.id FROM users u CROSS JOIN customer c
SELECT u.id, n.id FROM users u LEFT JOIN no_rows n ON n.id = u.id
SELECT u.id, n.x FROM no_rows n RIGHT JOIN users u ON n.id = u.id
SELECT u.id, n.x FROM no_rows n FULL JOIN users u ON n.id = u.id
SELECT u.id, o.id, c.id FROM users u LEFT JOIN orders o ON o.user_id = u.id RIGHT JOIN customer c ON c.id = u.id
SELECT u.id, o.id, c.id FROM users u FULL JOIN orders o ON o.user_id = u.id, customer c WHERE c.id = 1
SELECT u.id, d.t FROM users u LEFT JOIN (SELECT user_id, sum(total) AS t FROM orders GROUP BY user_id) d ON d.user_id = u.id
SELECT a.id, b.id FROM users a JOIN users b ON a.age = b.age

-- aggregates
SELECT count(*), count(age), sum(age), min(age), max(age), avg(age) FROM users
SELECT count(*), count(x), sum(x), min(x), max(x), avg(x) FROM no_rows
SELECT count(*) FROM no_rows GROUP BY id
SELECT age, count(*) FROM users GROUP BY age
SELECT active, count(*), sum(age) FROM users GROUP BY active
SELECT count(DISTINCT age), sum(DISTINCT age) FROM users
SELECT age + 1, count(*) FROM users GROUP BY age + 1
SELECT user_id, sum(total) FROM orders GROUP BY user_id HAVING count(*) > 1
SELECT count(*) FROM users HAVING count(*) > 100
SELECT u.id, count(o.id) FROM users u LEFT JOIN orders o ON o.user_id = u.id GROUP BY u.id
SELECT age, count(*) FROM users GROUP BY age HAVING count(*) > (SELECT count(*) FROM no_rows)
SELECT age, (SELECT max(id) FROM orders) FROM users GROUP BY age
SELECT age, (SELECT count(*) FROM orders o WHERE o.total = u.age) FROM users u GROUP BY age
SELECT u.age FROM users u GROUP BY u.age HAVING EXISTS (SELECT 1 FROM orders o WHERE o.total < sum(u.age))
SELECT u.age, (SELECT max(o.total) + count(u.id) FROM orders o) FROM users u GROUP BY u.age
SELECT (SELECT count(u.id)) FROM users u
SELECT (SELECT sum(u.age) FROM no_rows) FROM users u

-- DISTINCT
SELECT DISTINCT age FROM users
SELECT DISTINCT age, active FROM users
SELECT DISTINCT count(*) FROM users GROUP BY age
SELECT DISTINCT (SELECT max(age) FROM customer) + u.age AS x FROM users u
SELECT count(*) FROM (SELECT DISTINCT age FROM users) d

-- subqueries in FROM
SELECT * FROM (SELECT id, age FROM users) d
SELECT d.x FROM (SELECT id, (SELECT max(age) FROM customer) x FROM users) d WHERE d.x > 1
SELECT d.a FROM (SELECT age + 1 AS a FROM users) d WHERE d.a > 30
SELECT d.age, e.age FROM (SELECT age FROM users) d, (SELECT age FROM customer) e WHERE d.age = e.age
SELECT max(d.c) FROM (SELECT count(*) AS c FROM users GROUP BY age) d
SELECT * FROM (SELECT * FROM (SELECT id AS x FROM users) a) b WHERE x > 3
SELECT * FROM (SELECT count(*) FROM users) d
SELECT * FROM (SELECT id, age + 1 FROM users) d
SELECT * FROM (SELECT id AS a, age AS a FROM users) d
SELECT * FROM (SELECT id, name, age, active, id + 1, age + 1, 7, name FROM users) d
SELECT d.* FROM no_rows n RIGHT JOIN (SELECT id, age + 1 FROM users) d ON n.id = d.id
SELECT n.id, d.* FROM users n LEFT JOIN (SELECT count(*), max(x), x FROM no_rows GROUP BY x) d ON d.x = n.id
SELECT 1 FROM (SELECT age + 1 FROM users) d
SELECT u.id, r.total FROM users u, LATERAL (SELECT total FROM orders o WHERE o.user_id = u.id) r
SELECT u.id, r.total FROM users u LEFT JOIN LATERAL (SELECT total FROM orders o WHERE o.user_id = u.id) r ON true

-- NULLs and expressions
SELECT id FROM users WHERE age > 25 OR active
SELECT id FROM users WHERE NOT (age > 25)
SELECT id, age = 30, age IS NULL, age IS DISTINCT FROM 30 FROM users
SELECT id, COALESCE(name, 'none'), NULLIF(age, 30) FROM users
SELECT id, CASE WHEN age > 29 THEN 'old' WHEN age > 10 THEN 'young' END FROM users
SELECT id FROM users WHERE name LIKE 'A%' OR name LIKE '_ob'
SELECT id, age IN (30, 41), age NOT IN (30, NULL) FROM users
SELECT id, age / 7, age % 7, -age, age / 2.0 FROM users
SELECT id, name || '!' FROM users
SELECT 1 / (age - 30) FROM users
SELECT id FROM users WHERE id BETWEEN 2 AND 4

-- ORDER BY and LIMIT
SELECT id FROM users ORDER BY id LIMIT 2
SELECT id FROM users ORDER BY id DESC LIMIT 2 OFFSET 1
SELECT id, (SELECT o.total FROM orders o WHERE o.user_id = u.id ORDER BY o.id LIMIT 1) FROM users u

-- subqueries in ON
SELECT u.id, o.id FROM users u JOIN orders o ON o.user_id = u.id AND EXISTS (SELECT 1 FROM customer c WHERE c.id = u.id AND c.age = o.total)
SELECT u.id, o.id FROM users u JOIN orders o ON o.user_id = u.id AND o.total > (SELECT 15) LEFT JOIN customer c ON c.id = u.id
SELECT c.id, d.uid FROM customer c LEFT JOIN (SELECT u.id AS uid FROM users u JOIN orders o ON o.user_id = u.id AND EXISTS (SELECT 1 WHERE o.total > 15)) d ON d.uid = c.id
SELECT u.id, o.id FROM users u LEFT JOIN orders o ON o.user_id = u.id AND EXISTS (SELECT 1 FROM customer c WHERE c.id = u.id)
SELECT u.id, o.id FROM users u LEFT JOIN orders o ON o.user_id = u.id AND EXISTS (SELECT 1 FROM customer c WHERE c.id = u.id AND c.age = o.total)
SELECT u.id, o.id FROM users u LEFT JOIN orders o ON o.user_id = u.id AND EXISTS (SELECT 1)
SELECT u.id, o.id FROM users u LEFT JOIN orders o ON o.user_id = u.id AND NOT EXISTS (SELECT 1)
SELECT u.id, o.id FROM users u LEFT JOIN orders o ON o.user_id = u.id AND EXISTS (SELECT 1 FROM customer c WHERE c.age = o.total)
SELECT u.id, o.id FROM users u LEFT JOIN orders o ON o.user_id = u.id AND o.total = (SELECT max(p.total) FROM orders p WHERE p.user_id = u.id)
SELECT u.id, o.id FROM users u LEFT JOIN orders o ON o.user_id = u.id OR o.total = (SELECT c.age FROM customer c WHERE c.id = u.id)
SELECT u.id, o.id FROM users u LEFT JOIN orders o ON o.id = (SELECT p.id FROM orders p WHERE p.user_id = u.id)
SELECT u.id, o.id FROM users u RIGHT JOIN orders o ON o.user_id = u.id AND EXISTS (SELECT 1 FROM customer c WHERE c.id = u.id AND c.age = o.total)
SELECT u.id, o.id FROM users u RIGHT JOIN orders o ON o.user_id = u.id AND o.total > (SELECT avg(total) FROM orders)
SELECT u.id, o.id FROM users u RIGHT JOIN orders o ON o.user_id = u.id AND NOT EXISTS (SELECT 1 FROM customer c WHERE c.id = u.id)
SELECT u.id, o.id FROM users u FULL JOIN orders o ON o.user_id = u.id AND o.total > (SELECT avg(total) FROM orders)
SELECT u.id, o.id FROM users u FULL JOIN orders o ON o.user_id = u.id AND EXISTS (SELECT 1 FROM customer c WHERE c.id = u.id)
SELECT u.id, o.id, c.id FROM users u LEFT JOIN orders o ON o.user_id = u.id AND EXISTS (SELECT 1 WHERE o.total > u.age) LEFT JOIN customer c ON c.id = u.id AND EXISTS (SELECT 1 WHERE o.id IS NULL)
SELECT u.id, d.a, d.b FROM users u LEFT JOIN (SELECT o.user_id AS a, c.id AS b FROM orders o LEFT JOIN customer c ON c.id = o.user_id AND EXISTS (SELECT 1 WHERE c.age > o.total)) d ON d.a = u.id
SELECT u.id, o.id FROM users u LEFT JOIN orders o ON EXISTS (SELECT 1 FROM no_rows n WHERE n.id = u.id AND n.x = o.id)
SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o LEFT JOIN customer c ON c.id = o.user_id AND EXISTS (SELECT 1 WHERE c.age = u.age) WHERE c.id IS NOT NULL)
SELECT u.id, count(o.id) FROM users u LEFT JOIN orders o ON o.user_id = u.id AND EXISTS (SELECT 1 WHERE o.total > u.age) GROUP BY u.id
