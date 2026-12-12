using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Ant;

internal sealed class FunctionBinding(Isolate isolate, Func<CallInfo, Value?> function)
{
    public Isolate Isolate { get; } = isolate;

    public Func<CallInfo, Value?> Function { get; } = function;
}

internal static unsafe class Host
{
    internal static readonly void* ExternalTag = NativeMemory.AllocZeroed(1);

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    internal static byte Invoke(nint js, NativeCall* call, ulong* result)
    {
        try
        {
            FunctionBinding binding = (FunctionBinding)GCHandle.FromIntPtr(call->Data).Target!;
            return binding.Isolate.InvokeHost(binding.Function, call, result);
        }
        catch
        {
            *result = Native.Ant_Embed_Undefined();
            return 0;
        }
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    internal static byte Resolve(nint js, byte* specifier, byte* referrer, nint data, ulong* result)
    {
        try
        {
            Isolate isolate = (Isolate)GCHandle.FromIntPtr(data).Target!;
            return isolate.ResolveModule(specifier, referrer, result);
        }
        catch
        {
            *result = Native.Ant_Embed_Undefined();
            return 0;
        }
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    internal static byte Load(nint js, byte* key, nint data, ulong* result)
    {
        try
        {
            Isolate isolate = (Isolate)GCHandle.FromIntPtr(data).Target!;
            return isolate.LoadModule(key, result);
        }
        catch
        {
            *result = Native.Ant_Embed_Undefined();
            return 0;
        }
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    internal static void Uncaught(nint js, ulong promise, ulong reason, nint data)
    {
        try
        {
            Isolate isolate = (Isolate)GCHandle.FromIntPtr(data).Target!;
            isolate.ReportUncaught(promise, reason);
        }
        catch
        {
        }
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    internal static void Free(nint data)
    {
        try
        {
            if (data != 0) GCHandle.FromIntPtr(data).Free();
        }
        catch
        {
        }
    }
}
