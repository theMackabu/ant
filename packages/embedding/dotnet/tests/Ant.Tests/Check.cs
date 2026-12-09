using System.Runtime.CompilerServices;

namespace Ant.Tests;

internal sealed class CheckException(string message) : Exception(message);

internal static class Check
{
    public static void True(
        bool condition,
        [CallerArgumentExpression(nameof(condition))] string expression = "",
        [CallerLineNumber] int line = 0)
    {
        if (!condition) throw new CheckException($"line {line}: expected true: {expression}");
    }

    public static void False(
        bool condition,
        [CallerArgumentExpression(nameof(condition))] string expression = "",
        [CallerLineNumber] int line = 0)
    {
        if (condition) throw new CheckException($"line {line}: expected false: {expression}");
    }

    public static void Equal<T>(
        T expected,
        T actual,
        [CallerArgumentExpression(nameof(actual))] string expression = "",
        [CallerLineNumber] int line = 0)
    {
        if (!EqualityComparer<T>.Default.Equals(expected, actual))
            throw new CheckException($"line {line}: {expression}: expected <{expected}>, got <{actual}>");
    }

    public static void Sequence<T>(
        IEnumerable<T> expected,
        IEnumerable<T> actual,
        [CallerArgumentExpression(nameof(actual))] string expression = "",
        [CallerLineNumber] int line = 0)
    {
        if (!expected.SequenceEqual(actual))
        {
            throw new CheckException(
                $"line {line}: {expression}: expected [{string.Join(", ", expected)}], got [{string.Join(", ", actual)}]");
        }
    }

    public static void Contains(string part, string? text, [CallerLineNumber] int line = 0)
    {
        if (text is null || !text.Contains(part, StringComparison.Ordinal))
            throw new CheckException($"line {line}: expected <{text}> to contain <{part}>");
    }

    public static T Throws<T>(Action action, [CallerLineNumber] int line = 0) where T : Exception
    {
        try
        {
            action();
        }
        catch (T expected)
        {
            return expected;
        }
        catch (Exception other)
        {
            throw new CheckException($"line {line}: expected {typeof(T).Name}, got {other.GetType().Name}: {other.Message}");
        }

        throw new CheckException($"line {line}: expected {typeof(T).Name}, nothing was thrown");
    }
}
