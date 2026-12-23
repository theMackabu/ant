using System.Runtime.InteropServices;

namespace Ant;

public sealed unsafe class Value : IDisposable
{
    private readonly Isolate _isolate;
    private readonly ulong _raw;
    private uint _handle;
    private volatile bool _disposed;

    internal Value(Isolate isolate, ulong raw, uint handle)
    {
        _isolate = isolate;
        _raw = raw;
        _handle = handle;
        if (handle == 0) GC.SuppressFinalize(this);
    }

    ~Value()
    {
        _isolate.ReleaseLater(Interlocked.Exchange(ref _handle, 0));
    }

    public Isolate Isolate => _isolate;

    public bool IsDisposed => _disposed;

    public JsType Type
    {
        get
        {
            _isolate.Enter();
            int type = Native.Ant_Embed_TypeOf(Raw);
            GC.KeepAlive(this);
            return type is >= (int)JsType.Undefined and <= (int)JsType.Function ? (JsType)type : JsType.Undefined;
        }
    }

    public bool IsUndefined => Type == JsType.Undefined;

    public bool IsNull => Type == JsType.Null;

    public bool IsNullish => Type is JsType.Undefined or JsType.Null;

    public bool IsBoolean => Type == JsType.Boolean;

    public bool IsNumber => Type == JsType.Number;

    public bool IsBigInt => Type == JsType.BigInt;

    public bool IsString => Type == JsType.String;

    public bool IsSymbol => Type == JsType.Symbol;

    public bool IsObject => Type == JsType.Object;

    public bool IsFunction => Type == JsType.Function;

    public bool IsArray
    {
        get
        {
            _isolate.Enter();
            bool result = Native.Ant_Embed_IsArray(Raw) != 0;
            GC.KeepAlive(this);
            return result;
        }
    }

    public bool IsPromise
    {
        get
        {
            _isolate.Enter();
            bool result = Native.Ant_Embed_IsPromise(Raw) != 0;
            GC.KeepAlive(this);
            return result;
        }
    }

    public bool IsError
    {
        get
        {
            _isolate.Enter();
            bool result = Native.Ant_Embed_IsError(Raw) != 0;
            GC.KeepAlive(this);
            return result;
        }
    }

    public bool IsProxy
    {
        get
        {
            _isolate.Enter();
            bool result = Native.Ant_Embed_IsProxy(Raw) != 0;
            GC.KeepAlive(this);
            return result;
        }
    }

    public bool Truthy
    {
        get
        {
            nint js = _isolate.Enter();
            bool result = Native.Ant_Embed_ToBoolean(js, Raw) != 0;
            GC.KeepAlive(this);
            return result;
        }
    }

    public int Length
    {
        get
        {
            nint js = _isolate.Enter();
            nuint length = Native.Ant_Embed_ArrayLength(js, Raw);
            GC.KeepAlive(this);
            return checked((int)length);
        }
    }

    public PromiseState PromiseState => Settlement(out _);

    public Value? PromiseResult
    {
        get
        {
            PromiseState state = Settlement(out ulong settled);
            Value? result = state is PromiseState.Fulfilled or PromiseState.Rejected ? _isolate.Wrap(settled) : null;
            GC.KeepAlive(this);
            return result;
        }
    }

    public object? ExternalData
    {
        get
        {
            _isolate.Enter();
            nint data = Native.Ant_Embed_ExternalData(Raw, Host.ExternalTag);
            object? target = data == 0 ? null : GCHandle.FromIntPtr(data).Target;
            GC.KeepAlive(this);
            return target;
        }
    }

    public Value this[string key]
    {
        get => Get(key);
        set => Set(key, value);
    }

    public Value this[int index]
    {
        get => Get(index);
        set => Set(index, value);
    }

    public Value this[Value key]
    {
        get => Get(key);
        set => Set(key, value);
    }

    public bool? AsBoolean() => Type == JsType.Boolean ? Truthy : null;

    public double? AsNumber()
    {
        if (Type != JsType.Number) return null;
        double number = Native.Ant_Embed_AsNumber(Raw);
        GC.KeepAlive(this);
        return number;
    }

    public string? AsString()
    {
        nint js = _isolate.Enter();
        string? text = Isolate.ReadString(js, Raw);
        GC.KeepAlive(this);
        return text;
    }

    public T? External<T>() where T : class => ExternalData as T;

    public double ToNumber()
    {
        nint js = _isolate.Enter();
        double number = 0;
        ulong thrown = 0;
        byte ok = Native.Ant_Embed_ToNumber(js, Raw, &number, &thrown);
        GC.KeepAlive(this);
        _isolate.Check(ok, thrown);
        return number;
    }

    public string ToJsString()
    {
        nint js = _isolate.Enter();
        ulong text = 0;
        byte ok = Native.Ant_Embed_ToString(js, Raw, &text);
        GC.KeepAlive(this);
        _isolate.Check(ok, text);
        return Isolate.ReadString(js, text) ?? string.Empty;
    }

