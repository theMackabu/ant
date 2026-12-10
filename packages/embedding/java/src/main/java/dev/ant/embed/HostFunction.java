package dev.ant.embed;

@FunctionalInterface
public interface HostFunction {
  Value call(CallInfo info) throws Exception;
}
