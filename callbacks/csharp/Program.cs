// Callback checks from C#. usage: callbacks --list | <models-dir> <test>
// Exits 0 when the test passes. simplex-overhead prints TIME,<without>,<with>,<calls>
// and leaves the verdict to run.sh. Callbacks go through P/Invoke, as on refs whose
// wrapper has no callback API; cancellation-token uses the wrapper's run(CancellationToken)
// (#3843) and is listed only where the wrapper has it.
using System;
using System.Diagnostics;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Threading;
using Highs;

static class Program
{
    const string lib = "highs";
    const int kSimplexInterrupt = 1;
    // HighsCallbackDataOut: void* cbdata, int log_type, double running_time, then
    // HighsInt simplex_iteration_count (32-bit unless HiGHS is built with HIGHSINT64)
    const int simplexIterationCountOffset = 24;

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    delegate void Callback(int type, IntPtr message, IntPtr dataOut, IntPtr dataIn, IntPtr userData);

    [DllImport(lib)] static extern IntPtr Highs_create();
    [DllImport(lib)] static extern void Highs_destroy(IntPtr h);
    [DllImport(lib)] static extern int Highs_readModel(IntPtr h, string filename);
    [DllImport(lib)] static extern int Highs_setBoolOptionValue(IntPtr h, string option, int value);
    [DllImport(lib)] static extern int Highs_setIntOptionValue(IntPtr h, string option, int value);
    [DllImport(lib)] static extern int Highs_setStringOptionValue(IntPtr h, string option, string value);
    [DllImport(lib)] static extern int Highs_setCallback(IntPtr h, Callback callback, IntPtr userData);
    [DllImport(lib)] static extern int Highs_startCallback(IntPtr h, int type);
    [DllImport(lib)] static extern int Highs_run(IntPtr h);
    [DllImport(lib)] static extern int Highs_getModelStatus(IntPtr h);
    [DllImport(lib)] static extern int Highs_getIntInfoValue(IntPtr h, string info, out int value);

    static string models;

    static readonly MethodInfo runWithToken =
        typeof(HighsLpSolver).GetMethod("run", new[] { typeof(CancellationToken) });

    static IntPtr Load(string model)
    {
        IntPtr h = Highs_create();
        Highs_setBoolOptionValue(h, "output_flag", 0);
        if (Highs_readModel(h, $"{models}/{model}") != 0) throw new Exception($"cannot read {model}");
        return h;
    }

    static double TimedRun(Callback callback)
    {
        IntPtr h = Load("transport.mps");
        Highs_setStringOptionValue(h, "presolve", "off");
        Highs_setStringOptionValue(h, "solver", "simplex");
        // Every iteration, as before #3851 made 100 the default. Unknown on older refs.
        Highs_setIntOptionValue(h, "simplex_callback_frequency", 1);
        if (callback != null)
        {
            Highs_setCallback(h, callback, IntPtr.Zero);
            Highs_startCallback(h, kSimplexInterrupt);
        }
        var watch = Stopwatch.StartNew();
        Highs_run(h);
        double t = watch.Elapsed.TotalSeconds;
        if ((HighsModelStatus)Highs_getModelStatus(h) != HighsModelStatus.kOptimal)
            throw new Exception("transport not optimal");
        Highs_destroy(h);
        GC.KeepAlive(callback);
        return t;
    }

    static void Check(bool condition, [CallerArgumentExpression("condition")] string what = null)
    {
        if (!condition) throw new Exception($"check failed: {what}");
    }

    static int Main(string[] args)
    {
        var tests = new[] { "simplex-overhead", "simplex-interrupt" }
            .Concat(runWithToken != null ? new[] { "cancellation-token" } : new string[0]);
        if (args.Length == 1 && args[0] == "--list")
        {
            Console.WriteLine(string.Join("\n", tests));
            return 0;
        }
        if (args.Length != 2)
        {
            Console.WriteLine("usage: callbacks --list | <models-dir> <test>");
            return 2;
        }
        models = args[0];
        switch (args[1])
        {
            case "simplex-overhead":
            {
                int calls = 0;
                Callback count = (type, message, dataOut, dataIn, userData) => calls++;
                double without = double.MaxValue, with = double.MaxValue;
                for (int rep = 0; rep < 3; rep++) // min of three: the least noisy estimate
                {
                    without = Math.Min(without, TimedRun(null));
                    calls = 0;
                    with = Math.Min(with, TimedRun(count));
                }
                Console.WriteLine($"TIME,{without:F4},{with:F4},{calls}");
                return 0;
            }
            case "simplex-interrupt": // #2248, #2279
            {
                IntPtr h = Load("transport.mps");
                Highs_setStringOptionValue(h, "solver", "simplex");
                Callback stop = (type, message, dataOut, dataIn, userData) =>
                {
                    if (Marshal.ReadInt32(dataOut, simplexIterationCountOffset) >= 100)
                        Marshal.WriteInt32(dataIn, 1); // user_interrupt, the first field
                };
                Highs_setCallback(h, stop, IntPtr.Zero);
                Highs_startCallback(h, kSimplexInterrupt);
                Highs_run(h);
                Highs_getIntInfoValue(h, "simplex_iteration_count", out int iterations);
                Console.WriteLine($"stopped after {iterations} iterations");
                Check((HighsModelStatus)Highs_getModelStatus(h) == HighsModelStatus.kInterrupt);
                Check(iterations < 1000);
                GC.KeepAlive(stop);
                return 0;
            }
            case "cancellation-token": // #3843, through the wrapper
            {
                var solver = new HighsLpSolver();
                solver.setOptionValue("output_flag", "false");
                solver.setOptionValue("solver", "simplex");
                Check(solver.readModel($"{models}/transport.mps") == HighsStatus.kOk);
                using var cancel = new CancellationTokenSource();
                cancel.Cancel(); // already cancelled: the first interrupt check stops it
                var status = (HighsStatus)runWithToken.Invoke(solver, new object[] { cancel.Token });
                Console.WriteLine($"run returned {status}, model status {solver.GetModelStatus()}");
                Check(solver.GetModelStatus() == HighsModelStatus.kInterrupt);
                // The same instance must solve again without the token (#3843)
                Check(solver.run() == HighsStatus.kOk);
                Check(solver.GetModelStatus() == HighsModelStatus.kOptimal);
                solver.Dispose();
                return 0;
            }
        }
        Console.WriteLine($"unknown test {args[1]}");
        return 2;
    }
}
