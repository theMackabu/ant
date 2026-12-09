# frozen_string_literal: true

require "fiddle"

module Ant
  module Stack
    ADDRESS = Fiddle::TYPE_UINTPTR_T
    INT = Fiddle::TYPE_INT
    ATTRIBUTE_BYTES = 256

    def self.bind(name, arguments, result)
      Fiddle::Function.new(Fiddle::Handle::DEFAULT[name], arguments, result, name: name, need_gvl: true)
    rescue Fiddle::DLError
      nil
    end

    SELF = bind("pthread_self", [], ADDRESS)
    WALK = bind("nftw", [Fiddle::TYPE_VOIDP, ADDRESS, INT, INT], INT)
    DARWIN_TOP = bind("pthread_get_stackaddr_np", [ADDRESS], ADDRESS)
    DARWIN_SIZE = bind("pthread_get_stacksize_np", [ADDRESS], Fiddle::TYPE_SIZE_T)
    ATTRIBUTES = bind("pthread_getattr_np", [ADDRESS, Fiddle::TYPE_VOIDP], INT)
    ATTRIBUTE_STACK = bind("pthread_attr_getstack", [Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP, Fiddle::TYPE_VOIDP], INT)
    ATTRIBUTE_DESTROY = bind("pthread_attr_destroy", [Fiddle::TYPE_VOIDP], INT)

    def self.address
      return nil if WALK.nil?

      seen = nil
      visit = Fiddle::Closure::BlockCaller.new(INT, [ADDRESS, ADDRESS, INT, ADDRESS]) do |_path, _status, _kind, frame|
        seen = frame
        1
      end
      WALK.call("/", visit.to_i, 1, 0)
      seen
    end

    def self.bounds
      return nil if SELF.nil?

      thread = SELF.call
      if DARWIN_TOP && DARWIN_SIZE
        top = DARWIN_TOP.call(thread)
        return [top - DARWIN_SIZE.call(thread), top]
      end
      return nil unless ATTRIBUTES && ATTRIBUTE_STACK && ATTRIBUTE_DESTROY

      attributes = Fiddle::Pointer.malloc(ATTRIBUTE_BYTES, Fiddle::RUBY_FREE)
      return nil unless ATTRIBUTES.call(thread, attributes).zero?

      begin
        cells = Fiddle::Pointer.malloc(2 * Fiddle::SIZEOF_VOIDP, Fiddle::RUBY_FREE)
        return nil unless ATTRIBUTE_STACK.call(attributes, cells, cells + Fiddle::SIZEOF_VOIDP).zero?

        low, size = cells[0, 2 * Fiddle::SIZEOF_VOIDP].unpack("JJ")
        [low, low + size]
      ensure
        ATTRIBUTE_DESTROY.call(attributes)
      end
    end

    def self.native?
      range = bounds
      probe = address
      return nil if range.nil? || probe.nil? || probe.zero?

      probe >= range[0] && probe < range[1]
    end

    def self.reliable?
      @reliable = Thread.new { native? }.value == true unless defined?(@reliable)
      @reliable
    end

    def self.foreign?
      reliable? && native? == false
    end
  end
end
