using System.Collections.Concurrent;
using System.Runtime.InteropServices;
using System.Text;

namespace Ant;

public sealed unsafe class Isolate : IDisposable
{
    private readonly ConcurrentQueue<uint> _released = new();
    private readonly Lock _gate = new();
    private readonly int _threadId;
    private nint _raw;
    private nint _interruptTarget;
    private byte** _argv;
    private int _argc;
    private int _depth;
    private GCHandle _self;
    private IModuleLoader? _loader;
    private Action<Value?, Value>? _uncaught;

    public Isolate() : this(new IsolateOptions())
    {
    }

    public Isolate(IsolateOptions options)
    {
        ArgumentNullException.ThrowIfNull(options);
        _threadId = Environment.CurrentManagedThreadId;

        IReadOnlyList<string> arguments = options.Arguments ?? [];
        foreach (string argument in arguments)
        {
            if (argument is null || argument.Contains('\0'))
                throw new ArgumentException("Isolate arguments must be strings without NUL characters.", nameof(options));
        }

        if (options.HeapLimit < 0)
            throw new ArgumentException("An isolate heap limit must not be negative.", nameof(options));

        try
        {
            if (arguments.Count > 0)
            {
                _argv = (byte**)NativeMemory.AllocZeroed((nuint)arguments.Count + 1, (nuint)sizeof(byte*));
                for (int index = 0; index < arguments.Count; index++)
                {
                    _argv[index] = (byte*)Marshal.StringToCoTaskMemUTF8(arguments[index]);
                    _argc = index + 1;
                }
            }

            NativeOptions native = new()
            {
                Flags = (options.Bare ? Native.Bare : 0) | (options.Web ? Native.Web : 0) | (options.Interruptible ? Native.Interruptible : 0),
                Argc = _argc,
                Argv = _argv,
                HeapLimit = checked((nuint)options.HeapLimit),
            };

            _raw = Native.Ant_Embed_Create(&native);
            if (_raw == 0) throw new InvalidOperationException("Ant failed to create an isolate.");
        }
        catch
        {
            FreeArguments();
            throw;
        }

        IsInterruptible = options.Interruptible;
        lock (_gate) _interruptTarget = _raw;
    }

    public static string Version => Marshal.PtrToStringUTF8((nint)Native.Ant_Embed_Version()) ?? string.Empty;

    public static Isolate CreateBare() => new(new IsolateOptions { Bare = true });

    public static Isolate CreateWeb() => new(new IsolateOptions { Web = true });

    public bool IsDisposed => _raw == 0;

    public bool IsInterruptible { get; }

    public int PendingReleaseCount => _released.Count;

    public Value Global
    {
        get
        {
            nint js = Enter();
            return Wrap(Native.Ant_Embed_Global(js));
        }
    }

    public Value Undefined
    {
        get
        {
            Enter();
            return Wrap(Native.Ant_Embed_Undefined());
        }
    }

    public Value Null
    {
        get
        {
            Enter();
            return Wrap(Native.Ant_Embed_Null());
        }
    }

    public Value Boolean(bool value)
    {
        Enter();
        return Wrap(Native.Ant_Embed_FromBoolean(value ? (byte)1 : (byte)0));
    }

    public Value Number(double value)
    {
        Enter();
        return Wrap(Native.Ant_Embed_FromNumber(value));
    }

    public Value String(string text)
    {
        ArgumentNullException.ThrowIfNull(text);
        nint js = Enter();
        using Utf8Text utf8 = new(text, stackalloc byte[256]);
        fixed (byte* data = utf8) return Wrap(Native.Ant_Embed_CreateString(js, data, utf8.Length));
    }

    public Value Object()
    {
        nint js = Enter();
        return Wrap(Native.Ant_Embed_CreateObject(js));
    }

    public Value Array()
    {
        nint js = Enter();
        return Wrap(Native.Ant_Embed_CreateArray(js));
    }

    public Value Array(params ReadOnlySpan<Value> items)
    {
        Value array = Array();
        foreach (Value item in items) array.Push(item);
        return array;
    }

    public Value Promise()
    {
        nint js = Enter();
        return Wrap(Native.Ant_Embed_CreatePromise(js));
    }

    public Value Error(ErrorKind kind, string message)
    {
        ArgumentNullException.ThrowIfNull(message);
        nint js = Enter();
        return Wrap(CreateError(js, kind, message));
    }

