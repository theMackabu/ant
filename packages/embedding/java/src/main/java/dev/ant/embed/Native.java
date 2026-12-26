package dev.ant.embed;

import java.io.IOException;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

final class Native {
  private static final ValueLayout P = ValueLayout.ADDRESS;
  private static final ValueLayout J = ValueLayout.JAVA_LONG;
  private static final ValueLayout I = ValueLayout.JAVA_INT;
  private static final ValueLayout Z = ValueLayout.JAVA_BOOLEAN;
  private static final ValueLayout D = ValueLayout.JAVA_DOUBLE;

  static final int EXCEPTION_RECORDS = 1 << 3;
  // This binding, like its other size_t declarations, targets 64-bit platforms.
  static final MemoryLayout STACK_FRAME = MemoryLayout.structLayout(
    P.withName("function_name"), J.withName("function_name_len"),
    P.withName("file_name"), J.withName("file_name_len"),
    I.withName("line"), I.withName("column"), Z.withName("is_constructor"), MemoryLayout.paddingLayout(7)
  );
  static final MemoryLayout DIAGNOSTICS = MemoryLayout.structLayout(
    P.withName("message"), J.withName("message_len"), P.withName("frames"),
    J.withName("frame_count"), Z.withName("truncated"), MemoryLayout.paddingLayout(7)
  );

  static final Linker LINKER = Linker.nativeLinker();
  private static final SymbolLookup LIBRARY = open();

