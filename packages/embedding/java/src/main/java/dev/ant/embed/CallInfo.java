package dev.ant.embed;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.ArrayList;
import java.util.List;

public final class CallInfo {
  private final Isolate isolate;
  private final long thisRaw;
  private final long targetRaw;
  private final long[] raws;
  private final Value[] values;
  private Value thisValue;
  private Value newTarget;
  private boolean active = true;

  @SuppressWarnings("restricted")
  CallInfo(Isolate isolate, MemorySegment frame) {
    this.isolate = isolate;
    this.thisRaw = frame.get(ValueLayout.JAVA_LONG, 0);
    this.targetRaw = frame.get(ValueLayout.JAVA_LONG, 8);

    long count = frame.get(ValueLayout.JAVA_LONG, 24);
    if (count < 0 || count > Integer.MAX_VALUE - 8) throw new IllegalStateException("invalid argument count");

    this.raws = count == 0
      ? new long[0]
      : frame.get(ValueLayout.ADDRESS, 16).reinterpret(count * 8).toArray(ValueLayout.JAVA_LONG);
    this.values = new Value[raws.length];
  }

  void finish() {
    active = false;
  }

  private void check() {
    isolate.enter();
    if (!active) throw new IllegalStateException("CallInfo is only valid during the host function call");
  }

  public Isolate isolate() {
    return isolate;
  }

  public Value thisValue() {
    if (thisValue == null) {
      check();
      thisValue = isolate.wrap(thisRaw);
    }
    return thisValue;
  }

  public Value newTarget() {
    if (newTarget == null) {
      check();
      newTarget = isolate.wrap(targetRaw);
    }
    return newTarget;
  }

  public boolean isConstruct() {
    return targetRaw != Isolate.UNDEFINED;
  }

  public int length() {
    return raws.length;
  }

  public Value arg(int index) {
    if (index < 0) throw new IndexOutOfBoundsException(index);
    if (index >= raws.length) return isolate.undefined();

    if (values[index] == null) {
      check();
      values[index] = isolate.wrap(raws[index]);
    }
    return values[index];
  }

  public List<Value> args() {
    List<Value> list = new ArrayList<>(raws.length);
    for (int index = 0; index < raws.length; index++) list.add(arg(index));
    return list;
  }
}
