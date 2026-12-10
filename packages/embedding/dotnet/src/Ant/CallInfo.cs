namespace Ant;

public sealed unsafe class CallInfo
{
    private readonly Isolate _isolate;
    private NativeCall* _call;

    internal CallInfo(Isolate isolate, NativeCall* call)
    {
        _isolate = isolate;
        _call = call;
    }

    public Isolate Isolate => _isolate;

    public Value This
    {
        get
        {
            NativeCall* call = Enter();
            return _isolate.Wrap(call->ThisValue);
        }
    }

    public Value NewTarget
    {
        get
        {
            NativeCall* call = Enter();
            return _isolate.Wrap(call->NewTarget);
        }
    }

    public bool IsConstruct => Native.Ant_Embed_TypeOf(Enter()->NewTarget) != (int)JsType.Undefined;

    public int Count => (int)Enter()->Count;

    public Value this[int index]
    {
        get
        {
            NativeCall* call = Enter();
            if (index < 0 || (nuint)index >= call->Count) return _isolate.Wrap(Native.Ant_Embed_Undefined());
            return _isolate.Wrap(call->Args[index]);
        }
    }

    public Value[] Args
    {
        get
        {
            NativeCall* call = Enter();
            Value[] values = new Value[(int)call->Count];
            for (int index = 0; index < values.Length; index++) values[index] = _isolate.Wrap(call->Args[index]);
            return values;
        }
    }

    internal void Invalidate() => _call = null;

    private NativeCall* Enter()
    {
        _isolate.Enter();
        if (_call == null) throw new InvalidOperationException("CallInfo is only valid while its host function runs.");
        return _call;
    }
}