  private static final MethodHandle VERSION = link("Version", P);
  private static final MethodHandle CREATE = link("Create", P, P);
  private static final MethodHandle DESTROY = link("Destroy", null, P);
  private static final MethodHandle COLLECT_GARBAGE = link("CollectGarbage", null, P);
  private static final MethodHandle INTERRUPT = link("Interrupt", null, P);
  private static final MethodHandle CLEAR_INTERRUPT = link("ClearInterrupt", null, P);
  private static final MethodHandle IS_INTERRUPT = link("IsInterrupt", Z, J);
  private static final MethodHandle IS_HEAP_LIMIT = link("IsHeapLimit", Z, P, J);
  private static final MethodHandle UNDEFINED = link("Undefined", J);
  private static final MethodHandle NULL = link("Null", J);
  private static final MethodHandle FROM_BOOLEAN = link("FromBoolean", J, Z);
  private static final MethodHandle FROM_NUMBER = link("FromNumber", J, D);
  private static final MethodHandle GLOBAL = link("Global", J, P);
  private static final MethodHandle CREATE_STRING = link("CreateString", J, P, P, J);
  private static final MethodHandle CREATE_OBJECT = link("CreateObject", J, P);
  private static final MethodHandle CREATE_ARRAY = link("CreateArray", J, P);
  private static final MethodHandle CREATE_PROMISE = link("CreatePromise", J, P);
  private static final MethodHandle CREATE_ERROR = link("CreateError", J, P, I, P, J);
  private static final MethodHandle CREATE_EXTERNAL = link("CreateExternal", J, P, P, P, P);
  private static final MethodHandle CREATE_FUNCTION = link("CreateFunction", J, P, P, J, I, P, P, P);
  private static final MethodHandle TYPE_OF = link("TypeOf", I, J);
  private static final MethodHandle IS_ARRAY = link("IsArray", Z, J);
  private static final MethodHandle IS_PROMISE = link("IsPromise", Z, J);
  private static final MethodHandle IS_ERROR = link("IsError", Z, J);
  private static final MethodHandle IS_PROXY = link("IsProxy", Z, J);
  private static final MethodHandle STRICT_EQUALS = link("StrictEquals", Z, P, J, J);
  private static final MethodHandle EXCEPTION_VALUE = link("ExceptionValue", J, P, J);
  private static final MethodHandle CAPTURE_DIAGNOSTICS = link("CaptureDiagnostics", P, P, J);
  private static final MethodHandle FREE_DIAGNOSTICS = link("FreeDiagnostics", null, P);
  private static final MethodHandle TO_BOOLEAN = link("ToBoolean", Z, P, J);
  private static final MethodHandle AS_NUMBER = link("AsNumber", D, J);
  private static final MethodHandle EXTERNAL_DATA = link("ExternalData", P, J, P);
  private static final MethodHandle STRING_DATA = link("StringData", P, P, J, P);
  private static final MethodHandle TO_NUMBER = link("ToNumber", Z, P, J, P, P);
  private static final MethodHandle TO_STRING = link("ToString", Z, P, J, P);
  private static final MethodHandle INSPECT = link("Inspect", Z, P, J, P);
  private static final MethodHandle GET = link("Get", Z, P, J, P, J, P);
  private static final MethodHandle SET = link("Set", Z, P, J, P, J, J, P);
  private static final MethodHandle HAS = link("Has", Z, P, J, P, J, P);
  private static final MethodHandle DELETE = link("Delete", Z, P, J, P, J, P);
  private static final MethodHandle GET_VALUE = link("GetValue", Z, P, J, J, P);
  private static final MethodHandle SET_VALUE = link("SetValue", Z, P, J, J, J, P);
  private static final MethodHandle HAS_VALUE = link("HasValue", Z, P, J, J, P);
  private static final MethodHandle DELETE_VALUE = link("DeleteValue", Z, P, J, J, P);
  private static final MethodHandle GET_INDEX = link("GetIndex", Z, P, J, I, P);
  private static final MethodHandle SET_INDEX = link("SetIndex", Z, P, J, I, J, P);
  private static final MethodHandle KEYS = link("Keys", Z, P, J, P);
  private static final MethodHandle ARRAY_LENGTH = link("ArrayLength", J, P, J);
  private static final MethodHandle ARRAY_PUSH = link("ArrayPush", null, P, J, J);
  private static final MethodHandle EVAL = link("Eval", Z, P, P, J, P);
  private static final MethodHandle EVAL_MODULE = link("EvalModule", Z, P, P, J, P, J, P);
  private static final MethodHandle IMPORT = link("Import", Z, P, P, J, P);
  private static final MethodHandle CONSTRUCT = link("Construct", Z, P, J, P, J, P);
  private static final MethodHandle CALL = link("Call", Z, P, J, J, P, J, P);
  private static final MethodHandle REGISTER_MODULE = link("RegisterModule", Z, P, P, J, P, J);
  private static final MethodHandle SET_MODULE_LOADER = link("SetModuleLoader", null, P, P, P, P);
  private static final MethodHandle SET_UNCAUGHT_HANDLER = link("SetUncaughtHandler", null, P, P, P);
  private static final MethodHandle RESOLVE_PROMISE = link("ResolvePromise", null, P, J, J);
  private static final MethodHandle REJECT_PROMISE = link("RejectPromise", null, P, J, J);
  private static final MethodHandle PROMISE_STATE = link("PromiseState", I, P, J, P);
  private static final MethodHandle PROMISE_EXCEPTION = link("PromiseException", J, P, J);
  private static final MethodHandle AWAIT = link("Await", Z, P, J, P);
  private static final MethodHandle RUN_MICROTASKS = link("RunMicrotasks", null, P);
  private static final MethodHandle RUN_LOOP = link("RunLoop", null, P);
  private static final MethodHandle POLL = link("Poll", Z, P);
  private static final MethodHandle RETAIN = link("Retain", I, P, J);
  private static final MethodHandle RELEASE = link("Release", null, P, I);

  private Native() {}

