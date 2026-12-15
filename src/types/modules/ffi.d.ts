declare module 'ant:ffi' {
  interface FFITypeConstants {
    void: 'void';
    int8: 'int8';
    int16: 'int16';
    int: 'int';
    int64: 'int64';
    uint8: 'uint8';
    uint16: 'uint16';
    uint32: 'uint32';
    uint64: 'uint64';
    float: 'float';
    double: 'double';
    pointer: 'pointer';
    string: 'string';
    spread: '...';
  }

  type FFIType = FFITypeConstants[keyof FFITypeConstants];
  type FFIValueType = Exclude<FFIType, '...'>;

  interface FunctionSignature {
    returns: FFIValueType;
    args: FFIType[];
  }

  interface FFIPointer {
    address(): number;
    isNull(): boolean;
    offset(bytes: number): FFIPointer;
    read(type?: FFIValueType): unknown;
    write(type: FFIValueType, value: unknown): FFIPointer;
    free(): FFIPointer;
  }

  interface FFICallback {
    address(): number;
    close(): FFICallback;
  }

  interface FFIFunction<Args extends unknown[] = unknown[], Return = unknown> {
    (...args: Args): Return;
    address(): number;
  }

  interface FFILibrary {
    define(name: string, signature: FunctionSignature | [FFIValueType, FFIType[]]): FFIFunction;
    call(name: string, ...args: unknown[]): unknown;
    close(): FFILibrary;
  }

  const suffix: 'dylib' | 'so' | 'dll';
  const FFIType: FFITypeConstants;

  function alloc(size: number): FFIPointer;
  function pointer(value?: string | FFIPointer | FFICallback | ArrayBuffer | ArrayBufferView | null): FFIPointer;
  function callback(signature: FunctionSignature | [FFIValueType, FFIType[]], fn: (...args: unknown[]) => unknown): FFICallback;
  function callback(fn: (...args: unknown[]) => unknown, signature: FunctionSignature | [FFIValueType, FFIType[]]): FFICallback;
  function dlopen<T extends object = {}>(libraryPath: string | null): FFILibrary & T;
}

declare module 'node:ffi' {
  const suffix: 'dylib' | 'so' | 'dll';
  const types: {
    readonly VOID: 'void';
    readonly POINTER: 'pointer';
    readonly BUFFER: 'buffer';
    readonly ARRAY_BUFFER: 'arraybuffer';
    readonly FUNCTION: 'function';
    readonly BOOL: 'bool';
    readonly CHAR: 'char';
    readonly STRING: 'string';
    readonly FLOAT: 'float';
    readonly DOUBLE: 'double';
    readonly INT_8: 'int8';
    readonly UINT_8: 'uint8';
    readonly INT_16: 'int16';
    readonly UINT_16: 'uint16';
    readonly INT_32: 'int32';
    readonly UINT_32: 'uint32';
    readonly INT_64: 'int64';
    readonly UINT_64: 'uint64';
    readonly FLOAT_32: 'float32';
    readonly FLOAT_64: 'float64';
  };

  type FFIType = typeof types[keyof typeof types] | 'ptr' | 'str' | 'f32' | 'f64'
    | 'i8' | 'u8' | 'i16' | 'u16' | 'i32' | 'u32' | 'i64' | 'u64';
  interface Signature {
    return?: FFIType;
    arguments?: readonly Exclude<FFIType, 'void'>[];
  }

  type PointerType = 'ptr' | 'pointer' | 'buffer' | 'arraybuffer' | 'function' | 'str' | 'string';
  type WideType = 'int64' | 'uint64' | 'i64' | 'u64';
  type Source = ArrayBufferLike | ArrayBufferView;
  type Input<T> = T extends PointerType ? bigint | Source | string | null | undefined
    : T extends WideType ? bigint | number : number;
  type Output<T> = T extends PointerType | WideType ? bigint : T extends 'void' | undefined ? void : number;
  type Inputs<T extends readonly unknown[]> = { [K in keyof T]: Input<T[K]> };
  type Outputs<T extends readonly unknown[]> = { [K in keyof T]: Output<T[K]> };
  type Params<S extends Signature> = S extends { arguments: infer A extends readonly FFIType[] } ? A : [];
  type NativeFunction<S extends Signature> = {
    (...args: Inputs<Params<S>>): S extends { return: infer R } ? Output<R> : void;
    pointer: bigint;
  };
  type Definitions = Record<string, Signature>;
  type Functions<D extends Definitions> = { [K in keyof D]: NativeFunction<D[K]> };
  type FunctionTable = Record<string, ((...args: any[]) => number | bigint | void) & { pointer: bigint }>;

  class DynamicLibrary {
    constructor(path: string | null);
    readonly path: string;
    readonly functions: FunctionTable;
    readonly symbols: Record<string, bigint>;
    close(): void;
    [Symbol.dispose](): void;
    getFunction<const S extends Signature>(name: string, signature: S): NativeFunction<S>;
    toFunction<const S extends Signature>(pointer: bigint, signature: S): NativeFunction<S>;
    getFunctions(): FunctionTable;
    getFunctions<const D extends Definitions>(definitions: D): Functions<D>;
    getSymbol(name: string): bigint;
    getSymbols(): Record<string, bigint>;
    registerCallback(callback: () => void): bigint;
    registerCallback<const S extends Signature>(signature: S, callback: (...args: Outputs<Params<S>>) => void | number | bigint): bigint;
    unregisterCallback(pointer: bigint): void;
    refCallback(pointer: bigint): void;
    unrefCallback(pointer: bigint): void;
  }

  function dlopen<const D extends Definitions = {}>(path: string | null, definitions?: D): {
    lib: DynamicLibrary;
    functions: Functions<D>;
    [Symbol.dispose](): void;
  };
  function dlclose(lib: DynamicLibrary): void;
  function dlsym(lib: DynamicLibrary, symbol: string): bigint;
  function getRawPointer(source: Source): bigint;
  function getCurrentEventLoop(): bigint;
  function toString(pointer: bigint): string | null;
  function toArrayBuffer(pointer: bigint, length: number, copy?: boolean): ArrayBuffer;
  function toBuffer(pointer: bigint, length: number, copy?: boolean): Uint8Array & BufferMethods;
  function exportString(str: string, pointer: bigint, length: number, encoding?: string): void;
  function exportBuffer(buffer: Uint8Array & BufferMethods, pointer: bigint, length: number): void;
  function exportArrayBuffer(buffer: ArrayBuffer, pointer: bigint, length: number): void;
  function exportArrayBufferView(view: ArrayBufferView, pointer: bigint, length: number): void;

  type Getter<T = number> = (pointer: bigint, offset?: number) => T;
  type Setter<T = number> = (pointer: bigint, offset: number, value: T) => void;
  const getInt8: Getter, getUint8: Getter, getInt16: Getter, getUint16: Getter;
  const getInt32: Getter, getUint32: Getter, getFloat32: Getter, getFloat64: Getter;
  const getInt64: Getter<bigint>, getUint64: Getter<bigint>;
  const setInt8: Setter, setUint8: Setter, setInt16: Setter, setUint16: Setter;
  const setInt32: Setter, setUint32: Setter, setFloat32: Setter, setFloat64: Setter;
  const setInt64: Setter<bigint | number>, setUint64: Setter<bigint | number>;
}