    public Value Function(string name, int arity, Func<CallInfo, Value?> function)
    {
        ArgumentNullException.ThrowIfNull(name);
        ArgumentNullException.ThrowIfNull(function);
        ArgumentOutOfRangeException.ThrowIfNegative(arity);

        nint js = Enter();
        nint data = GCHandle.ToIntPtr(GCHandle.Alloc(new FunctionBinding(this, function)));
        using Utf8Text utf8 = new(name, stackalloc byte[256]);

        fixed (byte* text = utf8)
        {
            return Wrap(Native.Ant_Embed_CreateFunction(
                js, text, utf8.Length, (uint)arity, &Host.Invoke, data, &Host.Free));
        }
    }

    public Value Function(string name, Func<CallInfo, Value?> function) => Function(name, 0, function);

    public Value External(object data)
    {
        ArgumentNullException.ThrowIfNull(data);
        nint js = Enter();
        nint handle = GCHandle.ToIntPtr(GCHandle.Alloc(data));
        return Wrap(Native.Ant_Embed_CreateExternal(js, Host.ExternalTag, handle, &Host.Free));
    }

    public Value Eval(string source)
    {
        ArgumentNullException.ThrowIfNull(source);
        nint js = Enter();
        using Utf8Text utf8 = new(source, stackalloc byte[256]);
        ulong result = 0;

        fixed (byte* text = utf8) return Finish(Native.Ant_Embed_Eval(js, text, utf8.Length, &result), result);
    }

    public Value Eval(string source, TimeSpan timeout)
    {
        ArgumentNullException.ThrowIfNull(source);
        nint js = Watched();
        Watchdog watchdog = new(this);
        Timer timer = new(Watchdog.Fire, watchdog, timeout, Timeout.InfiniteTimeSpan);

        try
        {
            return Eval(source);
        }
        finally
        {
            timer.Dispose();
            if (watchdog.Finish()) Native.Ant_Embed_ClearInterrupt(js);
        }
    }

    public Value Eval(string source, CancellationToken cancellation)
    {
        ArgumentNullException.ThrowIfNull(source);
        nint js = Watched();
        Watchdog watchdog = new(this);
        CancellationTokenRegistration registration = cancellation.UnsafeRegister(Watchdog.Fire, watchdog);

        try
        {
            return Eval(source);
        }
        finally
        {
            registration.Dispose();
            if (watchdog.Finish()) Native.Ant_Embed_ClearInterrupt(js);
        }
    }

    public Value EvalModule(string name, string source)
    {
        ArgumentNullException.ThrowIfNull(name);
        ArgumentNullException.ThrowIfNull(source);
        nint js = Enter();
        using Utf8Text module = new(name, stackalloc byte[256]);
        using Utf8Text utf8 = new(source, stackalloc byte[256]);
        ulong result = 0;

        fixed (byte* moduleText = module)
        fixed (byte* text = utf8)
        {
            return Finish(
                Native.Ant_Embed_EvalModule(js, moduleText, module.Length, text, utf8.Length, &result), result);
        }
    }

    public Value Import(string specifier)
    {
        ArgumentNullException.ThrowIfNull(specifier);
        nint js = Enter();
        using Utf8Text utf8 = new(specifier, stackalloc byte[256]);
        ulong result = 0;

        fixed (byte* text = utf8) return Finish(Native.Ant_Embed_Import(js, text, utf8.Length, &result), result);
    }

    public void RegisterModule(string specifier, string source)
    {
        ArgumentNullException.ThrowIfNull(specifier);
        ArgumentNullException.ThrowIfNull(source);
        nint js = Enter();
        using Utf8Text name = new(specifier, stackalloc byte[256]);
        using Utf8Text utf8 = new(source, stackalloc byte[256]);
        byte registered;

        fixed (byte* nameText = name)
        fixed (byte* text = utf8)
        {
            registered = Native.Ant_Embed_RegisterModule(js, nameText, name.Length, text, utf8.Length);
        }

        if (registered == 0)
            throw new ArgumentException($"Module specifier '{specifier}' is invalid or already taken.", nameof(specifier));
    }

    public void SetModuleLoader(IModuleLoader loader)
    {
        ArgumentNullException.ThrowIfNull(loader);
        nint js = Enter();

        _loader = loader;
        if (!_self.IsAllocated) _self = GCHandle.Alloc(this);
        Native.Ant_Embed_SetModuleLoader(js, &Host.Resolve, &Host.Load, GCHandle.ToIntPtr(_self));
    }