  private static Path locate() {
    String direct = System.getProperty("ant.embed.library");
    if (direct != null && !direct.isEmpty()) return Path.of(direct);

    String root = System.getProperty("ant.embed.dir");
    if (root == null || root.isEmpty()) root = System.getenv("ANT_EMBED_DIR");
    if (root == null || root.isEmpty()) {
      throw new UnsatisfiedLinkError("ANT_EMBED_DIR is not set; point it at the libant package directory");
    }

    Path base = Path.of(root);
    Path description = base.resolve("lib").resolve("libant.json");

    if (Files.isRegularFile(description)) {
      try {
        String json = Files.readString(description, StandardCharsets.UTF_8);
        Matcher shared = Pattern.compile("\"shared\"\\s*:\\s*\"((?:[^\"\\\\]|\\\\.)*)\"").matcher(json);
        if (shared.find()) return base.resolve(shared.group(1).replace("\\/", "/").replace("\\\\", "\\"));
      } catch (IOException error) {
        throw new UnsatisfiedLinkError("cannot read " + description + ": " + error.getMessage());
      }
    }

    boolean mac = System.getProperty("os.name", "").toLowerCase(Locale.ROOT).contains("mac");
    return base.resolve("lib").resolve("shared").resolve(mac ? "libant.dylib" : "libant.so");
  }

  @SuppressWarnings("restricted")
  private static SymbolLookup open() {
    Path library = locate().toAbsolutePath();
    if (!Files.isRegularFile(library)) {
      throw new UnsatisfiedLinkError("the Ant shared library was not found at " + library);
    }

    try {
      return SymbolLookup.libraryLookup(library, Arena.global());
    } catch (IllegalArgumentException error) {
      throw new UnsatisfiedLinkError("cannot load " + library + ": " + error.getMessage());
    }
  }

  @SuppressWarnings("restricted")
  private static MethodHandle link(String function, MemoryLayout result, MemoryLayout... parameters) {
    String name = "Ant_Embed_" + function;
    MemorySegment symbol = LIBRARY.find(name).orElseThrow(() -> new UnsatisfiedLinkError("missing symbol " + name));
    FunctionDescriptor descriptor =
      result == null ? FunctionDescriptor.ofVoid(parameters) : FunctionDescriptor.of(result, parameters);
    return LINKER.downcallHandle(symbol, descriptor);
  }

  private static RuntimeException failure(Throwable error) {
    if (error instanceof RuntimeException runtime) return runtime;
    if (error instanceof Error fatal) throw fatal;
    return new IllegalStateException(error);
  }

