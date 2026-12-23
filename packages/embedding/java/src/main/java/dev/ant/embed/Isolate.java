package dev.ant.embed;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.lang.ref.Cleaner;
import java.lang.ref.Reference;
import java.nio.charset.StandardCharsets;
import java.time.Duration;
import java.util.HashMap;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.ScheduledThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

public final class Isolate implements AutoCloseable {
  static final long UNDEFINED = Native.undefined();
  static final long NULL = Native.nullValue();
  static final Cleaner CLEANER = Cleaner.create();

  private static final int FLAG_BARE = 1;
  private static final int FLAG_INTERRUPTIBLE = 2;
  private static final int FLAG_WEB = 4;
  private static final int TYPE_OBJECT = JsType.OBJECT.ordinal();
  private static final int TYPE_FUNCTION = JsType.FUNCTION.ordinal();

  private static final ConcurrentHashMap<Integer, Isolate> ISOLATES = new ConcurrentHashMap<>();
  private static final AtomicInteger NEXT_ID = new AtomicInteger(1);

  private static final MemorySegment EXTERNAL_TAG = Arena.global().allocate(8);
  private static final MemorySegment FUNCTION_STUB = stub(
    "onCall",
    FunctionDescriptor.of(ValueLayout.JAVA_BOOLEAN, ValueLayout.ADDRESS, ValueLayout.ADDRESS, ValueLayout.ADDRESS)
  );
  private static final MemorySegment RESOLVE_STUB = stub(
    "onResolve",
    FunctionDescriptor.of(
      ValueLayout.JAVA_BOOLEAN, ValueLayout.ADDRESS, ValueLayout.ADDRESS,
      ValueLayout.ADDRESS, ValueLayout.ADDRESS, ValueLayout.ADDRESS
    )
  );
  private static final MemorySegment LOAD_STUB = stub(
    "onLoad",
    FunctionDescriptor.of(
      ValueLayout.JAVA_BOOLEAN, ValueLayout.ADDRESS, ValueLayout.ADDRESS, ValueLayout.ADDRESS, ValueLayout.ADDRESS
    )
  );
  private static final MemorySegment UNCAUGHT_STUB = stub(
    "onUncaught",
    FunctionDescriptor.ofVoid(ValueLayout.ADDRESS, ValueLayout.JAVA_LONG, ValueLayout.JAVA_LONG, ValueLayout.ADDRESS)
  );
  private static final MemorySegment FINALIZE_STUB = stub("onFinalize", FunctionDescriptor.ofVoid(ValueLayout.ADDRESS));

  final Thread owner;
  final MemorySegment out;
  final MemorySegment number;
  final MemorySegment length;
  final ConcurrentLinkedQueue<Integer> released = new ConcurrentLinkedQueue<>();

  private final int id;
  private final boolean bare;
  private final boolean web;
  private final boolean interruptible;
  private final Object gate = new Object();
  private final Arena arena;
  private final Map<Integer, Object> bindings = new HashMap<>();
  private final Value undefined;
  private final Value nullValue;
  private final Value trueValue;
  private final Value falseValue;

  private volatile MemorySegment target;
  private MemorySegment js;
  private ModuleLoader loader;
  private UncaughtHandler uncaughtHandler;
  private int nextBinding = 1;
  private int handles;
  private int depth;

  public static final class Options {
    private boolean bare;
    private boolean web;
    private boolean interruptible;
    private String[] args = new String[0];
    private long heapLimit;

    public Options bare() {
      bare = true;
      return this;
    }

    public Options web() {
      web = true;
      return this;
    }

    public Options interruptible() {
      interruptible = true;
      return this;
    }

    public Options args(String... args) {
      this.args = args == null ? new String[0] : args.clone();
      return this;
    }

    public Options heapLimit(long bytes) {
      if (bytes < 0) throw new IllegalArgumentException("a heap limit must not be negative");
      heapLimit = bytes;
      return this;
    }
  }

  private static final class Watchdog implements Runnable {
    static final ScheduledThreadPoolExecutor TIMER = timer();

    private final Isolate isolate;
    private boolean finished;
    private boolean fired;

    Watchdog(Isolate isolate) {
      this.isolate = isolate;
    }