    public void SetUncaughtHandler(Action<Value?, Value>? handler)
    {
        nint js = Enter();
        _uncaught = handler;

        if (handler is null)
        {
            Native.Ant_Embed_SetUncaughtHandler(js, null, 0);
            return;
        }

        if (!_self.IsAllocated) _self = GCHandle.Alloc(this);
        Native.Ant_Embed_SetUncaughtHandler(js, &Host.Uncaught, GCHandle.ToIntPtr(_self));
    }

    public Value Wait(Value value)
    {
        nint js = Enter();
        ulong result = 0;
        byte ok = Native.Ant_Embed_Await(js, Raw(value), &result);
        GC.KeepAlive(value);
        return Finish(ok, result);
    }

    public void RunMicrotasks() => Native.Ant_Embed_RunMicrotasks(Enter());

    public void RunLoop() => Native.Ant_Embed_RunLoop(Enter());

    public bool Poll() => Native.Ant_Embed_Poll(Enter()) != 0;

    public void CollectGarbage() => Native.Ant_Embed_CollectGarbage(Enter());

    public void Interrupt()
    {
        lock (_gate)
        {
            if (_interruptTarget != 0) Native.Ant_Embed_Interrupt(_interruptTarget);
        }
    }

    public void ClearInterrupt() => Native.Ant_Embed_ClearInterrupt(Enter());

    public void Dispose()
    {
        if (_raw == 0) return;

        if (Environment.CurrentManagedThreadId != _threadId)
            throw new InvalidOperationException("An isolate must be disposed on the thread that created it.");
        if (_depth > 0)
            throw new InvalidOperationException("An isolate cannot be disposed from inside one of its host callbacks.");

        nint js = _raw;
        lock (_gate) _interruptTarget = 0;
        Native.Ant_Embed_Destroy(js);
        _raw = 0;

        _released.Clear();
        _loader = null;
        _uncaught = null;
        if (_self.IsAllocated) _self.Free();
        FreeArguments();
    }

    internal bool IsUsable => _raw != 0 && Environment.CurrentManagedThreadId == _threadId;

    internal nint Enter()
    {
        nint js = _raw;
        ObjectDisposedException.ThrowIf(js == 0, this);

        if (Environment.CurrentManagedThreadId != _threadId)
        {
            throw new InvalidOperationException(
                "An isolate may only be used on the thread that created it. " +
                "Do not use it after an await that can resume on another thread.");
        }

        while (_released.TryDequeue(out uint handle)) Native.Ant_Embed_Release(js, handle);
        return js;
    }

    internal Value Wrap(ulong raw) => new(this, raw, Native.Ant_Embed_Retain(_raw, raw));

    internal ulong Raw(Value value)
    {
        ArgumentNullException.ThrowIfNull(value);
        if (!ReferenceEquals(value.Isolate, this)) throw new ArgumentException("The value belongs to another isolate.");
        return value.Raw;
    }

    internal Value Finish(byte ok, ulong result)
    {
        if (ok != 0) return Wrap(result);
        throw Thrown(result);
    }

    internal void Check(byte ok, ulong result)
    {
        if (ok == 0) throw Thrown(result);
    }

    internal JsException Thrown(ulong raw)
    {
        Value value = Wrap(raw);
        return new JsException(value, Describe(value), Native.Ant_Embed_IsInterrupt(raw) != 0);
    }

    internal bool IsInterrupt(Value value)
    {
        bool interrupt = Native.Ant_Embed_IsInterrupt(Raw(value)) != 0;
        GC.KeepAlive(value);
        return interrupt;
    }

    internal bool IsHeapLimit(Value value)
    {
        nint js = Enter();
        ulong code = 0;
        byte ok;

        fixed (byte* key = "code"u8) ok = Native.Ant_Embed_Get(js, Raw(value), key, 4, &code);
        GC.KeepAlive(value);
        return ok != 0 && ReadString(js, code) == "ERR_HEAP_LIMIT_EXCEEDED";
    }

    internal string Describe(Value value)
    {
        nint js = Enter();
        ulong text = 0;
        string? message = Native.Ant_Embed_ToString(js, Raw(value), &text) != 0 ? ReadString(js, text) : null;
        GC.KeepAlive(value);
        return message ?? "uncaught exception";
    }

    internal static string? ReadString(nint js, ulong raw)
    {
        nuint length = 0;
        byte* data = Native.Ant_Embed_StringData(js, raw, &length);
        return data == null ? null : Encoding.UTF8.GetString(data, checked((int)length));
    }