    public string Inspect()
    {
        nint js = _isolate.Enter();
        ulong text = 0;
        byte ok = Native.Ant_Embed_Inspect(js, Raw, &text);
        GC.KeepAlive(this);
        _isolate.Check(ok, text);
        return Isolate.ReadString(js, text) ?? string.Empty;
    }

    public override string ToString()
    {
        if (_disposed || !_isolate.IsUsable) return nameof(Value);

        try
        {
            return ToJsString();
        }
        catch (JsException error)
        {
            return $"<{error.Message}>";
        }
    }

    public bool StrictEquals(Value other)
    {
        nint js = _isolate.Enter();
        bool equal = Native.Ant_Embed_StrictEquals(js, Raw, _isolate.Raw(other)) != 0;
        GC.KeepAlive(this);
        GC.KeepAlive(other);
        return equal;
    }

    public Value Get(string key)
    {
        ArgumentNullException.ThrowIfNull(key);
        nint js = _isolate.Enter();
        using Utf8Text utf8 = new(key, stackalloc byte[256]);
        ulong result = 0;
        byte ok;

        fixed (byte* text = utf8) ok = Native.Ant_Embed_Get(js, Raw, text, utf8.Length, &result);
        GC.KeepAlive(this);
        return _isolate.Finish(ok, result);
    }

    public void Set(string key, Value value)
    {
        ArgumentNullException.ThrowIfNull(key);
        nint js = _isolate.Enter();
        using Utf8Text utf8 = new(key, stackalloc byte[256]);
        ulong result = 0;
        byte ok;

        fixed (byte* text = utf8) ok = Native.Ant_Embed_Set(js, Raw, text, utf8.Length, _isolate.Raw(value), &result);
        GC.KeepAlive(this);
        GC.KeepAlive(value);
        _isolate.Check(ok, result);
    }

    public void Set(string key, string value)
    {
        using Value wrapped = _isolate.String(value);
        Set(key, wrapped);
    }

    public void Set(string key, double value)
    {
        using Value wrapped = _isolate.Number(value);
        Set(key, wrapped);
    }

    public void Set(string key, bool value)
    {
        using Value wrapped = _isolate.Boolean(value);
        Set(key, wrapped);
    }

    public bool Has(string key)
    {
        ArgumentNullException.ThrowIfNull(key);
        nint js = _isolate.Enter();
        using Utf8Text utf8 = new(key, stackalloc byte[256]);
        ulong result = 0;
        byte ok;

        fixed (byte* text = utf8) ok = Native.Ant_Embed_Has(js, Raw, text, utf8.Length, &result);
        GC.KeepAlive(this);
        _isolate.Check(ok, result);
        return Native.Ant_Embed_ToBoolean(js, result) != 0;
    }

    public bool Delete(string key)
    {
        ArgumentNullException.ThrowIfNull(key);
        nint js = _isolate.Enter();
        using Utf8Text utf8 = new(key, stackalloc byte[256]);
        ulong result = 0;
        byte ok;

        fixed (byte* text = utf8) ok = Native.Ant_Embed_Delete(js, Raw, text, utf8.Length, &result);
        GC.KeepAlive(this);
        _isolate.Check(ok, result);
        return Native.Ant_Embed_ToBoolean(js, result) != 0;
    }

    public Value Get(Value key)
    {
        nint js = _isolate.Enter();
        ulong result = 0;
        byte ok = Native.Ant_Embed_GetValue(js, Raw, _isolate.Raw(key), &result);
        GC.KeepAlive(this);
        GC.KeepAlive(key);
        return _isolate.Finish(ok, result);
    }

    public void Set(Value key, Value value)
    {
        nint js = _isolate.Enter();
        ulong result = 0;
        byte ok = Native.Ant_Embed_SetValue(js, Raw, _isolate.Raw(key), _isolate.Raw(value), &result);
        GC.KeepAlive(this);
        GC.KeepAlive(key);
        GC.KeepAlive(value);
        _isolate.Check(ok, result);
    }

    public bool Has(Value key)
    {
        nint js = _isolate.Enter();
        ulong result = 0;
        byte ok = Native.Ant_Embed_HasValue(js, Raw, _isolate.Raw(key), &result);
        GC.KeepAlive(this);
        GC.KeepAlive(key);
        _isolate.Check(ok, result);
        return Native.Ant_Embed_ToBoolean(js, result) != 0;
    }

    public bool Delete(Value key)
    {
        nint js = _isolate.Enter();
        ulong result = 0;
        byte ok = Native.Ant_Embed_DeleteValue(js, Raw, _isolate.Raw(key), &result);
        GC.KeepAlive(this);
        GC.KeepAlive(key);
        _isolate.Check(ok, result);
        return Native.Ant_Embed_ToBoolean(js, result) != 0;
    }

