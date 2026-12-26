using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Ant;

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeStackFrame
{
    public byte* FunctionName;
    public nuint FunctionNameLength;
    public byte* FileName;
    public nuint FileNameLength;
    public uint Line;
    public uint Column;
    public byte IsConstructor;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeDiagnostics
{
    public byte* Message;
    public nuint MessageLength;
    public NativeStackFrame* Frames;
    public nuint FrameCount;
    public byte Truncated;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeOptions
{
    public uint Flags;
    public int Argc;
    public byte** Argv;
    public void* StackBase;
    public nuint StackLimit;
    public nuint HeapLimit;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeCall
{
    public ulong ThisValue;
    public ulong NewTarget;
    public ulong* Args;
    public nuint Count;
    public nint Data;
}

internal static unsafe partial class Native
{
    internal const string Library = "ant";
    internal const uint Bare = 1u << 0;
    internal const uint Interruptible = 1u << 1;
    internal const uint Web = 1u << 2;
    internal const uint ExceptionRecords = 1u << 3;

    static Native() => AntLibrary.Register();

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte* Ant_Embed_Version();

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial nint Ant_Embed_Create(NativeOptions* options);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_Destroy(nint js);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_CollectGarbage(nint js);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_Interrupt(nint js);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_ClearInterrupt(nint js);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_IsInterrupt(ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_IsHeapLimit(nint js, ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_Undefined();

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_Null();

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_FromBoolean(byte value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_FromNumber(double value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_Global(nint js);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_CreateString(nint js, byte* utf8, nuint length);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_CreateObject(nint js);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_CreateArray(nint js);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_CreatePromise(nint js);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_CreateError(nint js, int kind, byte* message, nuint length);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_CreateExternal(
        nint js, void* tag, nint data, delegate* unmanaged[Cdecl]<nint, void> finalize);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_CreateFunction(
        nint js, byte* name, nuint nameLength, uint arity,
        delegate* unmanaged[Cdecl]<nint, NativeCall*, ulong*, byte> function,
        nint data, delegate* unmanaged[Cdecl]<nint, void> finalize);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int Ant_Embed_TypeOf(ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_IsArray(ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_IsPromise(ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_IsError(ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_IsProxy(ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_StrictEquals(nint js, ulong left, ulong right);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_ExceptionValue(nint js, ulong exception);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial NativeDiagnostics* Ant_Embed_CaptureDiagnostics(nint js, ulong exception);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_FreeDiagnostics(NativeDiagnostics* diagnostics);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_ToBoolean(nint js, ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial double Ant_Embed_AsNumber(ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial nint Ant_Embed_ExternalData(ulong value, void* tag);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte* Ant_Embed_StringData(nint js, ulong value, nuint* length);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_ToNumber(nint js, ulong value, double* number, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_ToString(nint js, ulong value, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_Inspect(nint js, ulong value, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_Get(nint js, ulong target, byte* key, nuint keyLength, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_Set(
        nint js, ulong target, byte* key, nuint keyLength, ulong value, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_Has(nint js, ulong target, byte* key, nuint keyLength, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_Delete(nint js, ulong target, byte* key, nuint keyLength, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_GetValue(nint js, ulong target, ulong key, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_SetValue(nint js, ulong target, ulong key, ulong value, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_HasValue(nint js, ulong target, ulong key, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_DeleteValue(nint js, ulong target, ulong key, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_GetIndex(nint js, ulong target, uint index, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_SetIndex(nint js, ulong target, uint index, ulong value, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_Keys(nint js, ulong target, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial nuint Ant_Embed_ArrayLength(nint js, ulong array);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_ArrayPush(nint js, ulong array, ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_Eval(nint js, byte* source, nuint length, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_EvalModule(
        nint js, byte* name, nuint nameLength, byte* source, nuint length, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_Import(nint js, byte* specifier, nuint length, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_Construct(
        nint js, ulong constructor, ulong* args, nuint count, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_Call(
        nint js, ulong function, ulong thisValue, ulong* args, nuint count, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_RegisterModule(
        nint js, byte* specifier, nuint specifierLength, byte* source, nuint length);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_SetModuleLoader(
        nint js,
        delegate* unmanaged[Cdecl]<nint, byte*, byte*, nint, ulong*, byte> resolve,
        delegate* unmanaged[Cdecl]<nint, byte*, nint, ulong*, byte> load,
        nint data);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_SetUncaughtHandler(
        nint js, delegate* unmanaged[Cdecl]<nint, ulong, ulong, nint, void> handler, nint data);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_ResolvePromise(nint js, ulong promise, ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_RejectPromise(nint js, ulong promise, ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int Ant_Embed_PromiseState(nint js, ulong promise, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong Ant_Embed_PromiseException(nint js, ulong promise);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_Await(nint js, ulong value, ulong* result);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_RunMicrotasks(nint js);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_RunLoop(nint js);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial byte Ant_Embed_Poll(nint js);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial uint Ant_Embed_Retain(nint js, ulong value);

    [LibraryImport(Library), UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Ant_Embed_Release(nint js, uint handle);
}
