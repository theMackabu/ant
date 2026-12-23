package dev.ant.embed;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.ref.Cleaner;
import java.lang.ref.Reference;
import java.util.ArrayList;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.atomic.AtomicBoolean;

public final class Value implements AutoCloseable {
  private static final class Root implements Runnable {
    private final ConcurrentLinkedQueue<Integer> queue;
    private final int handle;
    private final AtomicBoolean done = new AtomicBoolean();

    Root(ConcurrentLinkedQueue<Integer> queue, int handle) {
      this.queue = queue;
      this.handle = handle;
    }

    boolean claim() {
      return done.compareAndSet(false, true);
    }

    @Override
    public void run() {
      if (claim()) queue.add(handle);
    }
  }

  private final Isolate isolate;
  private final long raw;
  private final Root root;
  private final Cleaner.Cleanable cleanable;
  private volatile boolean closed;

  Value(Isolate isolate, long raw) {
    this.isolate = isolate;
    this.raw = raw;
    this.root = null;
    this.cleanable = null;
  }

  Value(Isolate isolate, long raw, int handle) {
    this.isolate = isolate;
    this.raw = raw;
    this.root = new Root(isolate.released, handle);
    this.cleanable = Isolate.CLEANER.register(this, root);
  }

  long raw() {
    if (closed) throw new IllegalStateException("value is closed");
    return raw;
  }

  boolean usableIn(Isolate other) {
    return isolate == other && !closed;
  }

