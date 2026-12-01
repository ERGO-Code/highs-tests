/* Callback checks through HiGHS's C API. usage: callbacks_c --list | <models-dir> <test>
   Exits 0 when the test passes. simplex-overhead prints TIME,<without>,<with>,<calls>
   and leaves the verdict to run.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "interfaces/highs_c_api.h"

static const char* tests[] = {"simplex-overhead",  "simplex-interrupt",
                              "mip-interrupt",     "mip-user-solution",
                              "mip-user-solution-sparse", "logging-callback"};
static char path[4096];

#define CHECK(cond)                                         \
  if (!(cond)) {                                            \
    printf("check failed, line %d: %s\n", __LINE__, #cond); \
    return 1;                                               \
  }

static void* load(const char* dir, const char* model) {
  void* h = Highs_create();
  Highs_setBoolOptionValue(h, "output_flag", 0);
  snprintf(path, sizeof path, "%s/%s", dir, model);
  if (Highs_readModel(h, path) != kHighsStatusOk) {
    printf("cannot read %s\n", path);
    exit(1);
  }
  return h;
}

static double now(void) {
  struct timespec t;
  timespec_get(&t, TIME_UTC);
  return t.tv_sec + 1e-9 * t.tv_nsec;
}

static void countCalls(int type, const char* message, const HighsCallbackDataOut* out,
                       HighsCallbackDataIn* in, void* calls) {
  ++*(int*)calls;
}

static void stopAt100(int type, const char* message, const HighsCallbackDataOut* out,
                      HighsCallbackDataIn* in, void* unused) {
  if (out->simplex_iteration_count >= 100) in->user_interrupt = 1;
}

static void stopAtOnce(int type, const char* message, const HighsCallbackDataOut* out,
                       HighsCallbackDataIn* in, void* stopped) {
  *(int*)stopped = 1;
  in->user_interrupt = 1;
}

static int log_messages;
static void logGetter(int type, const char* message, const HighsCallbackDataOut* out,
                      HighsCallbackDataIn* in, void* highs) {
  double value;  // #3822: a getter that logs must not hang here
  log_messages++;
  Highs_getDoubleInfoValue(highs, "objective_function_value", &value);
}

typedef struct {
  int num_col;
  double x[1000];
  int sparse;  // hand the solution over in two sparse calls (#3821)
  int queries;
  int interrupted;
  double primal_bound;
} Offer;

static void offerSolution(int type, const char* message, const HighsCallbackDataOut* out,
                          HighsCallbackDataIn* in, void* data) {
  Offer* d = (Offer*)data;
  if (type == kHighsCallbackCallbackMipUserSolution && ++d->queries == 1) {
    if (d->sparse) {
      HighsInt index[1000];
      const int half = d->num_col / 2;
      for (int i = 0; i < d->num_col; i++) index[i] = i;
      Highs_setCallbackSparseSolution(in, half, index, d->x);
      Highs_setCallbackSparseSolution(in, d->num_col - half, index + half, d->x + half);
    } else {
      Highs_setCallbackSolution(in, d->num_col, d->x);
    }
  }
  // Stop at the first check after the offer, before HiGHS can find a solution itself
  if (type == kHighsCallbackMipInterrupt && d->queries && !d->interrupted) {
    d->interrupted = 1;
    d->primal_bound = out->mip_primal_bound;
    in->user_interrupt = 1;
  }
}

static double timedRun(const char* dir, int* calls) {  // no callback when calls is NULL
  void* h = load(dir, "transport.mps");
  Highs_setStringOptionValue(h, "presolve", "off");
  Highs_setStringOptionValue(h, "solver", "simplex");
  // Every iteration, as before #3851 made 100 the default. Unknown on older refs.
  Highs_setIntOptionValue(h, "simplex_callback_frequency", 1);
  if (calls) {
    Highs_setCallback(h, countCalls, calls);
    Highs_startCallback(h, kHighsCallbackSimplexInterrupt);
  }
  double t = now();
  Highs_run(h);
  t = now() - t;
  if (Highs_getModelStatus(h) != kHighsModelStatusOptimal) {
    printf("transport not optimal\n");
    exit(1);
  }
  Highs_destroy(h);
  return t;
}

// The offered solution must be HiGHS's incumbent by the first interrupt check (as
// testCallbackUserSolution in HiGHS's TestCAPI.c)
static int userSolution(const char* dir, int sparse) {
  Offer d = {0};
  double objective;
  d.sparse = sparse;
  snprintf(path, sizeof path, "%s/split.sol", dir);
  FILE* f = fopen(path, "r");
  CHECK(f && fscanf(f, "%lf", &objective) == 1);
  while (d.num_col < 1000 && fscanf(f, "%lf", &d.x[d.num_col]) == 1) d.num_col++;
  fclose(f);
  void* h = load(dir, "split.mps");
  CHECK(d.num_col == Highs_getNumCol(h));
  Highs_setStringOptionValue(h, "presolve", "off");
  Highs_setBoolOptionValue(h, "mip_heuristic_run_feasibility_jump", 0);
  Highs_setDoubleOptionValue(h, "mip_heuristic_effort", 0);
  Highs_setCallback(h, offerSolution, &d);
  Highs_startCallback(h, kHighsCallbackCallbackMipUserSolution);
  Highs_startCallback(h, kHighsCallbackMipInterrupt);
  Highs_run(h);
  printf("user objective %g, primal bound at interrupt %g\n", objective, d.primal_bound);
  CHECK(d.interrupted);
  CHECK(Highs_getModelStatus(h) == kHighsModelStatusInterrupt);
  CHECK(d.primal_bound <= objective + 1e-6);
  Highs_destroy(h);
  return 0;
}

int main(int argc, char** argv) {
  if (argc == 2 && !strcmp(argv[1], "--list")) {
    for (size_t i = 0; i < sizeof tests / sizeof *tests; i++) printf("%s\n", tests[i]);
    return 0;
  }
  if (argc != 3) {
    printf("usage: %s --list | <models-dir> <test>\n", argv[0]);
    return 2;
  }
  const char *dir = argv[1], *test = argv[2];

  if (!strcmp(test, "simplex-overhead")) {
    double without = 1e30, with = 1e30, t;
    int calls = 0;
    for (int rep = 0; rep < 3; rep++) {  // min of three: the least noisy estimate
      t = timedRun(dir, NULL);
      if (t < without) without = t;
      calls = 0;
      t = timedRun(dir, &calls);
      if (t < with) with = t;
    }
    printf("TIME,%.4f,%.4f,%d\n", without, with, calls);
    return 0;
  }

  if (!strcmp(test, "simplex-interrupt")) {  // #2248, #2279
    void* h = load(dir, "transport.mps");
    HighsInt iterations;
    Highs_setStringOptionValue(h, "solver", "simplex");
    Highs_setCallback(h, stopAt100, NULL);
    Highs_startCallback(h, kHighsCallbackSimplexInterrupt);
    Highs_run(h);
    Highs_getIntInfoValue(h, "simplex_iteration_count", &iterations);
    printf("stopped after %d iterations\n", (int)iterations);
    CHECK(Highs_getModelStatus(h) == kHighsModelStatusInterrupt);
    CHECK(iterations < 1000);
    Highs_destroy(h);
    return 0;
  }

  if (!strcmp(test, "mip-interrupt")) {
    void* h = load(dir, "split.mps");
    int stopped = 0;
    Highs_setCallback(h, stopAtOnce, &stopped);
    Highs_startCallback(h, kHighsCallbackMipInterrupt);
    Highs_run(h);
    CHECK(stopped);
    CHECK(Highs_getModelStatus(h) == kHighsModelStatusInterrupt);
    Highs_destroy(h);
    return 0;
  }

  if (!strcmp(test, "mip-user-solution")) return userSolution(dir, 0);  // #3381
  if (!strcmp(test, "mip-user-solution-sparse")) return userSolution(dir, 1);

  if (!strcmp(test, "logging-callback")) {  // #2429, #3822
    void* h = Highs_create();
    Highs_setBoolOptionValue(h, "output_flag", 0);
    Highs_setCallback(h, logGetter, h);
    Highs_startCallback(h, kHighsCallbackLogging);
    Highs_setBoolOptionValue(h, "output_flag", 1);
    Highs_setBoolOptionValue(h, "log_to_console", 0);
    snprintf(path, sizeof path, "%s/split.mps", dir);
    CHECK(Highs_readModel(h, path) == kHighsStatusOk);
    CHECK(Highs_run(h) == kHighsStatusOk);
    printf("%d log messages\n", log_messages);
    CHECK(log_messages > 0);
    Highs_destroy(h);
    return 0;
  }

  printf("unknown test %s\n", test);
  return 2;
}
