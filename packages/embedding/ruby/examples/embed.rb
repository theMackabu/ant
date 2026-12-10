# frozen_string_literal: true

$LOAD_PATH.unshift(File.expand_path("../lib", __dir__))
require "ant"

def header(number, title)
  puts
  puts "════════════════════════════════════════════════════════════"
  puts "  Example #{number}: #{title}"
  puts "────────────────────────────────────────────────────────────"
  puts
end

def expect(actual, expected)
  return actual if actual == expected

  raise "expected #{expected.inspect}, got #{actual.inspect}"
end

def basic_eval
  header(1, "Basic Evaluation")
  Ant::Isolate.open do |js|
    result = js.eval("1 + 2 * 3")
    puts "  Result: #{result}"
    puts "  Engine: #{Ant.version}"
    expect(result.to_ruby, 7)
  end
end

def host_functions
  header(2, "Ruby Functions")
  Ant::Isolate.open do |js|
    global = js.global
    calls = 0

    global["add"] = js.function("add", 2) do |a, b|
      raise TypeError, "add() expects two numbers" unless a&.number? && b&.number?

      a.to_f + b.to_f
    end

    global["greet"] = lambda do |name|
      raise TypeError, "greet() expects a string" unless name.string?

      "Hello, #{name}!"
    end

    global["createPoint"] = lambda do |x, y|
      calls += 1
      { x: x, y: y }
    end

    puts "  add(10, 32) = #{expect(js.eval('add(10, 32)').to_ruby, 42)}"
    puts "  greet('World') = #{expect(js.eval("greet('World')").to_ruby, 'Hello, World!')}"
    puts "  distance² = #{expect(js.eval('let p = createPoint(3, 4); p.x * p.x + p.y * p.y').to_ruby, 25)}"
    puts "  createPoint was called #{expect(calls, 1)} time(s)"
    puts "  add('a') -> #{expect(js.eval("try { add('a') } catch (e) { String(e) }").to_ruby, 'TypeError: add() expects two numbers')}"
  end
end

def objects_and_arrays
  header(3, "Objects and Arrays")
  Ant::Isolate.open do |js|
    global = js.global

    config = js.object(debug: true, version: 1.0, name: "MyApp")
    global["config"] = config

    numbers = js.array
    [10, 20, 30].each { |n| numbers << n }
    global["numbers"] = numbers
    global["nested"] = { tags: %w[a b], limits: { low: 1, high: 9 } }

    summary = js.eval("config.name + ' v' + config.version + ' - sum: ' + numbers.reduce((a, b) => a + b, 0)")
    puts "  Result: #{expect(summary.to_s, 'MyApp v1 - sum: 60')}"
    puts "  config keys: #{expect(config.keys, %w[debug version name]).inspect}"
    puts "  numbers[1]: #{expect(numbers[1].to_ruby, 20)}"
    puts "  doubled: #{expect(numbers.map { |n| n.to_ruby * 2 }, [20, 40, 60]).inspect}"
    puts "  nested: #{expect(js.eval('nested').to_ruby, { 'tags' => %w[a b], 'limits' => { 'low' => 1, 'high' => 9 } }).inspect}"
    puts "  inspect: #{config.inspect}"
  end
end

def error_handling
  header(4, "Error Handling")
  Ant::Isolate.open do |js|
    ["let x = {", "undefinedVariable + 1", "throw { code: 42 }", "null.property"].each do |source|
      js.eval(source)
      raise "unexpected success for #{source}"
    rescue Ant::JSError => error
      puts "  #{source.ljust(24)} -> #{error.message}"
    end

    begin
      js.eval("throw new RangeError('too far')")
      raise "unexpected success"
    rescue Ant::JSError => error
      thrown = error.value
      expect(thrown["name"].to_s, "RangeError")
      puts "  thrown name: #{thrown['name']}, message: #{thrown['message']}"
    end
  end
end

def call_js_from_ruby
  header(5, "Calling JS from Ruby")
  Ant::Isolate.open do |js|
    mod = js.eval_module("embed/call.mjs", <<~JS)
      export function multiply(a, b) { return a * b }
      export function formatName(first, last) { return last + ', ' + first }
      export class Counter { count = 0; increment() { return ++this.count } }
    JS

    product = mod["multiply"].call(6, 7)
    puts "  multiply(6, 7) = #{expect(product.to_ruby, 42)}"

    name = mod.call_method("formatName", "John", "Doe")
    puts "  formatName('John', 'Doe') = #{expect(name.to_s, 'Doe, John')}"

    counter = mod["Counter"].new_instance
    3.times { counter.call_method("increment") }
    puts "  counter.count = #{expect(counter['count'].to_ruby, 3)}"
  end
