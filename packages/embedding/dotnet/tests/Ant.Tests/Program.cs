using System.Diagnostics;
using Ant;
using Ant.Tests;

(string Name, Action Run)[] tests =
[
    ("library_is_resolved", Tests.LibraryIsResolved),
    ("values_round_trip", Tests.ValuesRoundTrip),
    ("objects_and_arrays", Tests.ObjectsAndArrays),
    ("errors_carry_the_thrown_value", Tests.ErrorsCarryTheThrownValue),
    ("host_functions", Tests.HostFunctions),
    ("delegates_are_released_with_their_function", Tests.DelegatesAreReleasedWithTheirFunction),
    ("heap_stored_values_survive_collection", Tests.HeapStoredValuesSurviveCollection),
    ("values_are_inert_after_their_isolate", Tests.ValuesAreInertAfterTheirIsolate),
    ("delegates_may_own_values", Tests.DelegatesMayOwnValues),
    ("promises_and_event_loop", Tests.PromisesAndEventLoop),
    ("modules", Tests.Modules),
    ("bare_isolate_with_loader", Tests.BareIsolateWithLoader),
    ("uncaught_handler", Tests.UncaughtHandler),
    ("externals", Tests.Externals),
    ("values_do_not_cross_isolates", Tests.ValuesDoNotCrossIsolates),
    ("wrong_thread_use_throws", Tests.WrongThreadUseThrows),
    ("isolates_run_on_their_own_threads", Tests.IsolatesRunOnTheirOwnThreads),
    ("finalizer_queued_handles_are_drained", Tests.FinalizerQueuedHandlesAreDrained),
    ("hot_loops_and_host_calls", Tests.HotLoopsAndHostCalls),
    ("interrupt_stops_running_scripts", Tests.InterruptStopsRunningScripts),
    ("pending_interrupts", Tests.PendingInterrupts),
    ("interrupt_needs_an_interruptible_isolate", Tests.InterruptNeedsAnInterruptibleIsolate),
    ("interrupt_after_dispose_does_nothing", Tests.InterruptAfterDisposeDoesNothing),
    ("heap_limit", Tests.HeapLimit),
    ("eval_with_a_timeout", Tests.EvalWithATimeout),
    ("eval_with_a_cancellation_token", Tests.EvalWithACancellationToken),
    ("host_functions_cannot_swallow_an_interrupt", Tests.HostFunctionsCannotSwallowAnInterrupt),
];

string? filter = args.Length > 0 ? args[0] : null;
int passed = 0;
int failed = 0;

Console.WriteLine($"ant {Isolate.Version} from {AntLibrary.Load()}");

foreach ((string name, Action run) in tests)
{
    if (filter is not null && !name.Contains(filter, StringComparison.Ordinal)) continue;
    Stopwatch watch = Stopwatch.StartNew();

    try
    {
        run();
        passed++;
        Console.WriteLine($"ok    {name} ({watch.ElapsedMilliseconds} ms)");
    }
    catch (Exception error)
    {
        failed++;
        Console.WriteLine($"FAIL  {name}: {error.GetType().Name}: {error.Message}");
        Console.WriteLine(error.StackTrace);
    }
}

Console.WriteLine($"{passed} passed, {failed} failed");
return failed == 0 && passed > 0 ? 0 : 1;