    private static ScheduledThreadPoolExecutor timer() {
      ScheduledThreadPoolExecutor timer = new ScheduledThreadPoolExecutor(1, task -> {
        Thread thread = new Thread(task, "ant-embed-watchdog");
        thread.setDaemon(true);
        return thread;
      });
      timer.setRemoveOnCancelPolicy(true);
      timer.setKeepAliveTime(10, TimeUnit.SECONDS);
      timer.allowCoreThreadTimeOut(true);
      return timer;
    }

    static long nanos(Duration timeout) {
      try {
        return Math.max(0, timeout.toNanos());
      } catch (ArithmeticException overflow) {
        return timeout.isNegative() ? 0 : Long.MAX_VALUE;
      }
    }

    @Override
    public synchronized void run() {
      if (finished) return;
      fired = true;
      isolate.interrupt();
    }

    synchronized boolean finish() {
      finished = true;
      return fired;
    }
  }

  private Isolate(boolean bare, boolean web, boolean interruptible, String[] args, long heapLimit) {
    Thread current = Thread.currentThread();
    if (current.isVirtual()) {
      throw new IllegalStateException("an isolate cannot be created on a virtual thread; use a platform thread");
    }

    for (String arg : args) {
      if (arg == null || arg.indexOf('\0') >= 0) {
        throw new IllegalArgumentException("isolate arguments must be non-null and free of NUL characters");
      }
    }

    this.owner = current;
    this.bare = bare;
    this.web = web;
    this.interruptible = interruptible;
    this.id = NEXT_ID.getAndIncrement();
    if (id <= 0) throw new IllegalStateException("isolate ids are exhausted");

    this.arena = Arena.ofConfined();

    try {
      this.out = arena.allocate(ValueLayout.JAVA_LONG);
      this.number = arena.allocate(ValueLayout.JAVA_DOUBLE);
      this.length = arena.allocate(ValueLayout.JAVA_LONG);

      MemorySegment options = arena.allocate(40, 8);
      options.set(ValueLayout.JAVA_INT, 0, (bare ? FLAG_BARE : 0) | (web ? FLAG_WEB : 0) | (interruptible ? FLAG_INTERRUPTIBLE : 0));
      options.set(ValueLayout.JAVA_LONG, 32, heapLimit);

      if (args.length > 0) {
        MemorySegment argv = arena.allocate(ValueLayout.ADDRESS, args.length + 1L);
        for (int index = 0; index < args.length; index++) {
          argv.setAtIndex(ValueLayout.ADDRESS, index, arena.allocateFrom(args[index]));
        }
        argv.setAtIndex(ValueLayout.ADDRESS, args.length, MemorySegment.NULL);
        options.set(ValueLayout.JAVA_INT, 4, args.length);
        options.set(ValueLayout.ADDRESS, 8, argv);
      }

      MemorySegment created = Native.create(options);
      if (created.equals(MemorySegment.NULL)) throw new IllegalStateException("failed to create an isolate");
      this.js = created;
    } catch (Throwable error) {
      arena.close();
      throw error;
    }

    this.undefined = new Value(this, UNDEFINED);
    this.nullValue = new Value(this, NULL);
    this.trueValue = new Value(this, Native.fromBoolean(true));
    this.falseValue = new Value(this, Native.fromBoolean(false));
    ISOLATES.put(id, this);
    this.target = js;
  }

  public static Isolate create(String... args) {
    return new Isolate(false, false, false, args == null ? new String[0] : args.clone(), 0);
  }

  public static Isolate create(Options options) {
    Objects.requireNonNull(options, "options");
    return new Isolate(options.bare, options.web, options.interruptible, options.args.clone(), options.heapLimit);
  }

  public static Isolate bare() {
    return new Isolate(true, false, false, new String[0], 0);
  }

  public static Isolate web() {
    return new Isolate(false, true, false, new String[0], 0);
  }

  public static String version() {
    return Native.version();
  }

  @SuppressWarnings("restricted")
  private static MemorySegment stub(String name, FunctionDescriptor descriptor) {
    try {
      MethodType type = descriptor.toMethodType();
      MethodHandle target = MethodHandles.lookup().findStatic(Isolate.class, name, type);
      return Native.LINKER.upcallStub(target, descriptor, Arena.global());
    } catch (ReflectiveOperationException error) {
      throw new ExceptionInInitializerError(error);
    }
  }

  private static MemorySegment data(int isolate, int binding) {
    return MemorySegment.ofAddress(((long) isolate << 32) | (binding & 0xFFFFFFFFL));
  }