    public Value Get(int index)
    {
        ArgumentOutOfRangeException.ThrowIfNegative(index);
        nint js = _isolate.Enter();
        ulong result = 0;
        byte ok = Native.Ant_Embed_GetIndex(js, Raw, (uint)index, &result);
        GC.KeepAlive(this);
        return _isolate.Finish(ok, result);
    }

    public void Set(int index, Value value)
    {
        ArgumentOutOfRangeException.ThrowIfNegative(index);
        nint js = _isolate.Enter();
        ulong result = 0;
        byte ok = Native.Ant_Embed_SetIndex(js, Raw, (uint)index, _isolate.Raw(value), &result);
        GC.KeepAlive(this);
        GC.KeepAlive(value);
        _isolate.Check(ok, result);
    }

    public string[] Keys()
    {
        nint js = _isolate.Enter();
        ulong list = 0;
        byte ok = Native.Ant_Embed_Keys(js, Raw, &list);
        GC.KeepAlive(this);
        _isolate.Check(ok, list);

        using Value keys = _isolate.Wrap(list);
        string[] names = new string[checked((int)Native.Ant_Embed_ArrayLength(js, list))];

        for (int index = 0; index < names.Length; index++)
        {
            ulong key = 0;
            _isolate.Check(Native.Ant_Embed_GetIndex(js, list, (uint)index, &key), key);
            ulong text = 0;
            _isolate.Check(Native.Ant_Embed_ToString(js, key, &text), text);
            names[index] = Isolate.ReadString(js, text) ?? string.Empty;
        }

        return names;
    }

    public void Push(Value value)
    {
        nint js = _isolate.Enter();
        Native.Ant_Embed_ArrayPush(js, Raw, _isolate.Raw(value));
        GC.KeepAlive(this);
        GC.KeepAlive(value);
    }

    public void Push(string value)
    {
        using Value wrapped = _isolate.String(value);
        Push(wrapped);
    }

    public void Push(double value)
    {
        using Value wrapped = _isolate.Number(value);
        Push(wrapped);
    }

    public void Push(bool value)
    {
        using Value wrapped = _isolate.Boolean(value);
        Push(wrapped);
    }

    public Value[] ToArray()
    {
        Value[] items = new Value[Length];
        for (int index = 0; index < items.Length; index++) items[index] = Get(index);
        return items;
    }

    public Value Call(params ReadOnlySpan<Value> args) => Invoke(false, Native.Ant_Embed_Undefined(), args);

    public Value CallWithThis(Value thisValue, params ReadOnlySpan<Value> args)
    {
        Value result = Invoke(false, _isolate.Raw(thisValue), args);
        GC.KeepAlive(thisValue);
        return result;
    }

    public Value CallMethod(string name, params ReadOnlySpan<Value> args)
    {
        using Value method = Get(name);
        Value result = method.Invoke(false, Raw, args);
        GC.KeepAlive(this);
        return result;
    }

    public Value Construct(params ReadOnlySpan<Value> args) => Invoke(true, 0, args);

    public void Resolve(Value value)
    {
        nint js = _isolate.Enter();
        Native.Ant_Embed_ResolvePromise(js, Raw, _isolate.Raw(value));
        GC.KeepAlive(this);
        GC.KeepAlive(value);
    }

    public void Reject(Value value)
    {
        nint js = _isolate.Enter();
        Native.Ant_Embed_RejectPromise(js, Raw, _isolate.Raw(value));
        GC.KeepAlive(this);
        GC.KeepAlive(value);
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;

        _isolate.Release(Interlocked.Exchange(ref _handle, 0));
        GC.SuppressFinalize(this);
    }

    internal ulong Raw
    {
        get
        {
            ObjectDisposedException.ThrowIf(_disposed, this);
            return _raw;
        }
    }

    private PromiseState Settlement(out ulong settled)
    {
        nint js = _isolate.Enter();
        ulong result = 0;
        int state = Native.Ant_Embed_PromiseState(js, Raw, &result);
        GC.KeepAlive(this);

        settled = result;
        return state is >= (int)PromiseState.Pending and <= (int)PromiseState.Rejected
            ? (PromiseState)state
            : PromiseState.NotAPromise;
    }

    private Value Invoke(bool construct, ulong thisValue, ReadOnlySpan<Value> args)
    {
        nint js = _isolate.Enter();
        ulong self = Raw;
        Span<ulong> raws = args.Length <= 16 ? stackalloc ulong[16] : new ulong[args.Length];
        for (int index = 0; index < args.Length; index++) raws[index] = _isolate.Raw(args[index]);

        ulong result = 0;
        byte ok;

        fixed (ulong* list = raws)
        {
            ok = construct
                ? Native.Ant_Embed_Construct(js, self, list, (nuint)args.Length, &result)
                : Native.Ant_Embed_Call(js, self, thisValue, list, (nuint)args.Length, &result);
        }

        foreach (Value arg in args) GC.KeepAlive(arg);
        GC.KeepAlive(this);
        return _isolate.Finish(ok, result);
    }
}