  private int kind() {
    isolate.enter();
    try {
      return Native.typeOf(raw());
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public Isolate isolate() {
    return isolate;
  }

  public boolean isClosed() {
    return closed;
  }

  @Override
  public void close() {
    if (root == null || closed) return;
    closed = true;

    if (root.claim()) {
      if (isolate.owns(Thread.currentThread())) isolate.release(root.handle);
      else root.queue.add(root.handle);
    }

    cleanable.clean();
  }

  public JsType type() {
    return JsType.of(kind());
  }

  public boolean isUndefined() {
    return type() == JsType.UNDEFINED;
  }

  public boolean isNull() {
    return type() == JsType.NULL;
  }

  public boolean isNullish() {
    JsType type = type();
    return type == JsType.UNDEFINED || type == JsType.NULL;
  }

  public boolean isBoolean() {
    return type() == JsType.BOOLEAN;
  }

  public boolean isNumber() {
    return type() == JsType.NUMBER;
  }

  public boolean isBigInt() {
    return type() == JsType.BIGINT;
  }

  public boolean isString() {
    return type() == JsType.STRING;
  }

  public boolean isSymbol() {
    return type() == JsType.SYMBOL;
  }

  public boolean isObject() {
    return type() == JsType.OBJECT;
  }

  public boolean isFunction() {
    return type() == JsType.FUNCTION;
  }

  public boolean isArray() {
    isolate.enter();
    try {
      return Native.isArray(raw());
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public boolean isPromise() {
    isolate.enter();
    try {
      return Native.isPromise(raw());
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public boolean isError() {
    isolate.enter();
    try {
      return Native.isError(raw());
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public boolean isProxy() {
    isolate.enter();
    try {
      return Native.isProxy(raw());
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public boolean truthy() {
    MemorySegment js = isolate.enter();
    try {
      return Native.toBoolean(js, raw());
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public Boolean asBoolean() {
    return isBoolean() ? Boolean.valueOf(truthy()) : null;
  }

  public Double asNumber() {
    isolate.enter();
    try {
      long value = raw();
      return Native.typeOf(value) == JsType.NUMBER.ordinal() ? Double.valueOf(Native.asNumber(value)) : null;
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public String asString() {
    MemorySegment js = isolate.enter();
    try {
      return isolate.stringData(js, raw());
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public double toNumber() {
    MemorySegment js = isolate.enter();
    try {
      isolate.settle(Native.toNumber(js, raw(), isolate.number, isolate.out));
      return isolate.number.get(ValueLayout.JAVA_DOUBLE, 0);
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  private String text(boolean inspect) {
    MemorySegment js = isolate.enter();
    try {
      boolean ok = inspect ? Native.inspect(js, raw(), isolate.out) : Native.toString(js, raw(), isolate.out);
      isolate.settle(ok);
      String text = isolate.stringData(js, isolate.out.get(ValueLayout.JAVA_LONG, 0));
      return text == null ? "" : text;
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public String coerceString() {
    return text(false);
  }

  public String inspect() {
    return text(true);
  }

  @Override
  public String toString() {
    if (closed || !isolate.owns(Thread.currentThread()) || isolate.isClosed()) {
      return "Value@" + Long.toHexString(raw);
    }

    try {
      return coerceString();
    } catch (JsException error) {
      return "[" + error.getMessage() + "]";
    }
  }

  public boolean strictEquals(Value other) {
    MemorySegment js = isolate.enter();
    try {
      return Native.strictEquals(js, raw(), isolate.check(other));
    } finally {
      Reference.reachabilityFence(this);
      Reference.reachabilityFence(other);
    }
  }

  public Value get(String key) {
    MemorySegment js = isolate.enter();
    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment name = Isolate.utf8(scratch, key);
      return isolate.finish(Native.get(js, raw(), name, name.byteSize(), isolate.out));
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public void set(String key, Object item) {
    MemorySegment js = isolate.enter();
    Value value = isolate.value(item);
    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment name = Isolate.utf8(scratch, key);
      isolate.settle(Native.set(js, raw(), name, name.byteSize(), isolate.check(value), isolate.out));
    } finally {
      isolate.discard(value, item);
      Reference.reachabilityFence(this);
      Reference.reachabilityFence(value);
    }
  }

  public boolean has(String key) {
    MemorySegment js = isolate.enter();
    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment name = Isolate.utf8(scratch, key);
      isolate.settle(Native.has(js, raw(), name, name.byteSize(), isolate.out));
      return Native.toBoolean(js, isolate.out.get(ValueLayout.JAVA_LONG, 0));
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public boolean delete(String key) {
    MemorySegment js = isolate.enter();
    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment name = Isolate.utf8(scratch, key);
      isolate.settle(Native.delete(js, raw(), name, name.byteSize(), isolate.out));
      return Native.toBoolean(js, isolate.out.get(ValueLayout.JAVA_LONG, 0));
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public Value get(Value key) {
    MemorySegment js = isolate.enter();
    try {
      return isolate.finish(Native.getValue(js, raw(), isolate.check(key), isolate.out));
    } finally {
      Reference.reachabilityFence(this);
      Reference.reachabilityFence(key);
    }
  }

  public void set(Value key, Object item) {
    MemorySegment js = isolate.enter();
    Value value = isolate.value(item);
    try {
      isolate.settle(Native.setValue(js, raw(), isolate.check(key), isolate.check(value), isolate.out));
    } finally {
      isolate.discard(value, item);
      Reference.reachabilityFence(this);
      Reference.reachabilityFence(key);
      Reference.reachabilityFence(value);
    }
  }

  public boolean has(Value key) {
    MemorySegment js = isolate.enter();
    try {
      isolate.settle(Native.hasValue(js, raw(), isolate.check(key), isolate.out));
      return Native.toBoolean(js, isolate.out.get(ValueLayout.JAVA_LONG, 0));
    } finally {
      Reference.reachabilityFence(this);
      Reference.reachabilityFence(key);
    }
  }

  public boolean delete(Value key) {
    MemorySegment js = isolate.enter();
    try {
      isolate.settle(Native.deleteValue(js, raw(), isolate.check(key), isolate.out));
      return Native.toBoolean(js, isolate.out.get(ValueLayout.JAVA_LONG, 0));
    } finally {
      Reference.reachabilityFence(this);
      Reference.reachabilityFence(key);
    }
  }

  public Value get(int index) {
    MemorySegment js = isolate.enter();
    if (index < 0) throw new IndexOutOfBoundsException(index);
    try {
      return isolate.finish(Native.getIndex(js, raw(), index, isolate.out));
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public void set(int index, Object item) {
    MemorySegment js = isolate.enter();
    if (index < 0) throw new IndexOutOfBoundsException(index);
    Value value = isolate.value(item);
    try {
      isolate.settle(Native.setIndex(js, raw(), index, isolate.check(value), isolate.out));
    } finally {
      isolate.discard(value, item);
      Reference.reachabilityFence(this);
      Reference.reachabilityFence(value);
    }
  }

  public List<String> keys() {
    MemorySegment js = isolate.enter();
    try (Value names = isolate.finish(Native.keys(js, raw(), isolate.out))) {
      long count = Native.arrayLength(js, names.raw());
      List<String> keys = new ArrayList<>((int) Math.min(count, 1 << 16));

      for (int index = 0; index < count; index++) {
        isolate.settle(Native.getIndex(js, names.raw(), index, isolate.out));
        String key = isolate.stringData(js, isolate.out.get(ValueLayout.JAVA_LONG, 0));
        if (key != null) keys.add(key);
      }

      return keys;
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public int length() {
    MemorySegment js = isolate.enter();
    try {
      return (int) Math.min(Native.arrayLength(js, raw()), Integer.MAX_VALUE);
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public void push(Object item) {
    MemorySegment js = isolate.enter();
    Value value = isolate.value(item);
    try {
      long array = raw();
      if (!Native.isArray(array)) throw new IllegalStateException("push() requires an array");
      Native.arrayPush(js, array, isolate.check(value));
    } finally {
      isolate.discard(value, item);
      Reference.reachabilityFence(this);
      Reference.reachabilityFence(value);
    }
  }

  public List<Value> toList() {
    MemorySegment js = isolate.enter();
    try {
      int count = length();
      List<Value> items = new ArrayList<>(count);
      for (int index = 0; index < count; index++) {
        items.add(isolate.finish(Native.getIndex(js, raw(), index, isolate.out)));
      }
      return items;
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public Value call(Value self, Object... args) {
    MemorySegment js = isolate.enter();
    Value[] values = isolate.values(args);
    try (Arena scratch = Arena.ofConfined()) {
      long receiver = self == null ? Isolate.UNDEFINED : isolate.check(self);
      MemorySegment list = isolate.pack(scratch, values);
      return isolate.finish(Native.call(js, raw(), receiver, list, values.length, isolate.out));
    } finally {
      isolate.discard(values, args);
      Reference.reachabilityFence(this);
      Reference.reachabilityFence(self);
      Reference.reachabilityFence(values);
    }
  }

  public Value callMethod(String name, Object... args) {
    try (Value method = get(name)) {
      return method.call(this, args);
    }
  }

  public Value construct(Object... args) {
    MemorySegment js = isolate.enter();
    Value[] values = isolate.values(args);
    try (Arena scratch = Arena.ofConfined()) {
      MemorySegment list = isolate.pack(scratch, values);
      return isolate.finish(Native.construct(js, raw(), list, values.length, isolate.out));
    } finally {
      isolate.discard(values, args);
      Reference.reachabilityFence(this);
      Reference.reachabilityFence(values);
    }
  }

  private void settlePromise(Object item, boolean fulfilled) {
    MemorySegment js = isolate.enter();
    Value value = isolate.value(item);
    try {
      long promise = raw();
      if (!Native.isPromise(promise)) throw new IllegalStateException("value is not a promise");
      if (fulfilled) Native.resolvePromise(js, promise, isolate.check(value));
      else Native.rejectPromise(js, promise, isolate.check(value));
    } finally {
      isolate.discard(value, item);
      Reference.reachabilityFence(this);
      Reference.reachabilityFence(value);
    }
  }

  public void resolve(Object item) {
    settlePromise(item, true);
  }

  public void reject(Object item) {
    settlePromise(item, false);
  }

  public PromiseState promiseState() {
    MemorySegment js = isolate.enter();
    try {
      return PromiseState.of(Native.promiseState(js, raw(), isolate.out));
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public Value promiseResult() {
    MemorySegment js = isolate.enter();
    try {
      Native.promiseState(js, raw(), isolate.out);
      return isolate.wrap(isolate.out.get(ValueLayout.JAVA_LONG, 0));
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public Object external() {
    isolate.enter();
    try {
      MemorySegment data = Native.externalData(raw(), Isolate.externalTag());
      return data.equals(MemorySegment.NULL) ? null : isolate.binding(data);
    } finally {
      Reference.reachabilityFence(this);
    }
  }

  public <T> T external(Class<T> type) {
    Objects.requireNonNull(type, "type");
    Object payload = external();
    return type.isInstance(payload) ? type.cast(payload) : null;
  }
}