  @SuppressWarnings("restricted")
  private static String text(MemorySegment pointer) {
    if (pointer.equals(MemorySegment.NULL)) return "";
    return pointer.reinterpret(Long.MAX_VALUE).getString(0);
  }

  @SuppressWarnings("restricted")
  private static boolean onCall(MemorySegment js, MemorySegment call, MemorySegment result) {
    try {
      MemorySegment frame = call.reinterpret(40);
      long data = frame.get(ValueLayout.ADDRESS, 32).address();
      Isolate isolate = ISOLATES.get((int) (data >>> 32));
      if (isolate == null) return false;
      return isolate.dispatch(frame, result.reinterpret(8), (int) data);
    } catch (Throwable error) {
      return false;
    }
  }

  @SuppressWarnings("restricted")
  private static boolean onResolve(
    MemorySegment js, MemorySegment specifier, MemorySegment referrer, MemorySegment data, MemorySegment result
  ) {
    try {
      Isolate isolate = ISOLATES.get((int) data.address());
      if (isolate == null) return false;
      return isolate.resolve(specifier, referrer, result.reinterpret(8));
    } catch (Throwable error) {
      return false;
    }
  }

  @SuppressWarnings("restricted")
  private static boolean onLoad(MemorySegment js, MemorySegment key, MemorySegment data, MemorySegment result) {
    try {
      Isolate isolate = ISOLATES.get((int) data.address());
      if (isolate == null) return false;
      return isolate.load(key, result.reinterpret(8));
    } catch (Throwable error) {
      return false;
    }
  }

  private static void onUncaught(MemorySegment js, long promise, long reason, MemorySegment data) {
    try {
      Isolate isolate = ISOLATES.get((int) data.address());
      if (isolate != null) isolate.uncaught(promise, reason);
    } catch (Throwable error) {
      return;
    }
  }

  private static void onFinalize(MemorySegment data) {
    try {
      long encoded = data.address();
      Isolate isolate = ISOLATES.get((int) (encoded >>> 32));
      if (isolate != null) isolate.bindings.remove((int) encoded);
    } catch (Throwable error) {
      return;
    }
  }

  private boolean dispatch(MemorySegment frame, MemorySegment result, int binding) {
    CallInfo info = null;
    depth++;

    try {
      if (!(bindings.get(binding) instanceof HostFunction function)) {
        throw new IllegalStateException("host function is no longer registered");
      }

      info = new CallInfo(this, frame);
      Value value = function.call(info);
      result.set(ValueLayout.JAVA_LONG, 0, value == null ? UNDEFINED : check(value));
      Reference.reachabilityFence(value);
      return true;
    } catch (Throwable error) {
      return fail(error, result);
    } finally {
      if (info != null) info.finish();
      depth--;
    }
  }

  private boolean resolve(MemorySegment specifier, MemorySegment referrer, MemorySegment result) {
    depth++;

    try {
      ModuleLoader current = loader;
      if (current == null) throw new IllegalStateException("no module loader is installed");

      Value value = current.resolve(this, text(specifier), text(referrer));
      result.set(ValueLayout.JAVA_LONG, 0, value == null ? UNDEFINED : check(value));
      Reference.reachabilityFence(value);
      return true;
    } catch (Throwable error) {
      return fail(error, result);
    } finally {
      depth--;
    }
  }

  private boolean load(MemorySegment key, MemorySegment result) {
    depth++;

    try {
      ModuleLoader current = loader;
      if (current == null) throw new IllegalStateException("no module loader is installed");

      String name = text(key);
      Value value = current.load(this, name);
      if (value == null) throw new IllegalStateException("Cannot load '" + name + "'");

      result.set(ValueLayout.JAVA_LONG, 0, check(value));
      Reference.reachabilityFence(value);
      return true;
    } catch (Throwable error) {
      return fail(error, result);
    } finally {
      depth--;
    }
  }

  private void uncaught(long promise, long reason) {
    depth++;

    try {
      UncaughtHandler current = uncaughtHandler;
      if (current != null) current.handle(this, promise == UNDEFINED ? null : wrap(promise), wrap(reason));
    } catch (Throwable error) {
      owner.getUncaughtExceptionHandler().uncaughtException(owner, error);
    } finally {
      depth--;
    }
  }

