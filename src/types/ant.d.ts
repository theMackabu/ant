type AntType =
  | 'undefined'
  | 'null'
  | 'boolean'
  | 'number'
  | 'bigint'
  | 'string'
  | 'symbol'
  | 'object'
  | 'array'
  | 'function'
  | 'cfunc'
  | 'promise'
  | 'generator'
  | 'err'
  | 'typedarray'
  | 'functioninfo'
  | 'map'
  | 'set'
  | 'weakmap'
  | 'weakset'
  | 'sourcecode';

type AntHost =
  | 'cygwin'
  | 'darwin'
  | 'dragonfly'
  | 'emscripten'
  | 'freebsd'
  | 'gnu'
  | 'haiku'
  | 'linux'
  | 'netbsd'
  | 'openbsd'
  | 'windows'
  | 'sunos'
  | 'os/2';

interface SymbolConstructor {
  readonly inspect: symbol;
}

interface AntPoolInfo {
  used: number;
  capacity: number;
  blocks: number;
}

interface AntStringPoolInfo extends AntPoolInfo {
  pooled: AntPoolInfo;
  largeLive: AntPoolInfo;
  largeReusable: AntPoolInfo;
  largeQuarantine: AntPoolInfo;
}

interface AntPoolStats {
  rope: AntPoolInfo;
  symbol: AntPoolInfo;
  bigint: AntPoolInfo;
  string: AntStringPoolInfo;
  totalUsed: number;
  totalCapacity: number;
}

interface AntExternalMemory {
  buffers: number;
  code: number;
  total: number;
}

interface AntAllocStats {
  objectCount: number;
  objects: number;
  overflow: number;
  extraSlots: number;
  promises: number;
  proxies: number;
  arrays: number;
  shapes: number;
  closures: number;
  upvalues: number;
  total: number;
}

interface AntStatsResult {
  pools: AntPoolStats;
  alloc: AntAllocStats;
  external: AntExternalMemory;
  intern: {
    count: number;
    bytes: number;
  };
  vm?: {
    stackSize: number;
    stackUsed: number;
    maxFrames: number;
    framesUsed: number;
  };
  cstack: number;
  rss?: number;
  virtualSize?: number;
}

interface AntRaw {
  readonly stack: string;
  typeof(t: unknown): number;
  hash(data: string | ArrayBufferView): bigint;
  compileOnly(source: string, filename?: string): void;
  gcMarkProfile(): AntGcMarkProfile;
  gcMarkProfileEnable(enabled?: boolean): boolean;
  gcMarkProfileReset(): void;
}

interface AntGcMarkProfile {
  enabled: boolean;
  collections: number;
  funcVisits: number;
  childEdges: number;
  constSlots: number;
  timeNs: number;
  timeMs: number;
}

interface AntWebSocketOptions {
  idleTimeout?: number;
  maxPayloadLength?: number;
  perMessageDeflate?: boolean | object;
}

interface AntServeOptions {
  fetch(request: Request, server: AntServer): Response | Promise<Response>;
  port?: number;
  hostname?: string;
  unix?: string;
  idleTimeout?: number;
  requestTimeout?: number;
  websocket?: AntWebSocketOptions;
  tls?: unknown;
}

interface AntServerReloadOptions {
  fetch(request: Request, server: AntServer): Response | Promise<Response>;
}

interface AntRequestIP {
  address: string;
  port: number;
}

interface AntUpgradeWebSocketOptions {
  protocol?: string;
  idleTimeout?: number;
}

interface AntWebSocketUpgrade {
  socket: WebSocket;
  response: Response;
}

interface AntEventSourceStream {
  response: Response;
  send(data: string): void;
  comment(text: string): void;
  close(): void;
}

interface AntServer {
  hostname: string;
  port: number;
  url?: string;
  unix?: string;
  requestIP(request: Request): AntRequestIP | null;
  timeout(request: Request, seconds: number): void;
  stop(force?: boolean): Promise<void>;
  reload(options: AntServerReloadOptions): void;
  upgradeWebSocket(request: Request, options?: AntUpgradeWebSocketOptions): AntWebSocketUpgrade;
  eventSource(): AntEventSourceStream;
}

interface AntCronOptions {
  tz?: string;
}

type AntCronSchedule =
  | '@yearly'
  | '@annually'
  | '@monthly'
  | '@weekly'
  | '@daily'
  | '@midnight'
  | '@hourly'
  | '* * * * *'
  | '0 * * * *'
  | '0 0 * * *'
  | '0 0 * * 0'
  | '0 0 1 * *'
  | '0 0 1 1 *'
  | `${string} ${string} ${string} ${string} ${string}`
  | (string & {});

interface AntCronJob {
  readonly cron: string;
  ref(): AntCronJob;
  stop(): AntCronJob;
  unref(): AntCronJob;
  [Symbol.dispose](): void;
}

interface AntCronController {
  readonly cron: string;
  readonly type: 'scheduled';
  readonly scheduledTime: number;
}

interface AntCron {
  (
    schedule: AntCronSchedule,
    handler: (this: AntCronJob) => unknown,
    options?: AntCronOptions,
  ): AntCronJob;
  (path: string, schedule: AntCronSchedule, title: string): Promise<void>;
  parse(
    expression: AntCronSchedule,
    relativeDate?: Date | number,
    options?: AntCronOptions,
  ): Date | null;
  remove(title: string): Promise<void>;
}

interface AntStatic {
  version: `${number}.${number}.${string}.${number}`;
  channel: 'stable' | 'canary';
  
  target: string;
  revision: string;
  buildDate: string;
  host: AntHost;

  inspect(...args: unknown[]): void;
  typeof(t: unknown): AntType | '??';

  raw: AntRaw;
  stats(): AntStatsResult;
  suppressReporting(): void;
  queueNextTick<Args extends unknown[]>(callback: (...args: Args) => void, ...args: Args): void;

  sleep(seconds: number): void;
  msleep(milliseconds: number): void;
  usleep(microseconds: number): void;

  signal(signum: number, handler: (signum: number) => void): void;
  serve(options: AntServeOptions): AntServer;
  readonly cron: AntCron;
}

declare const Ant: AntStatic;
