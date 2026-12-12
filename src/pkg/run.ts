import { scriptEnv, shellLine as formatLine } from 'upm/src/run.ts';
import type { Script } from 'upm/src/run.ts';

export * from 'upm/src/run.ts';

export function shellLine(command: string, args: string[]): string {
  return formatLine(command, args, false);
}

export async function runScript(script: Script): Promise<number> {
  const { runPackageScript } = await import('ant:internal/shell/script');
  const line = shellLine(script.command, script.args);
  return runPackageScript(line, script.dir, scriptEnv(script));
}
