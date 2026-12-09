# frozen_string_literal: true

module Ant
  class Call
    attr_reader :isolate, :this, :new_target, :args

    def initialize(isolate, this, new_target, args)
      @isolate = isolate
      @this = this
      @new_target = new_target
      @args = args
    end

    def construct?
      !@new_target.undefined?
    end

    def [](index)
      @args.fetch(index) { @isolate.undefined }
    end

    def length
      @args.length
    end

    alias size length
  end

  class HostFunction
    attr_reader :callable

    def initialize(callable)
      @callable = callable
      @minimum = nil
      @maximum = nil
      return unless callable.is_a?(Method) || (callable.is_a?(Proc) && callable.lambda?)

      kinds = callable.parameters.map(&:first)
      @minimum = kinds.count(:req)
      @maximum = kinds.include?(:rest) ? nil : @minimum + kinds.count(:opt)
    end

    def arity
      return 0 unless @callable.respond_to?(:arity)

      count = @callable.arity
      count.negative? ? ~count : count
    end

    def invoke(isolate, args)
      if @minimum && args.length < @minimum
        args += Array.new(@minimum - args.length, isolate.undefined)
      elsif @maximum && args.length > @maximum
        args = args.first(@maximum)
      end

      @callable.call(*args)
    end
  end

  class External
    attr_reader :object

    def initialize(object)
      @object = object
    end
  end
end
