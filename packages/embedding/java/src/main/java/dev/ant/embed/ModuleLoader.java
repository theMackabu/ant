package dev.ant.embed;

public interface ModuleLoader {
  Value resolve(Isolate isolate, String specifier, String referrer) throws Exception;

  Value load(Isolate isolate, String key) throws Exception;
}
