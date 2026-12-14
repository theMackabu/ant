// @ant: compact_on_build
export class ArithError extends Error {
  constructor(message, token) {
    super(message);
    this.token = token;
  }
}

export class ShellExit {
  constructor(status) {
    this.status = status;
  }
}

export class ShellReturn {
  constructor(status) {
    this.status = status;
  }
}

export class ShellError {
  constructor(message, status = 1, fatal = false) {
    this.message = message;
    this.status = status;
    this.fatal = fatal;
  }
}

export function toShellError(error) {
  if (error instanceof ShellError) return error;
  if (error instanceof ArithError) return new ShellError(`${error.message}${error.token ? ` (error token is "${error.token}")` : ''}`);
  return null;
}
