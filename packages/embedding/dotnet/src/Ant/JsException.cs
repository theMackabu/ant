namespace Ant;

public sealed class JsException : Exception
{
    public JsException(string message) : this(ErrorKind.Error, message)
    {
    }

    public JsException(ErrorKind kind, string message) : base(message)
    {
        Kind = kind;
    }

    public JsException(Value value) : base(Describe(value))
    {
        Value = value;
        IsInterrupt = value.Isolate.IsInterrupt(value);
        IsHeapLimitExceeded = IsInterrupt && value.Isolate.IsHeapLimit(value);
    }

    internal JsException(Value value, string message, bool interrupt) : base(message)
    {
        Value = value;
        IsInterrupt = interrupt;
        IsHeapLimitExceeded = interrupt && value.Isolate.IsHeapLimit(value);
    }

    public ErrorKind Kind { get; }

    public Value? Value { get; }

    public bool IsInterrupt { get; }

    public bool IsHeapLimitExceeded { get; }

    public static JsException TypeError(string message) => new(ErrorKind.Type, message);

    public static JsException RangeError(string message) => new(ErrorKind.Range, message);

    public static JsException SyntaxError(string message) => new(ErrorKind.Syntax, message);

    public static JsException ReferenceError(string message) => new(ErrorKind.Reference, message);

    private static string Describe(Value value)
    {
        ArgumentNullException.ThrowIfNull(value);
        return value.Isolate.Describe(value);
    }
}
