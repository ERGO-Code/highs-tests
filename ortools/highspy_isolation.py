"""highspy must use its own HiGHS when OR-Tools, which bundles another, is in the process.

Checks what HiGHS's highspy/tests/test_ortools.py does not, for any HiGHS ref:
- highspy reports its own version in either import order, so binding to OR-Tools'
  HiGHS fails even when that one happens to run (or-tools#5246, HiGHS#3538)
- the highspy package ships no shared library besides _core, since one would share
  its name with a library of another package in the process (HiGHS#3983)
"""

import importlib.metadata
import pathlib
import re
import subprocess
import sys
import tempfile

import highspy

expected = importlib.metadata.version("highspy")
package = pathlib.Path(highspy.__file__).parent
shared = re.compile(r"\.(so(\.\d+)*|dylib|dll)$")
extra = [str(p.relative_to(package)) for p in package.rglob("*")
         if shared.search(p.name) and not p.name.startswith("_core")]
failures = [f"highspy ships shared libraries besides _core: {extra}"] if extra else []

CHECK = """
h = highspy.Highs()
h.setOptionValue("output_flag", False)
x = h.addVariable(lb=0, ub=4)
h.minimize(-x)
assert abs(h.getObjectiveValue() + 4) < 1e-6
s = pywraplp.Solver.CreateSolver("HIGHS")
v = s.NumVar(0, 4, "x")
s.Minimize(-v)
assert s.Solve() == s.OPTIMAL
print(h.version())
"""
ORDERS = {
    "highspy first": "import highspy\nfrom ortools.linear_solver import pywraplp\n",
    "ortools first": "from ortools.linear_solver import pywraplp\nimport highspy\n",
}

for name, imports in ORDERS.items():
    # A new process per order, as libraries stay loaded; -I and a temporary cwd
    # keep a highspy source directory from shadowing the installed package.
    with tempfile.TemporaryDirectory() as cwd:
        r = subprocess.run([sys.executable, "-I", "-c", imports + CHECK], cwd=cwd,
                           capture_output=True, text=True, timeout=300)
    if r.returncode != 0:
        failures.append(f"{name}: exit {r.returncode}\n{r.stderr.strip()}")
        continue
    version = r.stdout.strip().splitlines()[-1]
    print(f"{name}: highspy reports HiGHS {version}")
    if version != expected:
        failures.append(f"{name}: highspy {expected} reports HiGHS {version}")

if failures:
    sys.exit("FAIL\n" + "\n".join(failures))
print(f"OK: highspy {expected} uses its own HiGHS in both import orders")