  private boolean fail(Throwable error, MemorySegment result) {
    try {
      long raw;

      if (error instanceof JsException thrown && thrown.value() != null && thrown.value().usableIn(this)) {
        raw = thrown.value().raw();
      } else {
        ErrorKind kind = error instanceof JsException thrown ? thrown.kind() : ErrorKind.ERROR;
        String message = error.getMessage();
        if (message == null) message = error.getClass().getName();

        try (Arena scratch = Arena.ofConfined()) {
          MemorySegment bytes = utf8(scratch, message);
          raw = Native.createError(js, kind.ordinal(), bytes, bytes.byteSize());
        }
      }

      result.set(ValueLayout.JAVA_LONG, 0, raw);
    } catch (Throwable nested) {
      result.set(ValueLayout.JAVA_LONG, 0, UNDEFINED);
    } finally {
      Reference.reachabilityFence(error);
    }

    return false;
  }

  static MemorySegment utf8(Arena scratch, String text) {
    byte[] bytes = Objects.requireNonNull(text, "text").getBytes(StandardCharsets.UTF_8);
    MemorySegment buffer = scratch.allocate(bytes.length + 1L);
    MemorySegment.copy(bytes, 0, buffer, ValueLayout.JAVA_BYTE, 0, bytes.length);
    return buffer.asSlice(0, bytes.length);
  }

  private IllegalStateException wrongThread(Thread current) {
    if (current.isVirtual()) {
      return new IllegalStateException(
        "an isolate cannot be used from a virtual thread; it belongs to platform thread '" + owner.getName() + "'"
      );
    }
    return new IllegalStateException(
      "isolate belongs to thread '" + owner.getName() + "' but was used from '" + current.getName() + "'"
    );
  }

  MemorySegment enter() {
    Thread current = Thread.currentThread();
    if (current != owner) throw wrongThread(current);

    MemorySegment raw = js;
    if (raw == null) throw new IllegalStateException("isolate is closed");
    if (!released.isEmpty()) drain(raw);
    return raw;
  }

  private void drain(MemorySegment raw) {
    Integer handle;
    while ((handle = released.poll()) != null) {
      Native.release(raw, handle);
      handles--;
    }
  }

  boolean owns(Thread thread) {
    return thread == owner;
  }

  void release(int handle) {
    MemorySegment raw = js;
    if (raw == null) return;
    Native.release(raw, handle);
    handles--;
  }

  Value wrap(long raw) {
    if (raw == UNDEFINED) return undefined;
    if (raw == NULL) return nullValue;

    int handle = Native.retain(js, raw);
    if (handle == 0) return new Value(this, raw);

    handles++;
    return new Value(this, raw, handle);
  }

  long check(Value value) {
    if (value.isolate() != this) throw new IllegalArgumentException("value belongs to another isolate");
    return value.raw();
  }

  JsException thrown(long raw) {
    return thrown(wrap(raw));
  }

  JsException thrown(Value value) {
    String message = describe(value);
    boolean interrupt = Native.isInterrupt(value.raw());
    return new JsException(message, value, interrupt, interrupt && isHeapLimit(value));
  }

