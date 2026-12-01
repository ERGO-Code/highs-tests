"""Callback checks through highspy. usage: python callbacks.py --list | <models-dir> <test>
Exits 0 when the test passes. simplex-overhead prints TIME,<without>,<with>,<calls>
and leaves the verdict to run.sh."""
import sys
import time

import highspy

TESTS = ["simplex-overhead", "simplex-interrupt", "mip-user-solution", "logging-callback",
         "handle-user-interrupt"]


def load(model):
    h = highspy.Highs()
    h.setOptionValue("output_flag", False)
    assert h.readModel(f"{models}/{model}") == highspy.HighsStatus.kOk, model
    return h


def timed_run(count=None):
    h = load("transport.mps")
    h.setOptionValue("presolve", "off")
    h.setOptionValue("solver", "simplex")
    # Every iteration, as before #3851 made 100 the default. Unknown on older refs.
    h.setOptionValue("simplex_callback_frequency", 1)
    if count:
        h.cbSimplexInterrupt += count
    start = time.perf_counter()
    h.run()
    t = time.perf_counter() - start
    assert h.getModelStatus() == highspy.HighsModelStatus.kOptimal
    return t


def simplex_overhead():
    calls = 0

    def count(e):
        nonlocal calls
        calls += 1
    without = with_ = float("inf")
    for _ in range(3):  # min of three: the least noisy estimate
        without = min(without, timed_run())
        calls = 0
        with_ = min(with_, timed_run(count))
    print(f"TIME,{without:.4f},{with_:.4f},{calls}")


def simplex_interrupt():  # #2248, #2279
    h = load("transport.mps")
    h.setOptionValue("solver", "simplex")

    def stop(e):
        if e.data_out.simplex_iteration_count >= 100:
            e.interrupt()
    h.cbSimplexInterrupt += stop
    h.run()
    iterations = h.getInfo().simplex_iteration_count
    print(f"stopped after {iterations} iterations")
    assert h.getModelStatus() == highspy.HighsModelStatus.kInterrupt
    assert iterations < 1000


def mip_user_solution():
    """The offered solution must be HiGHS's incumbent by the first interrupt check (as
    testCallbackUserSolution in HiGHS's TestCAPI.c)"""
    objective, *x = (float(v) for v in open(f"{models}/split.sol"))
    h = load("split.mps")
    assert len(x) == h.getNumCol()
    h.setOptionValue("presolve", "off")
    h.setOptionValue("mip_heuristic_run_feasibility_jump", False)
    h.setOptionValue("mip_heuristic_effort", 0.0)
    queries, bound, offer_status = 0, None, None

    def offer(e):
        nonlocal queries, offer_status
        queries += 1
        if queries == 1:
            offer_status = e.data_in.setSolution(x)

    def stop(e):
        nonlocal bound
        if queries and bound is None:
            bound = e.data_out.mip_primal_bound
            e.interrupt()
    h.cbMipUserSolution += offer
    h.cbMipInterrupt += stop
    h.run()
    print(f"user objective {objective}, primal bound at interrupt {bound}")
    assert offer_status == highspy.HighsStatus.kOk, offer_status
    assert h.getModelStatus() == highspy.HighsModelStatus.kInterrupt
    assert bound <= objective + 1e-6


def logging_callback():  # #3822
    h = highspy.Highs()
    h.setOptionValue("output_flag", False)
    messages = 0

    def log(e):
        nonlocal messages
        messages += 1
        h.getInfoValue("objective_function_value")  # logs, so it can reach the log header
    h.cbLogging += log
    h.setOptionValue("output_flag", True)
    h.setOptionValue("log_to_console", False)
    assert h.readModel(f"{models}/split.mps") == highspy.HighsStatus.kOk
    assert h.run() == highspy.HighsStatus.kOk
    print(f"{messages} log messages")
    assert messages > 0


def handle_user_interrupt():  # #3251: setting it twice must not subscribe twice
    h = highspy.Highs()
    h.HandleUserInterrupt = True
    h.HandleUserInterrupt = True
    assert len(h.cbSimplexInterrupt.callbacks) == 1, h.cbSimplexInterrupt.callbacks
    h.HandleUserInterrupt = False
    assert len(h.cbSimplexInterrupt.callbacks) == 0, h.cbSimplexInterrupt.callbacks


if sys.argv[1:] == ["--list"]:
    print("\n".join(TESTS))
    sys.exit(0)
models, test = sys.argv[1:]
assert test in TESTS, f"unknown test {test}"
globals()[test.replace("-", "_")]()
