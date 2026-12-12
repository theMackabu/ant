# frozen_string_literal: true

$LOAD_PATH.unshift(File.expand_path("../lib", __dir__))
require "ant"
require "minitest/autorun"

class TestEmbed < Minitest::Test
  def isolate(**options, &block)
    Ant::Isolate.open(**options, &block)
  end

  def churn(js)
    3.times do
      js.eval("for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })")
      js.collect_garbage
    end
  end

  def thrown
    yield
    flunk "expected a JavaScript error"
  rescue Ant::JSError => error
    error
  end

  def test_version
    assert_match(/\A\d+\.\d+/, Ant.version)
  end

  def test_values_round_trip
    isolate do |js|
      assert_equal 7, js.eval("1 + 2 * 3").to_ruby
      assert_equal "ab", js.eval("'a' + 'b'").to_ruby
      assert_equal true, js.eval("true").to_ruby
      assert_nil js.eval("null").to_ruby
      assert_nil js.eval("undefined").to_ruby
      assert_equal 1.5, js.eval("3 / 2").to_ruby
      assert_instance_of Float, js.eval("1e300").to_ruby
      assert_predicate js.eval("0 / 0").to_ruby, :nan?
      assert_equal 12_345_678_901_234_567_890, js.eval("12345678901234567890n").to_ruby
      assert_nil js.eval("1").as_string
      assert_equal "x", js.eval("'x'").as_string

      assert_equal :undefined, js.undefined.type
      assert_equal :null, js.null.type
      assert_equal :boolean, js.boolean(true).type
      assert_equal :number, js.number(1).type
      assert_equal :bigint, js.eval("10n").type
      assert_equal :symbol, js.eval("Symbol()").type
      assert_equal :object, js.eval("new Map()").type
      assert_equal :function, js.eval("Math.max").type
      assert_predicate js.eval("[1]"), :array?
      assert_predicate js.eval("Promise.resolve()"), :promise?
      assert_predicate js.eval("new TypeError('x')"), :error?
      assert_predicate js.null, :nullish?
      refute_predicate js.eval("({})"), :array?

      text = js.string("héllo \u{1f41c}")
      assert_equal "héllo \u{1f41c}", text.to_ruby
      assert_equal Encoding::UTF_8, text.to_ruby.encoding
      assert_equal 8, text["length"].to_ruby
      assert_equal "", js.string("").to_ruby
      assert_equal "latin é", js.value("latin é".encode(Encoding::ISO_8859_1)).to_ruby
      assert_equal "sym", js.value(:sym).to_ruby

      assert_equal 42.0, js.eval("'42'").to_f
      assert_equal 42, js.eval("'42.9'").to_i
      assert_raises(Ant::JSError) { js.eval("Symbol()").to_f }
      assert_raises(Ant::JSError) { js.eval("({ toString() { throw new Error('no text') } })").to_s }
      assert_equal "1,2,3", js.eval("[1, [2, 3]]").to_s
      assert_equal "custom", "#{js.eval("({ toString() { return 'custom' } })")}"

      assert_predicate js.eval("'x'"), :truthy?
      assert_predicate js.eval("''"), :falsy?
      assert_predicate js.eval("0"), :falsy?
      assert_predicate js.eval("({})"), :truthy?

      assert js.string("same").strict_equal?(js.eval("'sa' + 'me'"))
      assert js.string("same").strict_equal?("same")
      refute js.number(1).strict_equal?("1")
      assert js.value(3).strict_equal?(3.0)
      assert_equal js.eval("'a'"), js.string("a")
      refute_equal js.eval("({})"), js.eval("({})")
      refute_equal js.number(1), 1
    end
  end

  def test_conversion_into_javascript
    isolate do |js|
      js.global["data"] = { name: "ant", "count" => 3, list: [1, 2.5, nil, true, "s", :sym], nested: { deep: [[]] } }
      assert_equal '{"name":"ant","count":3,"list":[1,2.5,null,true,"s","sym"],"nested":{"deep":[[]]}}', js.eval("JSON.stringify(data)").to_ruby

      round = js.eval("data").to_ruby
      assert_equal({ "name" => "ant", "count" => 3, "list" => [1, 2.5, nil, true, "s", "sym"], "nested" => { "deep" => [[]] } }, round)
      assert_equal({ name: "ant", count: 3 }, js.eval("({ name: data.name, count: data.count })").to_ruby(symbolize_names: true))

      same = js.eval("({})")
      assert_same same, js.value(same)

      assert_raises(TypeError) { js.value(Object.new) }
      assert_raises(TypeError) { js.value({ 1 => 2 }) }

      cyclic = []
      cyclic << cyclic
      assert_raises(ArgumentError) { js.value(cyclic) }
      shared = [1]
      assert_equal [[1], [1]], js.value([shared, shared]).to_ruby

      loop_object = js.eval("const o = { list: [] }; o.list.push(o); o")
      assert_raises(Ant::Error) { loop_object.to_ruby }

      mixed = js.eval("({ fn() { return 1 }, sym: Symbol.iterator, promise: Promise.resolve(1) })").to_ruby
      assert_predicate mixed["fn"], :function?
      assert_predicate mixed["sym"], :symbol?
      assert_predicate mixed["promise"], :promise?
    end
  end

  def test_objects_and_arrays
    isolate do |js|
      object = js.object
      object["name"] = "ant"
      object[:count] = 3
      object["nested"] = js.eval("({ deep: [1, 2, 3] })")

      assert_equal "ant", object["name"].to_ruby
      assert_predicate object["missing"], :undefined?
      assert object.key?("count")
      assert object.delete(:count)
      refute object.key?("count")
      assert_equal %w[name nested], object.keys
      assert_equal 3, object["nested"]["deep"].length
      assert_equal [["name", "ant"]], object.each_pair.first(1).map { |key, value| [key, value.to_ruby] }

      symbol = js.eval("Symbol.for('key')")
      refute object.key?(symbol)
      object[symbol] = 9
      assert_equal 9, object[symbol].to_ruby
      assert object.key?(symbol)
      assert object.delete(symbol)
      refute object.key?(symbol)
      assert_raises(Ant::JSError) { js.number(1).key?(symbol) }

      assert_equal "'quoted'", js.string("quoted").inspect
      assert_equal "[ 1, 'two' ]", js.eval("[1, 'two']").inspect
      assert_equal "1,two", js.eval("[1, 'two']").to_s

      array = js.array
      4.times { |n| array.push(n * 10) }
      array[5] = "tail"
      assert_equal 6, array.length
      assert_equal 20, array[2].to_ruby
      assert_equal "tail", array[-1].to_ruby
      assert_predicate array[4], :undefined?
      assert_predicate array[-7], :undefined?
      assert_predicate array[99], :undefined?
      assert_raises(IndexError) { array[-7] = 1 }
      assert_raises(TypeError) { object.push(1) }
      assert_raises(TypeError) { object.each { |item| item } }

      assert_equal [0, 10, 20, 30, nil, "tail"], array.map(&:to_ruby)
      assert_equal [0, 10, 20, 30, nil, "tail"], array.to_ruby
      assert_equal 60, array.first(4).sum(&:to_ruby)
      assert_equal [[0, 10], [20, 30]], array.each_slice(2).first(2).map { |pair| pair.map(&:to_ruby) }
      assert_equal 0, array.each.next.to_ruby
      assert_equal [1, 2, 3], js.array([1, 2, 3]).to_ruby
      assert_equal({ "a" => 1 }, js.object(a: 1).to_ruby)

      growing = js.eval("[1]")
      seen = []
      growing.each do |item|
        seen << item.to_ruby
        growing << (seen.length + 1) if seen.length < 3
      end
      assert_equal [1, 2, 3], seen

      js.global["hostArray"] = array
      assert_equal 4, js.eval("hostArray.filter(x => typeof x === 'number').length").to_ruby
      assert_predicate object["nothing"].length, :zero?
      assert_equal 5, js.string("hello").length
      assert_predicate js.object, :empty?
      assert_equal 3, js.eval("({ a: 1, b: 2, total() { return this.a + this.b } })").call_method(:total).to_ruby
      assert_equal 2, js.eval("Array").construct(1, 2).length
      assert_equal 8, js.eval("(function () { return this.base + arguments.length })").call_with({ base: 6 }, 1, 2).to_ruby
    end
  end

  def test_errors_carry_the_thrown_value
    isolate do |js|
      syntax = thrown { js.eval("let x = {") }
      assert_match(/\ASyntaxError/, syntax.message)
      assert_equal "SyntaxError", syntax.value["name"].to_ruby
      assert_kind_of StandardError, syntax

      primitive = thrown { js.eval("throw 42") }
      assert_equal "42", primitive.message
      assert_equal 42, primitive.value.to_ruby

      marker = js.eval("globalThis.marker = { tag: 'original' }; marker")
      identity = thrown { js.eval("throw marker") }
      assert identity.value.strict_equal?(marker)

      getter = js.eval("({ get boom() { throw new RangeError('getter failed') } })")
      assert_equal "RangeError: getter failed", thrown { getter["boom"] }.message

      setter = js.eval("({ set boom(v) { throw new Error('setter failed') } })")
      assert_equal "Error: setter failed", thrown { setter["boom"] = 1 }.message

      assert_equal "TypeError: Cannot read properties of null", thrown { js.null["x"] }.message
      assert_raises(Ant::JSError) { js.undefined["x"] = 1 }
      assert_raises(Ant::JSError) { js.number(1).call }
      assert_raises(Ant::JSError) { js.eval("(() => 1)").construct }
      assert_equal "uncaught exception", thrown { js.eval("throw { toString() { throw new Error('opaque') } }") }.message
      assert_equal 4, js.eval("2 + 2").to_ruby

      host = js.error("out of range", :range)
      assert_predicate host, :error?
      assert_equal "RangeError: out of range", host.to_s
      assert_raises(ArgumentError) { js.error("x", :bogus) }

      isolate do |other|
        assert_raises(Ant::Error) { other.global["foreign"] = marker }
        refute_equal marker, other.eval("({})")
      end
    end
  end

  def shout(value)
    "#{value}!"
  end

  def test_host_functions
    isolate do |js|
      global = js.global
      calls = 0

      add = js.function("add", 2) do |*args|
        calls += 1
        raise TypeError, "add() expects two numbers, got #{args.length}" unless args.length == 2 && args.all?(&:number?)

        args.sum(&:to_f)
      end

      global["add"] = add
      assert_equal 42, js.eval("add(10, 32)").to_ruby
      assert_equal "add:2", js.eval("add.name + ':' + add.length").to_ruby
      assert_equal 3, add.call(1, 2).to_ruby
      assert_equal 2, calls

      assert_equal "TypeError: add() expects two numbers, got 1", js.eval("try { add(1) } catch (e) { e.constructor.name + ': ' + e.message }").to_ruby
      assert_equal "TypeError: add() expects two numbers, got 0", thrown { add.call }.message

      global["readThis"] = js.function("readThis") do
        call = js.current_call
        refute_predicate call, :construct?
        assert_predicate call[7], :undefined?
        assert_equal 0, call.length
        call.this["name"]
      end
      assert_equal "receiver", js.eval("readThis.call({ name: 'receiver' })").to_ruby
      assert_nil js.current_call

      global["Point"] = js.function("Point", 1) do |x|
        assert_predicate js.current_call, :construct?
        js.current_call.this["x"] = x
        nil
      end
      assert_equal 5, js.eval("const p = new Point(5); p instanceof Point ? p.x : -1").to_ruby

      global["padded"] = ->(a, b) { [a.undefined?, b.undefined?] }
      assert_equal [false, true], js.eval("padded(1)").to_ruby
      assert_equal [false, false], js.eval("padded(1, 2, 3)").to_ruby
      assert_equal 2, js.eval("padded.length").to_ruby

      global["viaMethod"] = method(:shout)
      assert_equal "text!", js.eval("viaMethod('text')").to_ruby
      assert_equal "undefined!", js.eval("viaMethod()").to_ruby

      global["structured"] = -> { { list: [1, { two: 2 }], echo: ->(value) { value } } }
      assert_equal 2, js.eval("structured().list[1].two").to_ruby
      assert_equal "back", js.eval("structured().echo('back')").to_ruby

      global["nest"] = ->(depth) { depth.to_i.zero? ? "bottom" : js.eval("nest(#{depth.to_i - 1})") }
      assert_equal "bottom", js.eval("nest(5)").to_ruby
      assert_equal 4, js.eval("add(1, 3)").to_ruby
    end
  end

  def test_host_function_errors
    isolate do |js|
      global = js.global

      global["relay"] = ->(callback) { callback.call }
      assert_equal true, js.eval("const marker = { tag: 'original' }; var caught; try { relay(() => { throw marker }) } catch (e) { caught = e } caught === marker").to_ruby

      global["rethrow"] = lambda do |value|
        raise Ant::JSError.new(value: value)
      end
      assert_equal true, js.eval("const token = Symbol('token'); try { rethrow(token) } catch (e) { caught = e } caught === token").to_ruby

      global["explode"] = -> { raise "kaboom" }
      assert_equal "Error: kaboom", js.eval("try { explode() } catch (e) { e.constructor.name + ': ' + e.message }").to_ruby
      assert_equal "Error: kaboom", thrown { js.eval("explode()") }.message

      global["range"] = -> { raise RangeError, "too far" }
      assert_equal "RangeError", js.eval("try { range() } catch (e) { e.constructor.name }").to_ruby

      global["argument"] = -> { raise ArgumentError, "bad argument" }
      assert_equal "TypeError: bad argument", js.eval("try { argument() } catch (e) { e.constructor.name + ': ' + e.message }").to_ruby

      global["plain"] = -> { raise Ant::JSError, "plain message" }
      assert_equal "Error: plain message", js.eval("try { plain() } catch (e) { e.constructor.name + ': ' + e.message }").to_ruby

      global["unconvertible"] = -> { Object.new }
      assert_match(/\ATypeError: cannot convert Object/, thrown { js.eval("unconvertible()") }.message)

      global["thrower"] = -> { throw :escape, 1 }
      escaped = catch(:escape) do
        assert_match(/non-local exit/, thrown { js.eval("thrower()") }.message)
        :contained
      end
      assert_equal :contained, escaped

      global["breaker"] = js.function("breaker") { break 1 }
      assert_raises(Ant::JSError) { js.eval("breaker()") }

      global["interrupt"] = -> { raise Interrupt, "stop" }
      interrupted = assert_raises(Interrupt) { js.eval("try { interrupt() } catch (e) {} 'swallowed'") }
      assert_equal "stop", interrupted.message

      global["closer"] = -> { js.close }
      assert_match(/cannot be closed/, thrown { js.eval("closer()") }.message)

      assert_equal 2, js.eval("1 + 1").to_ruby
    end
  end

  def test_procs_are_released_with_their_function
    js = Ant::Isolate.new
    baseline = js.binding_count
    8.times { js.function("temporary") { nil } }
    assert_equal baseline + 8, js.binding_count

    GC.start
    churn(js)
    after_collection = js.binding_count
    assert_operator after_collection, :<, baseline + 8

    js.global["kept"] = js.function("kept") { "still here" }
    js.global["external"] = js.external(Object.new)
    GC.start
    churn(js)
    assert_equal after_collection + 2, js.binding_count
    assert_equal "still here", js.eval("kept()").to_ruby

    js.close
    assert_equal 0, js.binding_count
  end

  def build_graph(js)
    Array.new(256) { |index| js.eval("({ index: #{index}, label: 'item-' + #{index}, items: [#{index}] })") }
  end

  def test_heap_stored_values_survive_collection
    isolate do |js|
      kept = build_graph(js)

      20_000.times { js.object }
      GC.start
      churn(js)

      kept.each_with_index do |value, index|
        assert_equal "item-#{index}", value["label"].to_ruby
        assert_equal index, value["items"][0].to_ruby
      end

      copies = kept.map(&:dup)
      kept.each(&:release)
      kept = nil
      GC.start
      churn(js)
      assert_equal 255, copies[255]["index"].to_ruby
      assert_equal [255], copies[255]["items"].to_ruby
    end
  end

  def weak_targets(js, count)
    Array.new(count) { |index| js.eval("(() => { const target = { index: #{index} }; refs.push(new WeakRef(target)); return target })()") }
  end

  def test_finalizer_queued_handles_are_drained
    isolate do |js|
      js.eval("globalThis.refs = []; globalThis.alive = () => refs.filter(ref => ref.deref() !== undefined).length")
      held = weak_targets(js, 200)
      churn(js)
      assert_equal 200, js.eval("alive()").to_ruby
      js.run_microtasks
      churn(js)
      assert_equal 200, js.eval("alive()").to_ruby
      js.run_microtasks

      held = nil
      4.times { GC.start }
      assert_operator js.pending_releases, :>, 0

      js.eval("0")
      assert_equal 0, js.pending_releases
      churn(js)
      assert_operator js.eval("alive()").to_ruby, :<, 100
      assert_nil held
    end
  end

  def test_explicit_release
    isolate do |js|
      value = js.eval("({ a: 1 })")
      copy = value.dup
      value.release
      assert_predicate value, :released?
      assert_raises(Ant::ClosedError) { value["a"] }
      assert_raises(Ant::ClosedError) { js.global["x"] = value }
      assert_same value, value.release
      churn(js)
      assert_equal 1, copy["a"].to_ruby
      assert_match(/released/, value.inspect)
    end
  end

  def test_closed_isolates_leave_values_inert
    js = Ant::Isolate.new
    value = js.eval("({ a: 1 })")
    error = thrown { js.eval("throw new Error('kept')") }
    js.close
    js.close

    assert_predicate js, :closed?
    assert_raises(Ant::ClosedError) { js.eval("1") }
    assert_raises(Ant::ClosedError) { value["a"] }
    assert_raises(Ant::ClosedError) { value.to_ruby }
    assert_raises(Ant::ClosedError) { error.value.to_s }
    assert_equal "Error: kept", error.message
    assert_match(/closed/, value.inspect)
    refute_equal value, error.value
    assert_same value, value.release
    value = nil
    GC.start
    assert_nil value
  end

  def test_promises_and_event_loop
    isolate do |js|
      promise = js.promise
      assert_equal :pending, promise.promise_state
      assert_nil promise.promise_result
      assert_nil js.number(1).promise_state

      js.global["hostPromise"] = promise
      js.eval("globalThis.seen = []; hostPromise.then(v => seen.push(v))")
      promise.resolve("resolved")
      js.run_microtasks
      assert_equal "resolved", js.eval("seen.join()").to_ruby
      assert_equal :fulfilled, promise.promise_state
      assert_equal "resolved", promise.promise_result.to_ruby

      rejected = js.promise
      rejected.reject(7)
      assert_equal :rejected, rejected.promise_state
      assert_equal 7, rejected.promise_result.to_ruby
      assert_equal 7, thrown { js.wait(rejected) }.value.to_ruby

      assert_equal 5, js.wait(5).to_ruby
      assert_equal "later", js.wait(js.eval("new Promise(resolve => setTimeout(() => resolve('later'), 10))")).to_ruby
      assert_equal "method", js.eval("Promise.resolve('method')").await.to_ruby

      failing = js.eval("(async () => { await null; throw new Error('async failure') })()")
      assert_equal "Error: async failure", thrown { js.wait(failing) }.message

      js.global["hostAsync"] = lambda do
        pending = js.promise
        js.global["settle"] = ->(value) { pending.resolve(value) && nil }
        pending
      end
      assert_equal "from ruby", js.wait(js.eval("(async () => { setTimeout(() => settle('from ruby'), 5); return await hostAsync() })()")).to_ruby

      js.eval(<<~JS)
        globalThis.order = [];
        setTimeout(() => order.push('b'), 20);
        setTimeout(() => order.push('a'), 5);
        queueMicrotask(() => order.push('micro'));
        order.push('sync')
      JS
      js.run_loop
      assert_equal "sync,micro,a,b", js.eval("order.join()").to_ruby

      js.eval("globalThis.polled = false; setTimeout(() => { polled = true }, 5)")
      turns = 0
      turns += 1 while js.poll && turns < 100_000_000
      assert_predicate js.eval("polled"), :truthy?
    end
  end

  def test_modules
    isolate do |js|
      counter = js.eval_module("embed/counter.mjs", "let count = 0; export function increment() { return ++count } export const label = 'module';")
      assert_equal "module", counter["label"].to_ruby
      3.times { counter.call_method("increment") }
      assert_equal 4, counter.call_method("increment").to_ruby

      traced = js.eval_module("embed/traced.mjs", "export function trace() {\n  return new Error('here').stack\n}")
      assert_includes traced.call_method("trace").to_ruby, "at trace (embed/traced.mjs:2:"

      assert_raises(Ant::JSError) { js.eval_module("embed/broken.mjs", "export const = 1") }
      assert_raises(Ant::JSError) { js.eval_module("bad\0name.mjs", "export {}") }

      js.register_module("host:library", "export const answer = 42; export default 'host library';")
      assert_raises(Ant::Error) { js.register_module("host:library", "export {}") }

      consumer = js.eval_module("embed/consumer.mjs", "import text, { answer } from 'host:library'; export const seen = text + ':' + answer;")
      assert_equal "host library:42", consumer["seen"].to_ruby

      assert_predicate js.import("node:path")["join"], :function?
      assert_raises(Ant::JSError) { js.import("host:missing") }
    end
  end

  class Sandbox
    attr_reader :resolved, :loaded

    def initialize(js)
      @js = js
      @resolved = []
      @loaded = []
    end

    def reset
      @resolved.clear
      @loaded.clear
    end

    def resolve(specifier, referrer)
      raise "unexpected referrer #{referrer}" unless referrer.start_with?("sandbox/")

      @resolved << specifier
      case specifier
      when "./math" then "app:math"
      when "./fresh" then "app:fresh"
      when "host:config" then "app:config"
      when "host:object" then @js.object(direct: true)
      when "host:denied" then raise "denied by host"
      end
    end

    def load(key)
      @loaded << key
      case key
      when "app:math" then "export const square = x => x * x;"
      when "app:fresh" then "export const fresh = 'yes';"
      when "app:config" then { limit: 3 }
      else raise "unknown key #{key}"
      end
    end
  end

  def test_bare_isolate_with_loader
    isolate(bare: true) do |js|
      assert_equal "undefined", js.eval("typeof process").to_ruby
      assert_equal 6, js.eval("[1, 2, 3].map(x => x * 2).at(-1)").to_ruby
      assert_predicate thrown { js.eval_module("sandbox/untrusted.mjs", "import fs from 'node:fs';") }.value, :error?

      loader = Sandbox.new(js)
      js.module_loader = loader
      assert_same loader, js.module_loader
      assert_raises(ArgumentError) { js.module_loader = Object.new }

      main = js.eval_module("sandbox/main.mjs", "import { square } from './math'; import config from 'host:config'; export const area = square(config.limit);")
      assert_equal 9, main["area"].to_ruby
      assert_equal %w[./math host:config], loader.resolved
      assert_equal %w[app:math app:config], loader.loaded

      direct = js.eval_module("sandbox/direct.mjs", "import object from 'host:object'; export const direct = object.direct;")
      assert_equal true, direct["direct"].to_ruby

      denied = thrown { js.eval_module("sandbox/denied.mjs", "import 'host:denied';") }
      assert_equal "Error: denied by host", denied.message
      assert_raises(Ant::JSError) { js.eval_module("sandbox/missing.mjs", "import 'node:fs';") }

      loader.reset
      dynamic = js.eval_module("sandbox/dynamic.mjs", <<~JS)
        export let seen = [];
        import('./math').then(m => seen.push(m.square(4)));
        import('host:unknown').catch(e => seen.push(e.constructor.name));
      JS
      8.times { js.run_microtasks }
      assert_equal 2, dynamic["seen"].length
      assert_includes dynamic["seen"].to_ruby, 16
      assert_equal %w[./math host:unknown], loader.resolved.sort
      assert_empty loader.loaded

      loader.reset
      fresh = js.eval_module("sandbox/fresh.mjs", "export let value; import('./fresh').then(m => { value = m.fresh });")
      8.times { js.run_microtasks }
      assert_equal "yes", fresh["value"].to_ruby
      assert_equal ["./fresh"], loader.resolved
      assert_equal ["app:fresh"], loader.loaded

      js.module_loader = nil
      assert_raises(Ant::JSError) { js.eval_module("sandbox/after.mjs", "import './other';") }
    end
  end

  def check_uncaught(js, timers)
    seen = []
    handler = ->(promise, reason) { seen << [promise, reason] }
    js.uncaught_handler = handler
    assert_same handler, js.uncaught_handler
    assert_raises(ArgumentError) { js.uncaught_handler = Object.new }

    js.eval("Promise.reject(new Error('oopsie')); 0")
    js.run_loop
    assert_equal 1, seen.length
    promise, reason = seen.first
    assert_predicate promise, :promise?
    assert_predicate reason, :error?
    assert_equal "oopsie", reason["message"].to_ruby

    js.eval("Promise.reject(new Error('caught')).catch(() => {}); 0")
    js.run_loop
    assert_equal 1, seen.length

    if timers
      js.eval("setTimeout(() => { throw new Error('later') }, 0); 0")
      js.run_loop
      assert_equal 2, seen.length
      assert_nil seen.last.first
      assert_equal "later", seen.last.last["message"].to_ruby
    end

    js.uncaught_handler = ->(_promise, _reason) { seen << js.eval("6 * 7").to_ruby }
    js.eval("Promise.reject(new Error('reentrant')); 0")
    js.run_loop
    assert_equal 42, seen.pop

    js.uncaught_handler = ->(_promise, failure) { raise IndexError, failure["message"].to_ruby }
    js.eval("Promise.reject(new Error('raised')); 0")
    assert_equal "raised", assert_raises(IndexError) { js.run_loop }.message

    count = seen.length
    js.uncaught_handler = nil
    assert_nil js.uncaught_handler
    js.eval("Promise.reject(new Error('expected on stderr')); 0")
    js.run_loop
    assert_equal count, seen.length
    assert_equal 8, js.eval("4 + 4").to_ruby
  end

  def test_uncaught_errors_reach_the_handler
    isolate(bare: true) { |js| check_uncaught(js, false) }
    isolate { |js| check_uncaught(js, true) }
  end

  Tracked = Struct.new(:label)

  def test_externals
    isolate do |js|
      tracked = Tracked.new("wrapped")
      external = js.external(tracked)

      assert_predicate external, :external?
      assert_same tracked, external.external
      assert_same tracked, external.to_ruby
      refute_predicate js.object, :external?
      assert_nil js.object.external
      assert_nil js.number(1).external
      assert_nil js.external(nil).external
      assert_predicate js.external(nil), :external?

      js.global["wrapped"] = external
      js.global["labelOf"] = lambda do |value|
        raise TypeError, "not a Tracked" unless value.external.is_a?(Tracked)

        value.external.label
      end

      assert_equal "wrapped", js.eval("labelOf(wrapped)").to_ruby
      assert_raises(Ant::JSError) { js.eval("labelOf({})") }
      assert_same tracked, js.eval("({ inner: [wrapped] })").to_ruby["inner"][0]
    end
  end

  def test_wrong_thread_use_raises
    isolate do |js|
      value = js.eval("({ a: 1 })")

      results = Thread.new do
        [-> { js.eval("1") }, -> { value["a"] }, -> { value.to_ruby }, -> { js.close }, -> { js.collect_garbage }].map do |action|
          action.call
        rescue Ant::Error => error
          error
        end
      end.value

      results.each { |result| assert_instance_of Ant::WrongThreadError, result }
      assert_match(/thread/, results.first.message)
      refute_predicate js, :closed?
      assert_equal 1, value["a"].to_ruby
    end
  end

  def test_use_inside_a_fiber_raises
    isolate do |js|
      value = js.eval("[1, 2, 3]")

      inside = Fiber.new do
        [-> { js.eval("1") }, -> { value.length }, -> { value.map(&:to_ruby) }].map do |action|
          action.call
        rescue Ant::Error => error
          error
        end
      end.resume
      inside.each { |result| assert_instance_of Ant::WrongThreadError, result }
      assert_match(/fiber/, inside.first.message)

      external = Enumerator.new { |yielder| yielder << js.eval("1") }
      assert_raises(Ant::WrongThreadError) { external.next }

      assert_raises(Ant::WrongThreadError) { Fiber.new { Ant::Isolate.new }.resume }
      created = Enumerator.new { |yielder| yielder << Ant::Isolate.new }
      assert_raises(Ant::WrongThreadError) { created.next }
      blocking = Fiber.new(blocking: true) { Ant::Isolate.new }
      assert_match(/thread's own stack/, assert_raises(Ant::Error) { blocking.resume }.message)
      assert_raises(Ant::WrongThreadError) { Fiber.new { js.clear_interrupt }.resume }

      assert_equal [1, 2, 3], value.map(&:to_ruby)
      assert_equal 2, value.each.with_index.to_a[1][0].to_ruby
    end
  end

  SPIN = "for (;;) {}"
  COUNT = "let n = 0; for (let i = 0; i < 1000000; i++) n += 1; n"

  def interrupted(js, source)
    watchdog = Thread.new do
      sleep 0.03
      js.interrupt
    end
    assert_raises(Ant::Interrupted) { js.eval(source) }
  ensure
    watchdog.join
  end

  def test_another_thread_stops_a_running_script
    isolate(interruptible: true) do |js|
      assert_predicate js, :interruptible?
      error = interrupted(js, SPIN)
      assert_kind_of Ant::JSError, error
      assert_match(/Script execution interrupted/, error.message)
      assert_equal 2, js.eval("1 + 1").to_ruby

      interrupted(js, "function step(i) { return i + 1 } let total = 0; for (;;) total = step(total);")
      assert_equal 1_000_000, js.eval(COUNT).to_ruby

      refute_instance_of Ant::Interrupted, thrown { js.eval("throw new Error('plain')") }
    end
  end

  def test_try_catch_cannot_swallow_an_interrupt
    isolate(interruptible: true) do |js|
      interrupted(js, "globalThis.caught = 0; for (;;) { try { for (;;) {} } catch { caught++ } finally { caught++ } }")
      assert_equal 0, js.eval("caught").to_ruby
      assert_equal 1_000_000, js.eval(COUNT).to_ruby
    end
  end

  def test_host_functions_cannot_swallow_an_interrupt
    isolate(interruptible: true) do |js|
      seen = []
      js.global["spin"] = lambda do
        js.eval(SPIN)
      rescue Ant::Interrupted => error
        seen << error
        1
      end
      interrupted(js, "spin(); globalThis.afterSpin = true")
      assert_equal 1, seen.length
      assert_predicate js.eval("globalThis.afterSpin"), :undefined?

      js.global["stop"] = -> { js.interrupt; nil }
      assert_raises(Ant::Interrupted) { js.eval("stop(); for (;;) {}") }
      assert_equal 1_000_000, js.eval(COUNT).to_ruby

      js.global["pause"] = -> { sleep 0.001 }
      busy = js.eval("(function () { for (;;) pause() })")
      watchdog = Thread.new do
        sleep 0.03
        js.interrupt
      end
      assert_raises(Ant::Interrupted) { busy.call }
      watchdog.join
      assert_equal 2, js.eval("1 + 1").to_ruby
    end
  end

  def test_pending_interrupts_and_clear
    isolate(interruptible: true) do |js|
      assert_same js, js.interrupt
      assert_raises(Ant::Interrupted) { js.eval(SPIN) }
      assert_equal 1_000_000, js.eval(COUNT).to_ruby

      js.interrupt
      assert_same js, js.clear_interrupt
      assert_equal 1_000_000, js.eval(COUNT).to_ruby

      stray = Thread.new do
        js.clear_interrupt
      rescue Ant::Error => error
        error
      end
      assert_instance_of Ant::WrongThreadError, stray.value
    end
  end

  def test_interrupt_needs_an_interruptible_isolate
    isolate do |js|
      refute_predicate js, :interruptible?
      js.interrupt
      Thread.new { js.interrupt }.join
      assert_equal 1_000_000, js.eval(COUNT).to_ruby
      js.clear_interrupt
      assert_match(/interruptible: true/, assert_raises(ArgumentError) { js.eval("1", timeout: 1) }.message)
      assert_equal 1, js.eval("1", timeout: nil).to_ruby
    end
  end

  def test_interrupt_after_close_does_nothing
    js = Ant::Isolate.new(interruptible: true)
    js.close
    js.interrupt
    Thread.new { js.interrupt }.join
    assert_raises(Ant::ClosedError) { js.clear_interrupt }

    20.times do
      racing = Ant::Isolate.new(interruptible: true)
      started = Thread::Queue.new
      done = false
      worker = Thread.new do
        until done
          racing.interrupt
          started << true if started.empty?
          Thread.pass
        end
      end
      started.pop
      racing.close
      done = true
      worker.join
      assert_predicate racing, :closed?
    end
  end

  def test_timeouts
    isolate(interruptible: true) do |js|
      assert_raises(Ant::Interrupted) { js.eval(SPIN, timeout: 0.03) }
      assert_equal 1_000_000, js.eval(COUNT, timeout: 60).to_ruby
      assert_equal 1_000_000, js.eval(COUNT).to_ruby

      assert_raises(Ant::Interrupted) { js.eval_module("spin.mjs", SPIN, timeout: 0.03) }
      js.register_module("app:spin", SPIN)
      assert_raises(Ant::Interrupted) { js.import("app:spin", timeout: 0.03) }
      assert_equal 2, js.eval("1 + 1").to_ruby

      [0, -1, Float::NAN, Float::INFINITY].each do |bad|
        assert_raises(ArgumentError) { js.eval("1", timeout: bad) }
      end
    end
  end

  def test_a_timeout_during_a_host_call_lands_when_it_returns
    isolate(interruptible: true) do |js|
      js.global["block"] = -> { sleep 0.3 }
      assert_raises(Ant::Interrupted) { js.eval("block(); globalThis.afterBlock = true", timeout: 0.03) }
      assert_nil js.eval("globalThis.afterBlock").to_ruby
      assert_equal 1_000_000, js.eval(COUNT).to_ruby
    end
  end

  def test_bare_isolates_can_be_interruptible
    isolate(bare: true, interruptible: true) do |js|
      assert_equal "undefined", js.eval("typeof process").to_ruby
      assert_raises(Ant::Interrupted) { js.eval(SPIN, timeout: 0.03) }
      assert_equal 2, js.eval("1 + 1").to_ruby
    end
  end

  GROW = "(() => { const keep = []; for (;;) keep.push(new Array(1024).fill(0)) })()"

  def test_a_heap_limit_stops_a_growing_script
    isolate(heap_limit: 64 << 20) do |js|
      refute_predicate js, :interruptible?
      error = assert_raises(Ant::HeapLimitExceeded) { js.eval(GROW) }
      assert_kind_of Ant::Interrupted, error
      assert_equal "ERR_HEAP_LIMIT_EXCEEDED", error.value["code"].to_ruby
      assert_equal 2, js.eval("1 + 1").to_ruby

      assert_raises(Ant::HeapLimitExceeded) { js.eval("globalThis.caught = 0; try { #{GROW} } catch { caught++ }") }
      assert_equal 0, js.eval("caught").to_ruby
      assert_equal 2, js.eval("1 + 1").to_ruby
    end
  end

  def test_an_interrupt_is_not_a_heap_limit_stop
    isolate(interruptible: true, heap_limit: 64 << 20) do |js|
      refute_kind_of Ant::HeapLimitExceeded, assert_raises(Ant::Interrupted) { js.eval(SPIN, timeout: 0.03) }
    end
  end

  def test_isolates_run_on_their_own_threads
    workers = Array.new(4) do |worker|
      Thread.new do
        Ant::Isolate.open do |js|
          js.global["worker"] = worker
          js.global["bump"] = ->(value) { value.to_f + worker }
          total = js.eval("let t = 0; for (let i = 0; i < 100000; i++) t += i % (worker + 2); t").to_ruby
          kept = Array.new(64) { |index| js.eval("({ index: #{index} })") }
          3.times { js.eval("for (let i = 0; i < 20000; i++) ({ junk: [i, 'x' + i] })") && js.collect_garbage }
          [total, js.eval("bump(1)").to_ruby, kept.sum { |value| value["index"].to_ruby }]
        end
      end
    end

    workers.each_with_index do |thread, worker|
      expected = (0...100_000).sum { |i| i % (worker + 2) }
      assert_equal [expected, 1 + worker, 2016], thread.value
    end
  end

  def test_deep_recursion_raises_instead_of_crashing
    result = Thread.new do
      Ant::Isolate.open do |js|
        js.global["descend"] = ->(callback, depth) { callback.call(callback, depth.to_f + 1) }
        error = begin
          js.eval("descend(descend, 0)")
        rescue Ant::JSError => caught
          caught
        end
        [error.message, js.eval("1 + 1").to_ruby]
      end
    end.value

    assert_match(/RangeError|stack/i, result[0])
    assert_equal 2, result[1]
  end

  def test_isolate_arguments_and_block_form
    result = Ant::Isolate.open(args: ["host", "--flag", "value"]) do |js|
      assert_equal "--flag,value", js.eval("process.argv.slice(-2).join()").to_ruby
      assert_raises(ArgumentError) { Ant::Isolate.new(args: ["bad\0arg"]) }
      js
    end
    assert_predicate result, :closed?

    leaked = nil
    assert_raises(RuntimeError) do
      Ant::Isolate.open do |js|
        leaked = js
        raise "boom"
      end
    end
    assert_predicate leaked, :closed?
    assert_predicate Ant::Isolate.bare.tap(&:close), :closed?
  end
end
