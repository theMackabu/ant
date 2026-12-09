package dev.ant.embed;

import java.util.Objects;

public final class JsException extends RuntimeException {
  private static final long serialVersionUID = 1L;

  private final ErrorKind kind;
  private final transient Value value;

  JsException(String message, Value value) {
    super(message);
    this.kind = ErrorKind.ERROR;
    this.value = value;
  }

  public JsException(String message) {
    this(ErrorKind.ERROR, message);
  }

  public JsException(ErrorKind kind, String message) {
    super(message);
    this.kind = Objects.requireNonNull(kind, "kind");
    this.value = null;
  }

  public static JsException of(Value value) {
    Objects.requireNonNull(value, "value");
    return new JsException(value.isolate().describe(value), value);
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

  public Value value() {
    return value;
  }
}