    internal void Release(uint handle)
    {
        if (handle == 0 || _raw == 0) return;

        if (Environment.CurrentManagedThreadId == _threadId) Native.Ant_Embed_Release(_raw, handle);
        else _released.Enqueue(handle);
    }

    internal void ReleaseLater(uint handle)
    {
        if (handle != 0 && _raw != 0) _released.Enqueue(handle);
    }

    internal byte InvokeHost(Func<CallInfo, Value?> function, NativeCall* call, ulong* result)
    {
        CallInfo info = new(this, call);
        _depth++;

        try
        {
            Value? value = function(info);
            *result = value is null ? Native.Ant_Embed_Undefined() : Raw(value);
            GC.KeepAlive(value);
            return 1;
        }
        catch (Exception error)
        {
            *result = Throwable(error);
            return 0;
        }
        finally
        {
            info.Invalidate();
            _depth--;
        }
    }

    internal byte ResolveModule(byte* specifier, byte* referrer, ulong* result)
    {
        _depth++;

        try
        {
            IModuleLoader loader = _loader ?? throw new InvalidOperationException("No module loader is installed.");
            Value? resolved = loader.Resolve(this, Text(specifier), Text(referrer));
            *result = resolved is null ? Native.Ant_Embed_Undefined() : Raw(resolved);
            GC.KeepAlive(resolved);
            return 1;
        }
        catch (Exception error)
        {
            *result = Throwable(error);
            return 0;
        }
        finally
        {
            _depth--;
        }
    }

    internal byte LoadModule(byte* key, ulong* result)
    {
        _depth++;

        try
        {
            IModuleLoader loader = _loader ?? throw new InvalidOperationException("No module loader is installed.");
            string name = Text(key);
            Value loaded = loader.Load(this, name) ?? throw new InvalidOperationException($"Cannot load '{name}'.");
            *result = Raw(loaded);
            GC.KeepAlive(loaded);
            return 1;
        }
        catch (Exception error)
        {
            *result = Throwable(error);
            return 0;
        }
        finally
        {
            _depth--;
        }
    }

    internal void ReportUncaught(ulong promise, ulong reason)
    {
        _depth++;

        try
        {
            bool rejection = Native.Ant_Embed_TypeOf(promise) != (int)JsType.Undefined;
            _uncaught?.Invoke(rejection ? Wrap(promise) : null, Wrap(reason));
        }
        catch (Exception error)
        {
            Console.Error.WriteLine($"Ant uncaught handler threw: {error}");
        }
        finally
        {
            _depth--;
        }
    }

    private static string Text(byte* text) => text == null ? string.Empty : Marshal.PtrToStringUTF8((nint)text) ?? string.Empty;

    private static ulong CreateError(nint js, ErrorKind kind, string message)
    {
        using Utf8Text utf8 = new(message, stackalloc byte[256]);
        fixed (byte* text = utf8) return Native.Ant_Embed_CreateError(js, (int)kind, text, utf8.Length);
    }

    private ulong Throwable(Exception error)
    {
        try
        {
            JsException? thrown = error as JsException;

            if (thrown?.Value is { } value && ReferenceEquals(value.Isolate, this) && !value.IsDisposed)
            {
                ulong raw = value.Raw;
                GC.KeepAlive(error);
                return raw;
            }

            return CreateError(_raw, thrown?.Kind ?? ErrorKind.Error, error.Message);
        }
        catch
        {
            return Native.Ant_Embed_Undefined();
        }
    }

    private nint Watched()
    {
        nint js = Enter();
        if (!IsInterruptible)
        {
            throw new InvalidOperationException(
                "A timeout or a cancellation token needs an isolate created with IsolateOptions.Interruptible.");
        }

        return js;
    }

    private sealed class Watchdog(Isolate isolate)
    {
        private readonly Lock _lock = new();
        private readonly Isolate _isolate = isolate;
        private bool _finished;
        private bool _fired;

        public static void Fire(object? state)
        {
            Watchdog watchdog = (Watchdog)state!;

            lock (watchdog._lock)
            {
                if (watchdog._finished) return;
                watchdog._fired = true;
                watchdog._isolate.Interrupt();
            }
        }

        public bool Finish()
        {
            lock (_lock)
            {
                _finished = true;
                return _fired;
            }
        }
    }

    private void FreeArguments()
    {
        if (_argv == null) return;

        for (int index = 0; index < _argc; index++) Marshal.FreeCoTaskMem((nint)_argv[index]);
        NativeMemory.Free(_argv);
        _argv = null;
        _argc = 0;
    }
}
