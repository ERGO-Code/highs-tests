"""Writes the models the callback tests read, into <dir>:

transport.mps: an LP of 150,000 columns and 13,000 rows, the size class of HiGHS #3850, where the
  cost of a C API callback call grows with the number of columns.
split.mps, split.sol: a market-split MIP (A x = A x*, x binary), and the objective of x*
  then x*, one value a line. With the MIP heuristics off, HiGHS finds no solution of its own early, so
  an early incumbent can only be one a callback gave it (as HiGHS's TestCAPI.c).

usage: python gen_models.py <dir>
"""
import os
import random
import sys

out = sys.argv[1]
rng = random.Random(3850)  # same models on every platform

# Each sink reachable from k sources: many rows, so many simplex iterations
m, n, k = 3000, 10000, 15
supply = [rng.randint(1500, 3500) for _ in range(m)]
demand = [rng.randint(20, 60) for _ in range(n)]
with open(os.path.join(out, "transport.mps"), "w") as f:
    f.write("NAME transport\nROWS\n N cost\n")
    f.writelines(f" L s{i}\n" for i in range(m))
    f.writelines(f" G d{j}\n" for j in range(n))
    f.write("COLUMNS\n")
    for j in range(n):
        for i in rng.sample(range(m), k):
            f.write(f" x{i}_{j} cost {rng.randint(1, 1000)} s{i} 1\n x{i}_{j} d{j} 1\n")
    f.write("RHS\n")
    f.writelines(f" rhs s{i} {s}\n" for i, s in enumerate(supply))
    f.writelines(f" rhs d{j} {d}\n" for j, d in enumerate(demand))
    f.write("ENDATA\n")

cols, rows = 30, 4
x = [rng.randint(0, 1) for _ in range(cols)]
a = [[rng.randint(0, 99) for _ in range(cols)] for _ in range(rows)]
cost = [rng.randint(1, 100) for _ in range(cols)]
with open(os.path.join(out, "split.mps"), "w") as f:
    f.write("NAME split\nROWS\n N cost\n")
    f.writelines(f" E r{i}\n" for i in range(rows))
    f.write("COLUMNS\n M1 'MARKER' 'INTORG'\n")
    for j in range(cols):
        f.write(f" x{j} cost {cost[j]}\n")
        f.writelines(f" x{j} r{i} {a[i][j]}\n" for i in range(rows))
    f.write(" M2 'MARKER' 'INTEND'\nRHS\n")
    f.writelines(f" rhs r{i} {sum(v * xj for v, xj in zip(a[i], x))}\n" for i in range(rows))
    f.write("BOUNDS\n")
    f.writelines(f" UP bnd x{j} 1\n" for j in range(cols))
    f.write("ENDATA\n")
with open(os.path.join(out, "split.sol"), "w") as f:
    f.write(f"{sum(c * v for c, v in zip(cost, x))}\n")
    f.writelines(f"{v}\n" for v in x)
