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
    }

    internal JsException(Value value, string message) : base(message)
    {
        Value = value;
    }

    public ErrorKind Kind { get; }

    public Value? Value { get; }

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