end

def rooted_values
  header(6, "Values Survive Garbage Collection")
  Ant::Isolate.open do |js|
    kept = Array.new(1000) { |index| js.eval("({ index: #{index}, label: 'item-' + #{index} })") }

    js.eval("for (let i = 0; i < 200000; i++) ({ junk: [i, 'x' + i] })")
    js.collect_garbage
    GC.start

    puts "  kept #{kept.length} objects, last label: #{expect(kept[999]['label'].to_s, 'item-999')}"
  end
end

def async_and_event_loop
  header(7, "Async & Event Loop")
  Ant::Isolate.open do |js|
    mod = js.eval_module("embed/async.mjs", <<~JS)
      export const results = [];
      setTimeout(() => results.push('timer 1 (50ms)'), 50);
      setTimeout(() => results.push('timer 2 (10ms)'), 10);
      Promise.resolve('promise 1').then(v => results.push(v));
      queueMicrotask(() => results.push('microtask'));
      results.push('sync');
      export const later = () => new Promise(resolve => setTimeout(() => resolve('awaited'), 5));
    JS

    awaited = js.wait(mod.call_method("later"))
    puts "  wait(): #{expect(awaited.to_s, 'awaited')}"

    js.run_loop
    order = mod["results"].to_ruby
    expect(order.first, "sync")
    expect(order.last(2), ["timer 2 (10ms)", "timer 1 (50ms)"])
    expect(order.sort, ["microtask", "promise 1", "sync", "timer 1 (50ms)", "timer 2 (10ms)"])
    puts "  Execution order:"
    order.each_with_index { |item, index| puts "    #{index + 1}. #{item}" }

    promise = js.promise
    js.global["hostPromise"] = promise
    js.global["report"] = ->(text) { puts "  host promise resolved with #{text}" }
    js.eval("hostPromise.then(v => report(v))")
    promise.resolve("a value from Ruby")
    js.run_microtasks
    expect(promise.promise_state, :fulfilled)
  end
end

class Sandbox
  def resolve(specifier, referrer)
    puts "  resolve: '#{specifier}' from #{referrer}"
    { "./math" => "app:math", "node:fs" => "app:fs", "host:config" => "app:config" }[specifier]
  end

  def load(key)
    puts "  load:    #{key}"
    case key
    when "app:math" then "export const square = x => x * x;"
    when "app:fs" then "export function readFileSync() { throw new Error('no filesystem in the sandbox') }"
    when "app:config" then { tenant: "acme", limit: 3 }
    else raise "Cannot load '#{key}'"
    end
  end
end

def sandboxed_modules
  header(8, "Sandboxed Modules")
  Ant::Isolate.open(bare: true) do |js|
    begin
      js.eval_module("sandbox/untrusted.mjs", "import fs from 'node:fs'; export const leaked = fs.readFileSync('/etc/passwd', 'utf8');")
      raise "a bare isolate loaded node:fs"
    rescue Ant::JSError => error
      puts "  No loader:   #{error.message}"
      puts
    end

    js.module_loader = Sandbox.new

    mod = js.eval_module("sandbox/main.mjs", <<~JS)
      import { square } from './math';
      import config from 'host:config';
      import { readFileSync } from 'node:fs';
      export const area = square(config.limit);
      export const tenant = config.tenant;
      export let fsError;
      try { readFileSync('/etc/passwd') } catch (e) { fsError = e.message }
    JS

    puts
    puts "  area:        #{expect(mod['area'].to_ruby, 9)}"
    puts "  tenant:      #{expect(mod['tenant'].to_s, 'acme')}"
    puts "  node:fs:     #{expect(mod['fsError'].to_s, 'no filesystem in the sandbox')}"
  end
end

def stopping_a_script
  header(9, "Stopping a Script")
  Ant::Isolate.open(interruptible: true) do |js|
    stopped = begin
      js.eval("for (;;) {}", timeout: 0.05)
      "ran to completion"
    rescue Ant::Interrupted => error
      error.message
    end

    puts "  for (;;) {}: #{expect(stopped, 'Error [ERR_SCRIPT_EXECUTION_INTERRUPTED]: Script execution interrupted')}"
    puts "  afterwards:  #{expect(js.eval('6 * 7').to_ruby, 42)}"
  end
end

basic_eval
host_functions
objects_and_arrays
error_handling
call_js_from_ruby
rooted_values
async_and_event_loop
sandboxed_modules
stopping_a_script
