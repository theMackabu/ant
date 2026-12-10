using System.Reflection;
using System.Runtime.InteropServices;
using System.Text.Json;

namespace Ant;

public static class AntLibrary
{
    public const string DirectoryVariable = "ANT_EMBED_DIR";

    private static readonly Lock Gate = new();
    private static string? _requested;
    private static string? _path;
    private static nint _handle;
    private static bool _registered;

    public static bool IsLoaded
    {
        get
        {
            lock (Gate) return _handle != 0;
        }
    }

    public static string? Path
    {
        get
        {
            lock (Gate) return _path;
        }
    }

    public static void Use(string path)
    {
        ArgumentException.ThrowIfNullOrEmpty(path);
        string full = System.IO.Path.GetFullPath(path);

        lock (Gate)
        {
            if (_handle != 0 && !string.Equals(_path, full, StringComparison.Ordinal))
                throw new InvalidOperationException($"The Ant library is already loaded from '{_path}'.");
            _requested = full;
        }
    }

    public static string Load()
    {
        lock (Gate)
        {
            Handle();
            return _path!;
        }
    }

    internal static void Register()
    {
        lock (Gate)
        {
            if (_registered) return;
            NativeLibrary.SetDllImportResolver(typeof(AntLibrary).Assembly, Resolve);
            _registered = true;
        }
    }

    private static nint Resolve(string name, Assembly assembly, DllImportSearchPath? searchPath)
    {
        if (name != Native.Library) return 0;
        lock (Gate) return Handle();
    }

    private static nint Handle()
    {
        if (_handle != 0) return _handle;
        string path = Locate();

        try
        {
            _handle = NativeLibrary.Load(path);
        }
        catch (Exception error) when (error is DllNotFoundException or BadImageFormatException)
        {
            throw new DllNotFoundException($"The Ant library at '{path}' could not be loaded: {error.Message}", error);
        }

        _path = path;
        return _handle;
    }

    private static string FileName()
    {
        if (OperatingSystem.IsWindows()) return "ant.dll";
        return OperatingSystem.IsMacOS() ? "libant.dylib" : "libant.so";
    }

    private static string Locate()
    {
        if (_requested is not null)
        {
            if (File.Exists(_requested)) return _requested;
            throw new DllNotFoundException($"The Ant library set with AntLibrary.Use does not exist: '{_requested}'.");
        }

        string? directory = Environment.GetEnvironmentVariable(DirectoryVariable);
        if (!string.IsNullOrEmpty(directory)) return LocateInPackage(System.IO.Path.GetFullPath(directory));

        string beside = System.IO.Path.Combine(AppContext.BaseDirectory, FileName());
        if (File.Exists(beside)) return beside;

        throw new DllNotFoundException(
            $"The Ant library was not found. Set {DirectoryVariable} to the libant package directory " +
            $"(the one holding lib/libant.json), call AntLibrary.Use(path) before the first isolate is created, " +
            $"or place {FileName()} next to the application.");
    }

    private static string LocateInPackage(string directory)
    {
        string manifest = System.IO.Path.Combine(directory, "lib", "libant.json");
        string? shared = File.Exists(manifest) ? SharedEntry(manifest) : null;

        string candidate = shared is not null
            ? System.IO.Path.GetFullPath(System.IO.Path.Combine(directory, shared))
            : System.IO.Path.Combine(directory, "lib", FileName());

        if (File.Exists(candidate)) return candidate;

        string reason = !File.Exists(manifest)
            ? $"'{manifest}' is missing"
            : shared is null
                ? $"'{manifest}' has no \"shared\" entry, so the package was built without a shared library"
                : $"'{manifest}' names '{shared}', which does not exist";

        throw new DllNotFoundException(
            $"{DirectoryVariable} is '{directory}', but no Ant shared library was found there: {reason}.");
    }

    private static string? SharedEntry(string manifest)
    {
        try
        {
            using JsonDocument document = JsonDocument.Parse(File.ReadAllBytes(manifest));
            bool found = document.RootElement.ValueKind == JsonValueKind.Object
                && document.RootElement.TryGetProperty("shared", out JsonElement shared)
                && shared.ValueKind == JsonValueKind.String;

            if (!found) return null;
            string? value = document.RootElement.GetProperty("shared").GetString();
            return string.IsNullOrEmpty(value) ? null : value;
        }
        catch (JsonException error)
        {
            throw new DllNotFoundException($"'{manifest}' is not valid JSON: {error.Message}", error);
        }
    }
}