  @SuppressWarnings("restricted")
  static String version() {
    try {
      MemorySegment text = (MemorySegment) VERSION.invokeExact();
      return text.reinterpret(Long.MAX_VALUE).getString(0);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static MemorySegment create(MemorySegment options) {
    try {
      return (MemorySegment) CREATE.invokeExact(options);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void destroy(MemorySegment js) {
    try {
      DESTROY.invokeExact(js);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void collectGarbage(MemorySegment js) {
    try {
      COLLECT_GARBAGE.invokeExact(js);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void interrupt(MemorySegment js) {
    try {
      INTERRUPT.invokeExact(js);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void clearInterrupt(MemorySegment js) {
    try {
      CLEAR_INTERRUPT.invokeExact(js);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean isInterrupt(long value) {
    try {
      return (boolean) IS_INTERRUPT.invokeExact(value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean isHeapLimit(MemorySegment js, long value) {
    try {
      return (boolean) IS_HEAP_LIMIT.invokeExact(js, value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long undefined() {
    try {
      return (long) UNDEFINED.invokeExact();
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long nullValue() {
    try {
      return (long) NULL.invokeExact();
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long fromBoolean(boolean value) {
    try {
      return (long) FROM_BOOLEAN.invokeExact(value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long fromNumber(double value) {
    try {
      return (long) FROM_NUMBER.invokeExact(value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long global(MemorySegment js) {
    try {
      return (long) GLOBAL.invokeExact(js);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long createString(MemorySegment js, MemorySegment text, long length) {
    try {
      return (long) CREATE_STRING.invokeExact(js, text, length);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long createObject(MemorySegment js) {
    try {
      return (long) CREATE_OBJECT.invokeExact(js);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long createArray(MemorySegment js) {
    try {
      return (long) CREATE_ARRAY.invokeExact(js);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long createPromise(MemorySegment js) {
    try {
      return (long) CREATE_PROMISE.invokeExact(js);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long createError(MemorySegment js, int kind, MemorySegment message, long length) {
    try {
      return (long) CREATE_ERROR.invokeExact(js, kind, message, length);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long createExternal(MemorySegment js, MemorySegment tag, MemorySegment data, MemorySegment finalize) {
    try {
      return (long) CREATE_EXTERNAL.invokeExact(js, tag, data, finalize);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long createFunction(
    MemorySegment js, MemorySegment name, long length, int arity,
    MemorySegment function, MemorySegment data, MemorySegment finalize
  ) {
    try {
      return (long) CREATE_FUNCTION.invokeExact(js, name, length, arity, function, data, finalize);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static int typeOf(long value) {
    try {
      return (int) TYPE_OF.invokeExact(value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean isArray(long value) {
    try {
      return (boolean) IS_ARRAY.invokeExact(value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean isPromise(long value) {
    try {
      return (boolean) IS_PROMISE.invokeExact(value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean isError(long value) {
    try {
      return (boolean) IS_ERROR.invokeExact(value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean isProxy(long value) {
    try {
      return (boolean) IS_PROXY.invokeExact(value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean strictEquals(MemorySegment js, long left, long right) {
    try {
      return (boolean) STRICT_EQUALS.invokeExact(js, left, right);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long exceptionValue(MemorySegment js, long exception) {
    try {
      return (long) EXCEPTION_VALUE.invokeExact(js, exception);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static MemorySegment captureDiagnostics(MemorySegment js, long exception) {
    try {
      return (MemorySegment) CAPTURE_DIAGNOSTICS.invokeExact(js, exception);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void freeDiagnostics(MemorySegment diagnostics) {
    try {
      FREE_DIAGNOSTICS.invokeExact(diagnostics);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long promiseException(MemorySegment js, long promise) {
    try {
      return (long) PROMISE_EXCEPTION.invokeExact(js, promise);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean toBoolean(MemorySegment js, long value) {
    try {
      return (boolean) TO_BOOLEAN.invokeExact(js, value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static double asNumber(long value) {
    try {
      return (double) AS_NUMBER.invokeExact(value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static MemorySegment externalData(long value, MemorySegment tag) {
    try {
      return (MemorySegment) EXTERNAL_DATA.invokeExact(value, tag);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static MemorySegment stringData(MemorySegment js, long value, MemorySegment length) {
    try {
      return (MemorySegment) STRING_DATA.invokeExact(js, value, length);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean toNumber(MemorySegment js, long value, MemorySegment number, MemorySegment out) {
    try {
      return (boolean) TO_NUMBER.invokeExact(js, value, number, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean toString(MemorySegment js, long value, MemorySegment out) {
    try {
      return (boolean) TO_STRING.invokeExact(js, value, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean inspect(MemorySegment js, long value, MemorySegment out) {
    try {
      return (boolean) INSPECT.invokeExact(js, value, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean get(MemorySegment js, long object, MemorySegment key, long length, MemorySegment out) {
    try {
      return (boolean) GET.invokeExact(js, object, key, length, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean set(MemorySegment js, long object, MemorySegment key, long length, long value, MemorySegment out) {
    try {
      return (boolean) SET.invokeExact(js, object, key, length, value, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean has(MemorySegment js, long object, MemorySegment key, long length, MemorySegment out) {
    try {
      return (boolean) HAS.invokeExact(js, object, key, length, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean delete(MemorySegment js, long object, MemorySegment key, long length, MemorySegment out) {
    try {
      return (boolean) DELETE.invokeExact(js, object, key, length, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean getValue(MemorySegment js, long object, long key, MemorySegment out) {
    try {
      return (boolean) GET_VALUE.invokeExact(js, object, key, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean setValue(MemorySegment js, long object, long key, long value, MemorySegment out) {
    try {
      return (boolean) SET_VALUE.invokeExact(js, object, key, value, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean hasValue(MemorySegment js, long object, long key, MemorySegment out) {
    try {
      return (boolean) HAS_VALUE.invokeExact(js, object, key, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean deleteValue(MemorySegment js, long object, long key, MemorySegment out) {
    try {
      return (boolean) DELETE_VALUE.invokeExact(js, object, key, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean getIndex(MemorySegment js, long object, int index, MemorySegment out) {
    try {
      return (boolean) GET_INDEX.invokeExact(js, object, index, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean setIndex(MemorySegment js, long object, int index, long value, MemorySegment out) {
    try {
      return (boolean) SET_INDEX.invokeExact(js, object, index, value, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean keys(MemorySegment js, long object, MemorySegment out) {
    try {
      return (boolean) KEYS.invokeExact(js, object, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static long arrayLength(MemorySegment js, long array) {
    try {
      return (long) ARRAY_LENGTH.invokeExact(js, array);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void arrayPush(MemorySegment js, long array, long value) {
    try {
      ARRAY_PUSH.invokeExact(js, array, value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean eval(MemorySegment js, MemorySegment source, long length, MemorySegment out) {
    try {
      return (boolean) EVAL.invokeExact(js, source, length, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean evalModule(
    MemorySegment js, MemorySegment name, long nameLength,
    MemorySegment source, long length, MemorySegment out
  ) {
    try {
      return (boolean) EVAL_MODULE.invokeExact(js, name, nameLength, source, length, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean importModule(MemorySegment js, MemorySegment specifier, long length, MemorySegment out) {
    try {
      return (boolean) IMPORT.invokeExact(js, specifier, length, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean construct(MemorySegment js, long constructor, MemorySegment args, long count, MemorySegment out) {
    try {
      return (boolean) CONSTRUCT.invokeExact(js, constructor, args, count, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean call(
    MemorySegment js, long function, long self, MemorySegment args, long count, MemorySegment out
  ) {
    try {
      return (boolean) CALL.invokeExact(js, function, self, args, count, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean registerModule(
    MemorySegment js, MemorySegment specifier, long specifierLength, MemorySegment source, long length
  ) {
    try {
      return (boolean) REGISTER_MODULE.invokeExact(js, specifier, specifierLength, source, length);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void setModuleLoader(MemorySegment js, MemorySegment resolve, MemorySegment load, MemorySegment data) {
    try {
      SET_MODULE_LOADER.invokeExact(js, resolve, load, data);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void setUncaughtHandler(MemorySegment js, MemorySegment handler, MemorySegment data) {
    try {
      SET_UNCAUGHT_HANDLER.invokeExact(js, handler, data);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void resolvePromise(MemorySegment js, long promise, long value) {
    try {
      RESOLVE_PROMISE.invokeExact(js, promise, value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void rejectPromise(MemorySegment js, long promise, long value) {
    try {
      REJECT_PROMISE.invokeExact(js, promise, value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static int promiseState(MemorySegment js, long promise, MemorySegment out) {
    try {
      return (int) PROMISE_STATE.invokeExact(js, promise, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean await(MemorySegment js, long value, MemorySegment out) {
    try {
      return (boolean) AWAIT.invokeExact(js, value, out);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void runMicrotasks(MemorySegment js) {
    try {
      RUN_MICROTASKS.invokeExact(js);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void runLoop(MemorySegment js) {
    try {
      RUN_LOOP.invokeExact(js);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static boolean poll(MemorySegment js) {
    try {
      return (boolean) POLL.invokeExact(js);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static int retain(MemorySegment js, long value) {
    try {
      return (int) RETAIN.invokeExact(js, value);
    } catch (Throwable error) {
      throw failure(error);
    }
  }

  static void release(MemorySegment js, int handle) {
    try {
      RELEASE.invokeExact(js, handle);
    } catch (Throwable error) {
      throw failure(error);
    }
  }
}