  private boolean isHeapLimit(Value value) {
    MemorySegment raw = enter();

    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment name = utf8(scratch, "code");
      if (!Native.get(raw, check(value), name, name.byteSize(), out)) return false;
      return "ERR_HEAP_LIMIT_EXCEEDED".equals(stringData(raw, out.get(ValueLayout.JAVA_LONG, 0)));
    } finally {
      Reference.reachabilityFence(value);
    }
  }

  Value finish(boolean ok) {
    long raw = out.get(ValueLayout.JAVA_LONG, 0);
    if (ok) return wrap(raw);
    throw thrown(raw);
  }

  void settle(boolean ok) {
    if (!ok) throw thrown(out.get(ValueLayout.JAVA_LONG, 0));
  }

  @SuppressWarnings("restricted")
  String stringData(MemorySegment raw, long value) {
    MemorySegment data = Native.stringData(raw, value, length);
    if (data.equals(MemorySegment.NULL)) return null;

    long size = length.get(ValueLayout.JAVA_LONG, 0);
    if (size == 0) return "";
    return new String(data.reinterpret(size).toArray(ValueLayout.JAVA_BYTE), StandardCharsets.UTF_8);
  }

  String describe(Value value) {
    MemorySegment raw = enter();

    try {
      if (Native.toString(raw, check(value), out)) {
        String text = stringData(raw, out.get(ValueLayout.JAVA_LONG, 0));
        if (text != null) return text;
      }
      return "uncaught exception";
    } finally {
      Reference.reachabilityFence(value);
    }
  }

  Value[] values(Object[] items) {
    if (items == null) return new Value[0];
    Value[] converted = new Value[items.length];
    for (int index = 0; index < items.length; index++) converted[index] = value(items[index]);
    return converted;
  }

  void discard(Value[] converted, Object[] items) {
    for (int index = 0; index < converted.length; index++) {
      if (converted[index] != null && converted[index] != items[index]) converted[index].close();
    }
  }

  void discard(Value converted, Object item) {
    if (converted != null && converted != item) converted.close();
  }

  MemorySegment pack(Arena scratch, Value[] items) {
    if (items.length == 0) return MemorySegment.NULL;
    MemorySegment list = scratch.allocate(ValueLayout.JAVA_LONG, items.length);
    for (int index = 0; index < items.length; index++) list.setAtIndex(ValueLayout.JAVA_LONG, index, check(items[index]));
    return list;
  }

  Object binding(MemorySegment data) {
    long encoded = data.address();
    if ((int) (encoded >>> 32) != id) return null;
    return bindings.get((int) encoded);
  }

  private int bind(Object target) {
    int binding;
    do {
      binding = nextBinding++;
    } while (binding == 0 || bindings.containsKey(binding));

    bindings.put(binding, target);
    return binding;
  }

  public Thread thread() {
    return owner;
  }

  public boolean isBare() {
    return bare;
  }

  public boolean isWeb() {
    return web;
  }

  public boolean isInterruptible() {
    return interruptible;
  }

  public boolean isClosed() {
    if (Thread.currentThread() != owner) throw wrongThread(Thread.currentThread());
    return js == null;
  }

  public int handleCount() {
    if (!isClosed()) enter();
    return handles;
  }

  public int bindingCount() {
    if (!isClosed()) enter();
    return bindings.size();
  }

  public Value global() {
    return wrap(Native.global(enter()));
  }

  public Value undefined() {
    enter();
    return undefined;
  }

  public Value nullValue() {
    enter();
    return nullValue;
  }

  public Value bool(boolean value) {
    enter();
    return value ? trueValue : falseValue;
  }

  public Value number(double value) {
    enter();
    return new Value(this, Native.fromNumber(value));
  }

  public Value string(String text) {
    MemorySegment raw = enter();

    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment bytes = utf8(scratch, text);
      return wrap(Native.createString(raw, bytes, bytes.byteSize()));
    }
  }

  public Value object() {
    return wrap(Native.createObject(enter()));
  }

  public Value array() {
    return wrap(Native.createArray(enter()));
  }

  public Value promise() {
    return wrap(Native.createPromise(enter()));
  }

  public Value error(ErrorKind kind, String message) {
    MemorySegment raw = enter();
    Objects.requireNonNull(kind, "kind");

    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment bytes = utf8(scratch, message);
      return wrap(Native.createError(raw, kind.ordinal(), bytes, bytes.byteSize()));
    }
  }

  public Value value(Object item) {
    switch (item) {
      case null -> {
        return nullValue();
      }
      case Value value -> {
        enter();
        check(value);
        return value;
      }
      case CharSequence text -> {
        return string(text.toString());
      }
      case Boolean flag -> {
        return bool(flag);
      }
      case Number numeric -> {
        return number(numeric.doubleValue());
      }
      case Character character -> {
        return string(character.toString());
      }
      default -> throw new IllegalArgumentException("cannot convert " + item.getClass().getName() + " to a JavaScript value");
    }
  }

  public Value function(String name, int arity, HostFunction function) {
    MemorySegment raw = enter();
    Objects.requireNonNull(function, "function");
    if (arity < 0) throw new IllegalArgumentException("arity must not be negative");

    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment bytes = utf8(scratch, name);
      int binding = bind(function);

      long created = Native.createFunction(
        raw, bytes, bytes.byteSize(), arity, FUNCTION_STUB, data(id, binding), FINALIZE_STUB
      );

      if (Native.typeOf(created) != TYPE_FUNCTION) {
        bindings.remove(binding);
        throw new IllegalStateException("failed to create a host function");
      }

      return wrap(created);
    }
  }

  public Value external(Object payload) {
    MemorySegment raw = enter();
    Objects.requireNonNull(payload, "payload");

    int binding = bind(payload);
    long created = Native.createExternal(raw, EXTERNAL_TAG, data(id, binding), FINALIZE_STUB);

    if (Native.typeOf(created) != TYPE_OBJECT) {
      bindings.remove(binding);
      throw new IllegalStateException("failed to create an external");
    }

    return wrap(created);
  }

  static MemorySegment externalTag() {
    return EXTERNAL_TAG;
  }

  public Value eval(String source) {
    MemorySegment raw = enter();

    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment bytes = utf8(scratch, source);
      return finish(Native.eval(raw, bytes, bytes.byteSize(), out));
    }
  }

  public Value eval(String source, Duration timeout) {
    MemorySegment raw = enter();
    Objects.requireNonNull(source, "source");
    long delay = Watchdog.nanos(Objects.requireNonNull(timeout, "timeout"));
    if (!interruptible) throw new IllegalStateException("a timeout needs an isolate created with interruptible()");

    Watchdog watchdog = new Watchdog(this);
    ScheduledFuture<?> pending = Watchdog.TIMER.schedule(watchdog, delay, TimeUnit.NANOSECONDS);

    try {
      return eval(source);
    } finally {
      pending.cancel(false);
      if (watchdog.finish()) Native.clearInterrupt(raw);
    }
  }

  public Value evalModule(String name, String source) {
    MemorySegment raw = enter();

    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment title = utf8(scratch, name);
      MemorySegment bytes = utf8(scratch, source);
      return finish(Native.evalModule(raw, title, title.byteSize(), bytes, bytes.byteSize(), out));
    }
  }

  public Value importModule(String specifier) {
    MemorySegment raw = enter();

    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment bytes = utf8(scratch, specifier);
      return finish(Native.importModule(raw, bytes, bytes.byteSize(), out));
    }
  }

  public void registerModule(String specifier, String source) {
    MemorySegment raw = enter();

    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment name = utf8(scratch, specifier);
      MemorySegment bytes = utf8(scratch, source);

      if (!Native.registerModule(raw, name, name.byteSize(), bytes, bytes.byteSize())) {
        throw new IllegalArgumentException("module specifier '" + specifier + "' is invalid or already taken");
      }
    }
  }

  public void setModuleLoader(ModuleLoader loader) {
    MemorySegment raw = enter();
    this.loader = loader;

    if (loader == null) {
      Native.setModuleLoader(raw, MemorySegment.NULL, MemorySegment.NULL, MemorySegment.NULL);
    } else {
      Native.setModuleLoader(raw, RESOLVE_STUB, LOAD_STUB, MemorySegment.ofAddress(id));
    }
  }

  public void setUncaughtHandler(UncaughtHandler handler) {
    MemorySegment raw = enter();
    this.uncaughtHandler = handler;

    if (handler == null) {
      Native.setUncaughtHandler(raw, MemorySegment.NULL, MemorySegment.NULL);
    } else {
      Native.setUncaughtHandler(raw, UNCAUGHT_STUB, MemorySegment.ofAddress(id));
    }
  }

  public Value await(Object item) {
    MemorySegment raw = enter();
    Value value = value(item);

    try {
      return finish(Native.await(raw, check(value), out));
    } finally {
      discard(value, item);
      Reference.reachabilityFence(value);
    }
  }

  public void runMicrotasks() {
    Native.runMicrotasks(enter());
  }

  public void runLoop() {
    Native.runLoop(enter());
  }

  public boolean poll() {
    return Native.poll(enter());
  }

  public void collectGarbage() {
    Native.collectGarbage(enter());
  }

  public void interrupt() {
    synchronized (gate) {
      MemorySegment raw = target;
      if (raw != null) Native.interrupt(raw);
    }
  }

  public void clearInterrupt() {
    Native.clearInterrupt(enter());
  }

  @Override
  public void close() {
    Thread current = Thread.currentThread();
    if (current != owner) throw wrongThread(current);

    MemorySegment raw = js;
    if (raw == null) return;
    if (depth > 0) throw new IllegalStateException("an isolate cannot be closed from inside one of its callbacks");

    synchronized (gate) {
      target = null;
    }

    drain(raw);
    Native.destroy(raw);

    js = null;
    loader = null;
    uncaughtHandler = null;
    handles = 0;
    ISOLATES.remove(id);
    released.clear();
    arena.close();
  }
}
