package dev.ant.embed.test;

import java.util.Objects;

final class Check {
  interface Action {
    void run() throws Exception;
  }

  private Check() {}

  static void that(boolean condition, String message) {
    if (!condition) throw new AssertionError(message);
  }

  static void equal(Object expected, Object actual) {
    if (!Objects.equals(expected, actual)) {
      throw new AssertionError("expected <" + expected + "> but was <" + actual + ">");
    }
  }

  static void number(double expected, Double actual) {
    if (actual == null || Double.compare(expected, actual) != 0) {
      throw new AssertionError("expected number <" + expected + "> but was <" + actual + ">");
    }
  }

  static <T extends Throwable> T thrown(Class<T> type, Action action) {
    try {
      action.run();
    } catch (Throwable error) {
      if (type.isInstance(error)) return type.cast(error);
      throw new AssertionError("expected " + type.getSimpleName() + " but caught " + error, error);
    }
    throw new AssertionError("expected " + type.getSimpleName() + " but nothing was thrown");
  }
}
