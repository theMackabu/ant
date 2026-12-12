package dev.ant.embed;

import java.util.Objects;

public final class JsException extends RuntimeException {
  private static final long serialVersionUID = 1L;

  private final ErrorKind kind;
  private final boolean interrupt;
  private final boolean heapLimit;
  private final transient Value value;

  JsException(String message, Value value, boolean interrupt, boolean heapLimit) {
    super(message);
    this.kind = ErrorKind.ERROR;
    this.interrupt = interrupt;
    this.heapLimit = heapLimit;
    this.value = value;
  }

  public JsException(String message) {
    this(ErrorKind.ERROR, message);
  }

  public JsException(ErrorKind kind, String message) {
    super(message);
    this.kind = Objects.requireNonNull(kind, "kind");
    this.interrupt = false;
    this.heapLimit = false;
    this.value = null;
  }

  public static JsException of(Value value) {
    Objects.requireNonNull(value, "value");
    return value.isolate().thrown(value);
  }

  public static JsException typeError(String message) {
    return new JsException(ErrorKind.TYPE, message);
  }

  public static JsException rangeError(String message) {
    return new JsException(ErrorKind.RANGE, message);
  }

  public static JsException referenceError(String message) {
    return new JsException(ErrorKind.REFERENCE, message);
  }

  public static JsException syntaxError(String message) {
    return new JsException(ErrorKind.SYNTAX, message);
  }

  public ErrorKind kind() {
    return kind;
  }

  public boolean isThrown() {
    return value != null;
  }

  public boolean isInterrupt() {
    return interrupt;
  }

  public boolean isHeapLimitExceeded() {
    return heapLimit;
  }

  public Value value() {
    return value;
  }
}
