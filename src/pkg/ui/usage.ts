import { setUsage } from 'upm/src/cli.ts';
import { storeDir } from 'upm/src/store.ts';

import { binDir, configPath, globalDir } from '../paths.ts';
import { CONFIG_KEYS } from '../settings.ts';

export function installUsage(): void {
  const keys = CONFIG_KEYS.map(({ key, values }) => `  ${key.padEnd(32)} ${values.join(' | ')}`).join('\n');
  setUsage(`ant ${process.versions.ant} — package manager

Usage
  ant install [--production] [--frozen-lockfile] [--verify]    (also i)
  ant add <spec>... [-D | -O] [-E] [-g] [-w <workspace>]    (also a)
  ant remove <name>... [-g] [-w <workspace>]    (also rm)
  ant update [<name>...]    (also up)
  ant run [-w <workspace>... | --workspaces] [--if-present] [<script> [args...]]
  ant <script> [args...]
  ant x [--ant] [--trust] [-p <spec>...] <command> [args...]    (also exec)
  ant x [--trust] [-p <spec>...] -c '<command line>'
  ant trust [<name>... | --all]
  ant why <name>
  ant info <spec>
  ant ls [-g]
  ant cache info | prune
  ant config get <key>
  ant config set <key> <value>
  ant init
  ant create <template | org/repo> [dest] [args...]

Sources
  ants.land:<spec>     from ants.land, https://npm.ants.land (also land:)
  npm:<spec>           from npm, https://registry.npmjs.org
  Unprefixed specs use install.defaultRegistry, and a name ants.land does not have
  is read from npm while install.missingPackageFallback is npm. A prefix applies
  to that package only: a scoped one gets an .npmrc scope line, an unscoped one
  its tarball url, and the rest of the tree keeps the default registry.

Options
  -g, --global         add, remove, ls: the global packages; their bins go in
                       ${binDir()}
  -D, --dev            add: save to devDependencies
  -O, --optional       add: save to optionalDependencies
  -E, --exact          add: save an exact version for names and tags
  -a, --all            trust: every package with pending lifecycle scripts
  --ant                x: run the command's node scripts with ant
  --trust              x: run the lifecycle scripts of the packages it installs,
                       but not those of their dependencies
  -p, --package <spec> x: install a package for the command (repeatable)
  -c, --call <line>    x: run a shell line with -p packages on PATH
  --dir <path>         project directory (default: nearest package.json or workspace
                       root; also -C, --prefix)
  --frozen-lockfile    install: fail if ant.lock is missing or stale
  --production         skip dev-only packages
  --verify             install: check file contents, links, bins and peers
  --ignore-scripts     install: skip the lifecycle scripts of trusted packages
  --min-release-age <days>
                       pick only versions published at least this long ago
                       (default 0: off)
  --min-release-age-exclude <name|glob>
                       exempt from the release age (repeatable)
  --before <date>      pick only versions published before this date
  --offline            never use the network
  --prefer-offline     pick from kept registry documents without checking for newer ones
  --registry <url>     override the registry
  --store <dir>        package store directory
  -w, --workspace <name|path>
                       add, remove, run: select workspaces (repeatable)
  --workspaces         run: select all workspaces
  --include-workspace-root
                       run --workspaces: run the root first
  --if-present         run: skip a missing script, or workspaces missing it
  --json               print JSON
  -s, --silent         no progress, run banner or install summary (also -q)
  --no-progress        no progress bar (drawn on a terminal, not in CI)
  --verbose            print debug messages
  -h, --help           show help

Config
${keys}
  File: ${configPath()}
  .npmrc: registry, @scope:registry, credentials, save-exact, min-release-age,
  before, min-release-age-exclude[], offline, prefer-offline and hoist are read from
  the project, then ~/.npmrc; npm_config_* variables and flags override them.
  package.json: "ant": { "minReleaseAge": <days> } in the root sets the project's
  default release age, under .npmrc; trustedDependencies lists the packages whose
  lifecycle scripts run.

Paths
  store                ${storeDir(process.env.UPM_STORE)}
  global               ${globalDir()}`);
}
