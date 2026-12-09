package dev.ant.embed;

public enum JsType {
  UNDEFINED,
  NULL,
  BOOLEAN,
  NUMBER,
  BIGINT,
  STRING,
  SYMBOL,
  OBJECT,
  FUNCTION;

  private static final JsType[] ALL = values();

  static JsType of(int raw) {
    return raw >= 0 && raw < ALL.length ? ALL[raw] : UNDEFINED;
  }
}
