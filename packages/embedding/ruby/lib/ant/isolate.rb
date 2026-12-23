# frozen_string_literal: true

module Ant
  class Isolate
    attr_reader :raw, :scratch, :released, :undefined, :null

    def self.bare(**options)
      new(bare: true, **options)
    end

    def self.web(**options)
      new(web: true, **options)
    end

    def self.open(**options)
      isolate = new(**options)
      begin
        yield isolate
      ensure
        isolate.close
      end
    end

    def initialize(bare: false, web: false, interruptible: false, heap_limit: nil, args: [])
      @thread = Thread.current
      @fiber = Fiber.current
      @released = Thread::Queue.new
      @scratch = Fiddle::Pointer.malloc(2 * Native::VALUE_SIZE, Fiddle::RUBY_FREE)
      @bindings = {}
      @next_binding = 0
      @calls = []
      @depth = 0
      @pending = nil
      @loader = nil
      @uncaught = nil
      @global = nil
      @closing = false
      @interruptible = interruptible ? true : false
      @guard = Thread::Mutex.new

      @function_closure = Native.closure(Native::FUNCTION_SIGNATURE) { |_js, call, result| invoke_function(call, result) }
      @resolve_closure = Native.closure(Native::RESOLVE_SIGNATURE) { |_js, specifier, referrer, _data, result| invoke_resolve(specifier, referrer, result) }
      @load_closure = Native.closure(Native::LOAD_SIGNATURE) { |_js, key, _data, result| invoke_load(key, result) }
      @finalize_closure = Native.closure(Native::FINALIZE_SIGNATURE) { |id| invoke_finalize(id) }
      @uncaught_closure = Native.closure(Native::UNCAUGHT_SIGNATURE) { |_js, promise, reason, _data| invoke_uncaught(promise, reason) }

      @raw = create(bare, web, heap_limit, args)
      @undefined = Value.new(self, Native::UNDEFINED)
      @null = Value.new(self, Native::NULL)
      @true = Value.new(self, Native::FromBoolean.call(true))
      @false = Value.new(self, Native::FromBoolean.call(false))
    end

    def closed?
      @raw.nil?
    end

    def interruptible?
      @interruptible
    end

    def interrupt
      @guard.synchronize { Native::Interrupt.call(@raw) unless @raw.nil? || @closing }
      self
    end

    def clear_interrupt
      Native::ClearInterrupt.call(enter)
      self
    end

    def close
      return if @raw.nil?

      check_owner
      raise Error, "an isolate cannot be closed from inside one of its host functions" if @depth.positive? || @closing

      drain
      @guard.synchronize { @closing = true }
      Native::Destroy.call(@raw)
      @raw = nil
      @released.close
      @loader = nil
      @uncaught = nil
      @global = nil
      @arguments = nil
      check_pending
      nil
    end

    def enter
      raise ClosedError, "isolate is closed" if @raw.nil? || @closing

      check_owner
      drain unless @released.empty?
      @raw
    end

    def global
      @global ||= wrap(Native::Global.call(enter))
    end

    def boolean(value)
      value ? @true : @false
    end

    def number(value)
      enter
      Value.new(self, Native::FromNumber.call(Float(value)))
    end

    def string(text)
      text = Native.utf8(text)
      wrap(Native::CreateString.call(enter, text, text.bytesize))
    end

    def object(properties = nil)
      created = wrap(Native::CreateObject.call(enter))
      properties&.each { |key, value| created[property_key(key)] = value }
      created
    end

    def array(items = nil)
      created = wrap(Native::CreateArray.call(enter))
      items&.each { |item| created.push(item) }
      created
    end

    def promise
      wrap(Native::CreatePromise.call(enter))
    end

    def error(message, kind = :error)
      code = Native::ERROR_KINDS.fetch(kind) { raise ArgumentError, "unknown error kind #{kind.inspect}" }
      text = Native.utf8(message)
      wrap(Native::CreateError.call(enter, code, text, text.bytesize))
    end

    def function(name = nil, arity = nil, callable = nil, &block)
      callable ||= block
      raise ArgumentError, "a block or callable is required" unless callable.respond_to?(:call)

      handle = enter
      binding = HostFunction.new(callable)
      label = Native.utf8(name || "")
      id = bind(binding)
      created = wrap(Native::CreateFunction.call(
        handle, label, label.bytesize, Integer(arity || binding.arity),
        @function_closure.to_i, id, @finalize_closure.to_i
      ))
      raise Error, "failed to create a host function" unless created.function?

      created
    end

    def external(object)
      handle = enter
      id = bind(External.new(object))
      created = wrap(Native::CreateExternal.call(handle, Native::EXTERNAL_TAG.to_i, id, @finalize_closure.to_i))
      raise Error, "failed to create an external" unless created.object?

      created
    end

    def value(object)
      enter
      convert(object, nil)
    end

    def eval(source, timeout: nil)
      handle = enter
      text = Native.utf8(source)
      finish(limit(timeout) { Native::Eval.call(handle, text, text.bytesize, @scratch) })
    end

    def eval_module(name, source, timeout: nil)
      handle = enter
      label = Native.utf8(name)
      text = Native.utf8(source)
      finish(limit(timeout) { Native::EvalModule.call(handle, label, label.bytesize, text, text.bytesize, @scratch) })
    end

    def import(specifier, timeout: nil)
      handle = enter
      text = Native.utf8(specifier)
      finish(limit(timeout) { Native::Import.call(handle, text, text.bytesize, @scratch) })
    end

    def register_module(specifier, source)
      handle = enter
      label = Native.utf8(specifier)
      text = Native.utf8(source)
      registered = Native::RegisterModule.call(handle, label, label.bytesize, text, text.bytesize)
      raise Error, "module specifier '#{label}' is invalid or already taken" unless registered

      self
    end

    def module_loader
      @loader
    end

    def module_loader=(loader)
      handle = enter
      unless loader.nil? || (loader.respond_to?(:resolve) && loader.respond_to?(:load))
        raise ArgumentError, "a module loader responds to resolve(specifier, referrer) and load(key)"
      end

      @loader = loader
      if loader.nil?
        Native::SetModuleLoader.call(handle, 0, 0, 0)
      else
        Native::SetModuleLoader.call(handle, @resolve_closure.to_i, @load_closure.to_i, 0)
      end
    end

    def uncaught_handler
      @uncaught
    end

    def uncaught_handler=(handler)
      handle = enter
      raise ArgumentError, "an uncaught handler responds to call(promise, reason)" unless handler.nil? || handler.respond_to?(:call)

      @uncaught = handler
      if handler.nil?
        Native::SetUncaughtHandler.call(handle, 0, 0)
      else
        Native::SetUncaughtHandler.call(handle, @uncaught_closure.to_i, 0)
      end
    end

    def wait(value)
      handle = enter
      awaited = convert(value, nil)
      finish(Native::Await.call(handle, awaited.raw, @scratch))
    end

    def run_microtasks
      Native::RunMicrotasks.call(enter)
      check_pending
      self
    end

    def run_loop
      Native::RunLoop.call(enter)
      check_pending
      self
    end

    def poll
      alive = Native::Poll.call(enter)
      check_pending
      alive
    end

    def collect_garbage
      Native::CollectGarbage.call(enter)
      check_pending
      self
    end

    def current_call
      @calls.last
    end

    def binding_count
      @bindings.length
    end

    def pending_releases
      @released.size
    end

    def finish(ok)
      result = take
      check_pending
      return result if ok

      raise failed(result)
    end

    def failed(value)
      return JSError.new(value: value) unless Native::IsInterrupt.call(value.raw)

      heap = Native::Get.call(@raw, value.raw, "code", 4, @scratch) && take.as_string == "ERR_HEAP_LIMIT_EXCEEDED"
      (heap ? HeapLimitExceeded : Interrupted).new(value: value)
    end

    def describe(value)
      return "uncaught exception" if @raw.nil? || value.released? || !owner?

      ok = Native::ToString.call(@raw, value.raw, @scratch)
      text = take
      (ok && text.as_string) || "uncaught exception"
    end

    def take
      wrap(@scratch[0, Native::VALUE_SIZE].unpack1(Native::VALUE_PACK))
    end

    def check_pending
      return if @pending.nil? || @depth.positive?

      pending = @pending
      @pending = nil
      raise pending
    end

    def external_object(id)
      binding = @bindings[id]
      binding.is_a?(External) ? binding.object : nil
    end

    def inspect
      "#<Ant::Isolate #{closed? ? 'closed' : 'open'}>"
    end

    private

    def create(bare, web, heap_limit, args)
      strings = args.map { |arg| Native.utf8(arg) }
      raise ArgumentError, "isolate arguments must not contain NUL bytes" if strings.any? { |arg| arg.include?("\0") }

      cells = strings.map do |arg|
        cell = Fiddle::Pointer.malloc(arg.bytesize + 1, Fiddle::RUBY_FREE)
        cell[0, arg.bytesize + 1] = "#{arg}\0".b
        cell
      end

      argv = Fiddle::Pointer.malloc((cells.length + 1) * Fiddle::SIZEOF_VOIDP, Fiddle::RUBY_FREE)
      argv[0, (cells.length + 1) * Fiddle::SIZEOF_VOIDP] = (cells.map(&:to_i) + [0]).pack("J*")
      @arguments = [cells, argv]

      flags = (bare ? Native::BARE : 0) | (web ? Native::WEB : 0) | (@interruptible ? Native::INTERRUPTIBLE : 0)
      options = [flags, cells.length, argv.to_i, 0, 0, heap_limit || 0].pack(Native::OPTIONS_PACK)
      created = Native::Create.call(options)
      return created unless created.null?

      unless Fiber.current.blocking?
        raise WrongThreadError, "an isolate cannot be created inside a Fiber; create it on the thread itself"
      end
      raise Error, "failed to create an isolate; it must be created on a thread's own stack, not inside a Fiber"
    end

    def limit(timeout)
      return yield if timeout.nil?
      raise ArgumentError, "a timeout needs an isolate created with interruptible: true" unless @interruptible

      seconds = Float(timeout)
      raise ArgumentError, "timeout must be a positive number of seconds" unless seconds.positive? && seconds.finite?

      fired = false
      watchdog = Thread.new do
        sleep(seconds)
        fired = true
        interrupt
      end

      begin
        yield
      ensure
        watchdog.kill
        watchdog.join
        Native::ClearInterrupt.call(@raw) if fired
      end
    end

    def owner?
      Thread.current.equal?(@thread) && Fiber.current.equal?(@fiber)
    end

    def check_owner
      return if owner?

      place = Thread.current.equal?(@thread) ? "fiber" : "thread"
      raise WrongThreadError, "an isolate can only be used from the #{place} that created it"
    end

    def drain
      until @released.empty?
        handle = begin
          @released.pop(true)
        rescue ThreadError
          break
        end
        Native::Release.call(@raw, handle)
      end
    end

    def wrap(raw)
      Value.new(self, raw, Native::Retain.call(@raw, raw))
    end

    def bind(binding)
      id = (@next_binding += 1)
      @bindings[id] = binding
      id
    end

    def property_key(key)
      return key if key.is_a?(String) || key.is_a?(Symbol)

      raise ::TypeError, "object keys must be strings or symbols, got #{key.class}"
    end

    def convert(object, seen)
      case object
      when Value then own(object)
      when nil then @null
      when true then @true
      when false then @false
      when Integer, Float then Value.new(self, Native::FromNumber.call(object.to_f))
      when String, Symbol
        text = Native.utf8(object)
        wrap(Native::CreateString.call(@raw, text, text.bytesize))
      when Array then convert_array(object, seen)
      when Hash then convert_hash(object, seen)
      when Proc, Method then function(nil, nil, object)
      else raise ::TypeError, "cannot convert #{object.class} to a JavaScript value"
      end
    end

    def own(value)
      raise Error, "value belongs to another isolate" unless value.isolate.equal?(self)
      raise ClosedError, "value was released" if value.released?

      value
    end

    def nested(object, seen)
      seen ||= {}.compare_by_identity
      raise ArgumentError, "cannot convert a cyclic structure" if seen.key?(object)

      seen[object] = true
      begin
        yield seen
      ensure
        seen.delete(object)
      end
    end

    def convert_array(items, seen)
      nested(items, seen) do |inner|
        created = wrap(Native::CreateArray.call(@raw))
        items.each do |item|
          converted = convert(item, inner)
          Native::ArrayPush.call(@raw, created.raw, converted.raw)
        end
        created
      end
    end

    def convert_hash(properties, seen)
      nested(properties, seen) do |inner|
        created = wrap(Native::CreateObject.call(@raw))
        properties.each do |key, item|
          name = Native.utf8(property_key(key))
          converted = convert(item, inner)
          ok = Native::Set.call(@raw, created.raw, name, name.bytesize, converted.raw, @scratch)
          raise failed(take) unless ok
        end
        created
      end
    end

    def thrown(error)
      case error
      when JSError
        carried = error.value
        return carried.raw if carried && carried.isolate.equal?(self) && !carried.released?

        failure(:error, error.message)
      when ::TypeError, ArgumentError then failure(:type, error.message)
      when RangeError then failure(:range, error.message)
      else failure(:error, error.message)
      end
    end

    def failure(kind, message)
      text = Native.utf8(message)
      Native::CreateError.call(@raw, Native::ERROR_KINDS.fetch(kind), text, text.bytesize)
    end

    def guard(result)
      @depth += 1
      raw = nil
      ok = false
      begin
        raw = yield.raw
        ok = true
      rescue StandardError => error
        raw = thrown(error)
      rescue Exception => error
        @pending ||= error
        raw = failure(:error, "host function interrupted by #{error.class}")
      ensure
        @depth -= 1
        raw ||= begin
          failure(:error, "host function left through a non-local exit")
        rescue Exception
          Native::UNDEFINED
        end
        Native.write_value(result, raw)
        return ok
      end
    end

    def invoke_function(call, result)
      this, new_target, arguments, count, id = Native.read(call, Native::CALL_SIZE).unpack(Native::CALL_PACK)
      raws = count.zero? ? [] : Native.read(arguments, count * Native::VALUE_SIZE).unpack("Q*")

      guard(result) do
        binding = @bindings.fetch(id)
        args = raws.map { |raw| wrap(raw) }
        @calls.push(Call.new(self, wrap(this), wrap(new_target), args))
        begin
          convert(binding.invoke(self, args), nil)
        ensure
          @calls.pop
        end
      end
    end

    def invoke_resolve(specifier, referrer, result)
      guard(result) do
        raise Error, "no module loader is installed" if @loader.nil?

        resolved = @loader.resolve(Native.read_cstring(specifier), Native.read_cstring(referrer))
        resolved.nil? ? @undefined : convert(resolved, nil)
      end
    end

    def invoke_load(key, result)
      guard(result) do
        raise Error, "no module loader is installed" if @loader.nil?

        name = Native.read_cstring(key)
        loaded = @loader.load(name)
        raise Error, "Cannot load '#{name}'" if loaded.nil?

        convert(loaded, nil)
      end
    end

    def invoke_uncaught(promise, reason)
      @depth += 1
      begin
        @uncaught&.call(promise == Native::UNDEFINED ? nil : wrap(promise), wrap(reason))
      rescue Exception => error
        @pending ||= error
      ensure
        @depth -= 1
        return nil
      end
    end

    def invoke_finalize(id)
      @bindings.delete(id)
      nil
    rescue Exception => error
      @pending ||= error
      nil
    end
  end
end
