# frozen_string_literal: true

module Ant
  class Error < StandardError; end

  class ClosedError < Error; end

  class WrongThreadError < Error; end

  class JSError < Error
    attr_reader :value

    def initialize(message = nil, value: nil)
      if message.is_a?(Value)
        value = message
        message = nil
      end

      @value = value
      super(message || (value ? value.isolate.describe(value) : "JavaScript error"))
    end
  end

  class Interrupted < JSError; end

  class HeapLimitExceeded < Interrupted; end
end
