package dev.ant.embed;

public enum PromiseState {
  NOT_A_PROMISE,
  PENDING,
  FULFILLED,
  REJECTED;

  private static final PromiseState[] ALL = values();

  static PromiseState of(int raw) {
    return raw >= 0 && raw < ALL.length ? ALL[raw] : NOT_A_PROMISE;
  }
}
