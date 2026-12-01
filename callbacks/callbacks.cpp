// Callback checks through HiGHS's C++ API. usage: callbacks_cpp --list | <models-dir> <test>
// Exits 0 when the test passes. simplex-overhead prints TIME,<without>,<with>,<calls>
// and leaves the verdict to run.sh.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "Highs.h"

#define CHECK(cond)                                              \
  if (!(cond)) {                                                 \
    std::printf("check failed, line %d: %s\n", __LINE__, #cond); \
    return 1;                                                    \
  }

static std::string dir;

static void load(Highs& h, const std::string& model) {
  h.setOptionValue("output_flag", false);
  if (h.readModel(dir + "/" + model) != HighsStatus::kOk) {
    std::printf("cannot read %s\n", model.c_str());
    std::exit(1);
  }
}

static double timedRun(int* calls) {  // no callback when calls is null
  Highs h;
  load(h, "transport.mps");
  h.setOptionValue("presolve", "off");
  h.setOptionValue("solver", "simplex");
  // Every iteration, as before #3851 made 100 the default. Unknown on older refs.
  h.setOptionValue("simplex_callback_frequency", 1);
  if (calls) {
    h.setCallback([calls](int, const std::string&, const HighsCallbackOutput*,
                          HighsCallbackInput*, void*) { ++*calls; },
                  nullptr);
    h.startCallback(kCallbackSimplexInterrupt);
  }
  auto start = std::chrono::steady_clock::now();
  h.run();
  std::chrono::duration<double> t = std::chrono::steady_clock::now() - start;
  if (h.getModelStatus() != HighsModelStatus::kOptimal) {
    std::printf("transport not optimal\n");
    std::exit(1);
  }
  return t.count();
}

int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]) == "--list") {
    std::printf("simplex-overhead\nsimplex-interrupt\nmip-user-solution\nlogging-callback\n");
    return 0;
  }
  if (argc != 3) {
    std::printf("usage: %s --list | <models-dir> <test>\n", argv[0]);
    return 2;
  }
  dir = argv[1];
  const std::string test = argv[2];

  if (test == "simplex-overhead") {
    double without = 1e30, with = 1e30;
    int calls = 0;
    for (int rep = 0; rep < 3; rep++) {  // min of three: the least noisy estimate
      without = std::min(without, timedRun(nullptr));
      calls = 0;
      with = std::min(with, timedRun(&calls));
    }
    std::printf("TIME,%.4f,%.4f,%d\n", without, with, calls);
    return 0;
  }

  if (test == "simplex-interrupt") {  // #2248, #2279
    Highs h;
    load(h, "transport.mps");
    h.setOptionValue("solver", "simplex");
    h.setCallback(
        [](int, const std::string&, const HighsCallbackOutput* out,
           HighsCallbackInput* in, void*) {
          if (out->simplex_iteration_count >= 100) in->user_interrupt = true;
        },
        nullptr);
    h.startCallback(kCallbackSimplexInterrupt);
    h.run();
    const HighsInt iterations = h.getInfo().simplex_iteration_count;
    std::printf("stopped after %d iterations\n", (int)iterations);
    CHECK(h.getModelStatus() == HighsModelStatus::kInterrupt);
    CHECK(iterations < 1000);
    return 0;
  }

  // The offered solution must be HiGHS's incumbent by the first interrupt check (as
  // testCallbackUserSolution in HiGHS's TestCAPI.c)
  if (test == "mip-user-solution") {
    std::ifstream sol(dir + "/split.sol");
    double objective;
    std::vector<double> x;
    CHECK(sol >> objective);
    for (double v; sol >> v;) x.push_back(v);
    Highs h;
    load(h, "split.mps");
    CHECK((HighsInt)x.size() == h.getNumCol());
    h.setOptionValue("presolve", "off");
    h.setOptionValue("mip_heuristic_run_feasibility_jump", false);
    h.setOptionValue("mip_heuristic_effort", 0.0);
    int queries = 0;
    bool interrupted = false;
    double primal_bound = 0;
    h.setCallback(
        [&](int type, const std::string&, const HighsCallbackOutput* out,
            HighsCallbackInput* in, void*) {
          if (type == kCallbackMipUserSolution && ++queries == 1)
            in->setSolution((HighsInt)x.size(), x.data());
          if (type == kCallbackMipInterrupt && queries && !interrupted) {
            interrupted = true;
            primal_bound = out->mip_primal_bound;
            in->user_interrupt = true;
          }
        },
        nullptr);
    h.startCallback(kCallbackMipUserSolution);
    h.startCallback(kCallbackMipInterrupt);
    h.run();
    std::printf("user objective %g, primal bound at interrupt %g\n", objective,
                primal_bound);
    CHECK(interrupted);
    CHECK(h.getModelStatus() == HighsModelStatus::kInterrupt);
    CHECK(primal_bound <= objective + 1e-6);
    return 0;
  }

  if (test == "logging-callback") {  // #3822
    Highs h;
    h.setOptionValue("output_flag", false);
    int messages = 0;
    h.setCallback(
        [&](int, const std::string&, const HighsCallbackOutput*, HighsCallbackInput*,
            void*) {
          double value;  // getInfoValue logs, so it can reach the log header
          ++messages;
          h.getInfoValue("objective_function_value", value);
        },
        nullptr);
    h.startCallback(kCallbackLogging);
    h.setOptionValue("output_flag", true);
    h.setOptionValue("log_to_console", false);
    CHECK(h.readModel(dir + "/split.mps") == HighsStatus::kOk);
    CHECK(h.run() == HighsStatus::kOk);
    std::printf("%d log messages\n", messages);
    CHECK(messages > 0);
    return 0;
  }

  std::printf("unknown test %s\n", test.c_str());
  return 2;
}
