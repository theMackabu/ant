package dev.ant.embed;

@FunctionalInterface
public interface UncaughtHandler {
  void handle(Isolate isolate, Value promise, Value reason) throws Exception;
}
