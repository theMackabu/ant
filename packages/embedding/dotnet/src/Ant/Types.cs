using System.Buffers;
using System.Runtime.InteropServices;
using System.Text;

namespace Ant;

public enum JsType
{
    Undefined,
    Null,
    Boolean,
    Number,
    BigInt,
    String,
    Symbol,
    Object,
    Function,
}

public enum ErrorKind
{
    Error,
    Type,
    Syntax,
    Reference,
    Range,
}

public enum PromiseState
{
    NotAPromise,
    Pending,
    Fulfilled,
    Rejected,
}

public sealed class IsolateOptions
{
    public bool Bare { get; init; }

    public bool Web { get; init; }

    public bool Interruptible { get; init; }

    public IReadOnlyList<string> Arguments { get; init; } = [];

    public long HeapLimit { get; init; }
}

public interface IModuleLoader
{
    Value? Resolve(Isolate isolate, string specifier, string referrer);

    Value Load(Isolate isolate, string key);
}

internal ref struct Utf8Text
{
    private readonly Span<byte> _bytes;
    private readonly int _length;
    private byte[]? _rented;

    public Utf8Text(string? text, Span<byte> scratch)
    {
        text ??= string.Empty;
        int capacity = Encoding.UTF8.GetMaxByteCount(text.Length) + 1;

        if (capacity > scratch.Length)
        {
            _rented = ArrayPool<byte>.Shared.Rent(capacity);
            _bytes = _rented;
        }
        else
        {
            _bytes = scratch;
        }

        _length = Encoding.UTF8.GetBytes(text, _bytes);
        _bytes[_length] = 0;
    }

    public readonly nuint Length => (nuint)_length;

    public readonly ref byte GetPinnableReference() => ref MemoryMarshal.GetReference(_bytes);

    public void Dispose()
    {
        byte[]? rented = _rented;
        _rented = null;
        if (rented is not null) ArrayPool<byte>.Shared.Return(rented);
    }
}
