# frozen_string_literal: true

module Ant
  class Value
    include Enumerable

    MAX_SAFE_INTEGER = 2**53

    attr_reader :isolate, :raw

    def self.releaser(queue, handle)
      proc { |_id| queue.push(handle) unless queue.closed? }
    end

    def initialize(isolate, raw, handle = 0)
      @isolate = isolate
      @raw = raw
      @handle = handle
      ObjectSpace.define_finalizer(self, Value.releaser(isolate.released, handle)) unless handle.zero?
    end

    def initialize_copy(source)
      super
      @handle = 0
      return if source.released? || @isolate.closed?

      @handle = Native::Retain.call(@isolate.enter, @raw)
      ObjectSpace.define_finalizer(self, Value.releaser(@isolate.released, @handle)) unless @handle.zero?
    end

    def release
      return self if @raw.nil?

      handle = @handle
      @raw = nil
      @handle = 0
      return self if handle.zero?

      ObjectSpace.undefine_finalizer(self)
      @isolate.released.push(handle) unless @isolate.closed?
      self
    end

    def released?
      @raw.nil?
    end

    def type
      js
      Native::TYPES.fetch(Native::TypeOf.call(@raw), :undefined)
    end

    def undefined?
      type == :undefined
    end

    def null?
      type == :null
    end

    def nullish?
      kind = type
      kind == :undefined || kind == :null
    end

    def boolean?
      type == :boolean
    end

    def number?
      type == :number
    end

    def bigint?
      type == :bigint
    end

    def string?
      type == :string
    end

    def symbol?
      type == :symbol
    end

    def object?
      type == :object
    end

    def function?
      type == :function
    end

    def array?
      js
      Native::IsArray.call(@raw)
    end

    def promise?
      js
      Native::IsPromise.call(@raw)
    end

    def error?
      js
      Native::IsError.call(@raw)
    end

    def proxy?
      js
      Native::IsProxy.call(@raw)
    end

    def external?
      js
      !Native::ExternalData.call(@raw, Native::EXTERNAL_TAG.to_i).zero?
    end

    def external
      js
      @isolate.external_object(Native::ExternalData.call(@raw, Native::EXTERNAL_TAG.to_i))
    end

    def truthy?
      Native::ToBoolean.call(js, @raw)
    end

    def falsy?
      !truthy?
    end

    def to_f
      handle = js
      scratch = @isolate.scratch
      ok = Native::ToNumber.call(handle, @raw, scratch + Native::VALUE_SIZE, scratch)
      number = scratch[Native::VALUE_SIZE, 8].unpack1("d")
      @isolate.finish(ok)
      number
    end

    def to_i
      to_f.to_i
    end

    def to_s
      handle = js
      ok = Native::ToString.call(handle, @raw, @isolate.scratch)
      @isolate.finish(ok).as_string
    end

    def inspect
      handle = js
      ok = Native::Inspect.call(handle, @raw, @isolate.scratch)
      @isolate.finish(ok).as_string
    rescue Error => error
      "#<Ant::Value (#{error.message})>"
    end

    def to_ruby(symbolize_names: false)
      js
      ruby_value([], symbolize_names)
    end

    def ==(other)
      return true if equal?(other)
      return false unless other.is_a?(Value) && other.isolate.equal?(@isolate)
      return false if @raw.nil? || other.released? || @isolate.closed?

      Native::StrictEquals.call(js, @raw, other.raw)
    end

    def strict_equal?(other)
      handle = js
      Native::StrictEquals.call(handle, @raw, @isolate.value(other).raw)
    end

    def [](key)
      handle = js
      scratch = @isolate.scratch

      ok = case key
      when Integer
        index = array_index(key)
        return @isolate.undefined if index.nil?

        Native::GetIndex.call(handle, @raw, index, scratch)
      when String, Symbol
        name = Native.utf8(key)
        Native::Get.call(handle, @raw, name, name.bytesize, scratch)
      else
        Native::GetValue.call(handle, @raw, @isolate.value(key).raw, scratch)
      end

      @isolate.finish(ok)
    end

    def []=(key, value)
      handle = js
      scratch = @isolate.scratch
      converted = @isolate.value(value)

      ok = case key
      when Integer
        index = array_index(key)
        raise IndexError, "index #{key} is out of range" if index.nil?

        Native::SetIndex.call(handle, @raw, index, converted.raw, scratch)
      when String, Symbol
        name = Native.utf8(key)
        Native::Set.call(handle, @raw, name, name.bytesize, converted.raw, scratch)
      else
        Native::SetValue.call(handle, @raw, @isolate.value(key).raw, converted.raw, scratch)
      end

      @isolate.finish(ok)
    end

    def key?(key)
      handle = js
      scratch = @isolate.scratch

      ok = case key
      when String, Symbol
        name = Native.utf8(key)
        Native::Has.call(handle, @raw, name, name.bytesize, scratch)
      else
        Native::HasValue.call(handle, @raw, @isolate.value(key).raw, scratch)
      end

      @isolate.finish(ok).truthy?
    end

    alias has_key? key?

    def delete(key)
      handle = js
      scratch = @isolate.scratch

      ok = case key
      when String, Symbol
        name = Native.utf8(key)
        Native::Delete.call(handle, @raw, name, name.bytesize, scratch)
      else
        Native::DeleteValue.call(handle, @raw, @isolate.value(key).raw, scratch)
      end

      @isolate.finish(ok).truthy?
    end

    def keys
      handle = js
      ok = Native::Keys.call(handle, @raw, @isolate.scratch)
      names = @isolate.finish(ok)
      Array.new(names.length) { |index| names[index].to_s }
    end

    def length
      handle = js
      return Native::ArrayLength.call(handle, @raw) if Native::IsArray.call(@raw)
      return 0 if nullish?

      count = self["length"]
      count.number? ? count.to_i : 0
    end

    alias size length

    def empty?
      length.zero?
    end

    def push(*values)
      handle = js
      raise ::TypeError, "value is not an array" unless Native::IsArray.call(@raw)

      values.each do |value|
        converted = @isolate.value(value)
        Native::ArrayPush.call(handle, @raw, converted.raw)
      end
      self
    end

    def <<(value)
      push(value)
    end

    def each
      return to_a.each unless block_given?
      raise ::TypeError, "value is not an array" unless array?

      index = 0
      while index < Native::ArrayLength.call(js, @raw)
        yield self[index]
        index += 1
      end
      self
    end

    def each_pair
      return keys.map { |key| [key, self[key]] }.each unless block_given?

      keys.each { |key| yield key, self[key] }
      self
    end

    def call(*args)
      call_with(nil, *args)
    end

    def call_with(this, *args)
      handle = js
      receiver = this.nil? ? @isolate.undefined : @isolate.value(this)
      values = args.map { |arg| @isolate.value(arg) }
      packed = values.empty? ? nil : values.map(&:raw).pack("Q*")
      ok = Native::Call.call(handle, @raw, receiver.raw, packed, values.length, @isolate.scratch)
      @isolate.finish(ok)
    end

    def call_method(name, *args)
      self[name].call_with(self, *args)
    end

    def construct(*args)
      handle = js
      values = args.map { |arg| @isolate.value(arg) }
      packed = values.empty? ? nil : values.map(&:raw).pack("Q*")
      ok = Native::Construct.call(handle, @raw, packed, values.length, @isolate.scratch)
      @isolate.finish(ok)
    end

    alias new_instance construct

    def resolve(value = @isolate.undefined)
      handle = js
      converted = @isolate.value(value)
      Native::ResolvePromise.call(handle, @raw, converted.raw)
      @isolate.check_pending
      self
    end

    def reject(value = @isolate.undefined)
      handle = js
      converted = @isolate.value(value)
      Native::RejectPromise.call(handle, @raw, converted.raw)
      @isolate.check_pending
      self
    end

    def promise_state
      promise_settlement.first
    end

    def promise_result
      promise_settlement.last
    end

    def await
      @isolate.wait(self)
    end

    def as_string
      handle = js
      scratch = @isolate.scratch
      address = Native::StringData.call(handle, @raw, scratch)
      return nil if address.zero?

      length = scratch[0, Fiddle::SIZEOF_SIZE_T].unpack1("J")
      return +"" if length.zero?

      Native.read(address, length).force_encoding(Encoding::UTF_8)
    end

    protected

    def ruby_value(ancestors, symbolize_names)
      case type
      when :undefined, :null then nil
      when :boolean then Native::ToBoolean.call(@isolate.raw, @raw)
      when :number then ruby_number
      when :string then as_string
      when :bigint then Integer(to_s)
      when :symbol, :function then self
      else ruby_object(ancestors, symbolize_names)
      end
    end

    private

    def js
      raise ClosedError, "value was released" if @raw.nil?

      @isolate.enter
    end

    def array_index(key)
      return key unless key.negative?

      index = key + Native::ArrayLength.call(@isolate.raw, @raw)
      index.negative? ? nil : index
    end

    def promise_settlement
      handle = js
      state = Native::PROMISE_STATES[Native::PromiseState.call(handle, @raw, @isolate.scratch)]
      return [state, nil] unless state == :fulfilled || state == :rejected

      [state, @isolate.take]
    end

    def ruby_number
      number = Native::AsNumber.call(@raw)
      return number unless number.finite? && number == number.floor && number.abs <= MAX_SAFE_INTEGER

      number.to_i
    end

    def ruby_object(ancestors, symbolize_names)
      tagged = Native::ExternalData.call(@raw, Native::EXTERNAL_TAG.to_i)
      return @isolate.external_object(tagged) unless tagged.zero?
      return self if Native::IsPromise.call(@raw)

      raise Error, "cannot convert a cyclic structure" if ancestors.any? { |ancestor| Native::StrictEquals.call(@isolate.raw, ancestor.raw, @raw) }

      ancestors.push(self)
      begin
        if Native::IsArray.call(@raw)
          Array.new(Native::ArrayLength.call(@isolate.raw, @raw)) { |index| self[index].ruby_value(ancestors, symbolize_names) }
        else
          keys.to_h do |key|
            [symbolize_names ? key.to_sym : key, self[key].ruby_value(ancestors, symbolize_names)]
          end
        end
      ensure
        ancestors.pop
      end
    end
  end
end
