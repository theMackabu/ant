# frozen_string_literal: true

require "fiddle"
require "fiddle/import"
require "json"

module Ant
  module Native
    extend Fiddle::Importer

    VALUE = Fiddle::TYPE_UINT64_T
    POINTER = Fiddle::TYPE_VOIDP
    ADDRESS = Fiddle::TYPE_UINTPTR_T
    BOOL = Fiddle::TYPE_BOOL
    SIZE = Fiddle::TYPE_SIZE_T
    UINT32 = Fiddle::TYPE_UINT32_T
    INT = Fiddle::TYPE_INT
    DOUBLE = Fiddle::TYPE_DOUBLE
    VOID = Fiddle::TYPE_VOID

    BARE = 1
    INTERRUPTIBLE = 2
    WEB = 4
    EXCEPTION_RECORDS = 8

    StackFrame = struct [
      "void *function_name", "size_t function_name_len", "void *file_name", "size_t file_name_len",
      "uint32_t line", "uint32_t column", "char is_constructor"
    ]
    Diagnostics = struct [
      "void *message", "size_t message_len", "void *frames", "size_t frame_count", "char truncated"
    ]

    TYPES = %i[undefined null boolean number bigint string symbol object function].freeze
    ERROR_KINDS = { error: 0, type: 1, syntax: 2, reference: 3, range: 4 }.freeze
    PROMISE_STATES = [nil, :pending, :fulfilled, :rejected].freeze

    VALUE_PACK = "Q"
    VALUE_SIZE = 8
    CALL_PACK = "QQJJJ"
    CALL_SIZE = 16 + 3 * Fiddle::SIZEOF_VOIDP
    OPTIONS_PACK = "LlJJJJ"

    FUNCTION_SIGNATURE = [[ADDRESS, ADDRESS, ADDRESS], BOOL].freeze
    RESOLVE_SIGNATURE = [[ADDRESS, ADDRESS, ADDRESS, ADDRESS, ADDRESS], BOOL].freeze
    LOAD_SIGNATURE = [[ADDRESS, ADDRESS, ADDRESS, ADDRESS], BOOL].freeze
    FINALIZE_SIGNATURE = [[ADDRESS], VOID].freeze
    UNCAUGHT_SIGNATURE = [[ADDRESS, VALUE, VALUE, ADDRESS], VOID].freeze

    SIGNATURES = {
      Version: [[], POINTER],
      Create: [[POINTER], POINTER],
      Destroy: [[POINTER], VOID],
      CollectGarbage: [[POINTER], VOID],
      Interrupt: [[POINTER], VOID],
      ClearInterrupt: [[POINTER], VOID],
      IsInterrupt: [[VALUE], BOOL],
      IsHeapLimit: [[POINTER, VALUE], BOOL],
      Undefined: [[], VALUE],
      Null: [[], VALUE],
      FromBoolean: [[BOOL], VALUE],
      FromNumber: [[DOUBLE], VALUE],
      Global: [[POINTER], VALUE],
      CreateString: [[POINTER, POINTER, SIZE], VALUE],
      CreateObject: [[POINTER], VALUE],
      CreateArray: [[POINTER], VALUE],
      CreatePromise: [[POINTER], VALUE],
      CreateError: [[POINTER, INT, POINTER, SIZE], VALUE],
      CreateExternal: [[POINTER, ADDRESS, ADDRESS, ADDRESS], VALUE],
      CreateFunction: [[POINTER, POINTER, SIZE, UINT32, ADDRESS, ADDRESS, ADDRESS], VALUE],
      TypeOf: [[VALUE], INT],
      IsArray: [[VALUE], BOOL],
      IsPromise: [[VALUE], BOOL],
      IsError: [[VALUE], BOOL],
      IsProxy: [[VALUE], BOOL],
      StrictEquals: [[POINTER, VALUE, VALUE], BOOL],
      ExceptionValue: [[POINTER, VALUE], VALUE],
      CaptureDiagnostics: [[POINTER, VALUE], POINTER],
      FreeDiagnostics: [[POINTER], VOID],
      ToBoolean: [[POINTER, VALUE], BOOL],
      AsNumber: [[VALUE], DOUBLE],
      ExternalData: [[VALUE, ADDRESS], ADDRESS],
      StringData: [[POINTER, VALUE, POINTER], ADDRESS],
      ToNumber: [[POINTER, VALUE, POINTER, POINTER], BOOL],
      ToString: [[POINTER, VALUE, POINTER], BOOL],
      Inspect: [[POINTER, VALUE, POINTER], BOOL],
      Get: [[POINTER, VALUE, POINTER, SIZE, POINTER], BOOL],
      Set: [[POINTER, VALUE, POINTER, SIZE, VALUE, POINTER], BOOL],
      Has: [[POINTER, VALUE, POINTER, SIZE, POINTER], BOOL],
      Delete: [[POINTER, VALUE, POINTER, SIZE, POINTER], BOOL],
      GetValue: [[POINTER, VALUE, VALUE, POINTER], BOOL],
      SetValue: [[POINTER, VALUE, VALUE, VALUE, POINTER], BOOL],
      HasValue: [[POINTER, VALUE, VALUE, POINTER], BOOL],
      DeleteValue: [[POINTER, VALUE, VALUE, POINTER], BOOL],
      GetIndex: [[POINTER, VALUE, UINT32, POINTER], BOOL],
      SetIndex: [[POINTER, VALUE, UINT32, VALUE, POINTER], BOOL],
      Keys: [[POINTER, VALUE, POINTER], BOOL],
      ArrayLength: [[POINTER, VALUE], SIZE],
      ArrayPush: [[POINTER, VALUE, VALUE], VOID],
      Eval: [[POINTER, POINTER, SIZE, POINTER], BOOL],
      EvalModule: [[POINTER, POINTER, SIZE, POINTER, SIZE, POINTER], BOOL],
      Import: [[POINTER, POINTER, SIZE, POINTER], BOOL],
      Construct: [[POINTER, VALUE, POINTER, SIZE, POINTER], BOOL],
      Call: [[POINTER, VALUE, VALUE, POINTER, SIZE, POINTER], BOOL],
      RegisterModule: [[POINTER, POINTER, SIZE, POINTER, SIZE], BOOL],
      SetModuleLoader: [[POINTER, ADDRESS, ADDRESS, ADDRESS], VOID],
      SetUncaughtHandler: [[POINTER, ADDRESS, ADDRESS], VOID],
      ResolvePromise: [[POINTER, VALUE, VALUE], VOID],
      RejectPromise: [[POINTER, VALUE, VALUE], VOID],
      PromiseState: [[POINTER, VALUE, POINTER], INT],
      PromiseException: [[POINTER, VALUE], VALUE],
      Await: [[POINTER, VALUE, POINTER], BOOL],
      RunMicrotasks: [[POINTER], VOID],
      RunLoop: [[POINTER], VOID],
      Poll: [[POINTER], BOOL],
      Retain: [[POINTER, VALUE], UINT32],
      Release: [[POINTER, UINT32], VOID]
    }.freeze

    UNLOCKED = %i[Eval EvalModule Import Await RunLoop].freeze

    def self.library_path
      directory = ENV["ANT_EMBED_DIR"]
      raise LoadError, "ANT_EMBED_DIR is not set; point it at the libant package directory" if directory.nil? || directory.empty?

      manifest_path = File.join(directory, "lib", "libant.json")
      raise LoadError, "#{manifest_path} does not exist" unless File.file?(manifest_path)

      shared = JSON.parse(File.read(manifest_path))["shared"]
      raise LoadError, "#{manifest_path} names no shared library" if shared.nil? || shared.empty?

      File.expand_path(shared, directory)
    end

    LIBRARY_PATH = library_path
    LIBRARY = Fiddle::Handle.new(LIBRARY_PATH, Fiddle::Handle::RTLD_NOW)

    SIGNATURES.each do |name, (arguments, result)|
      function = Fiddle::Function.new(
        LIBRARY["Ant_Embed_#{name}"], arguments, result,
        name: "Ant_Embed_#{name}", need_gvl: !UNLOCKED.include?(name)
      )
      const_set(name, function)
    end

    EXTERNAL_TAG = Fiddle::Pointer.malloc(1, Fiddle::RUBY_FREE)
    UNDEFINED = Undefined.call
    NULL = Null.call

    def self.closure(signature, &block)
      arguments, result = signature
      Fiddle::Closure::BlockCaller.new(result, arguments, &block)
    end

    def self.read(address, size)
      Fiddle::Pointer.new(address, size)[0, size]
    end

    def self.read_value(address)
      read(address, VALUE_SIZE).unpack1(VALUE_PACK)
    end

    def self.write_value(address, raw)
      Fiddle::Pointer.new(address, VALUE_SIZE)[0, VALUE_SIZE] = [raw].pack(VALUE_PACK)
    end

    def self.read_cstring(address)
      return +"" if address.zero?

      Fiddle::Pointer.new(address).to_s.force_encoding(Encoding::UTF_8).scrub
    end

    def self.utf8(text)
      text = text.to_s
      text = text.dup.force_encoding(Encoding::UTF_8) if text.encoding == Encoding::BINARY
      text = text.encode(Encoding::UTF_8, invalid: :replace, undef: :replace) unless text.encoding == Encoding::UTF_8
      text.valid_encoding? ? text : text.scrub
    end
  end

  def self.version
    Native::Version.call.to_s
  end
end
