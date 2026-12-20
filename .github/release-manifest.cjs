const fs = require('node:fs');
const path = require('node:path');

function releaseManifest(dir, repository, tag, revision) {
  const version = tag.replace(/^v/, '');
  const releases = `https://github.com/${repository}/releases`;
  const source = { type: 'release', html_url: `${releases}/tag/${tag}`, published_at: null };

  const manifest = {
    schema: 1,
    version: { latest: version, tag, source },
    generated_at: new Date().toISOString(),
    ant: [],
    sandbox: [],
    kernel: [],
  };

  for (const name of fs.readdirSync(dir).sort()) {
    const binary = /^ant-((linux|darwin|windows)-(x64|aarch64)(-musl)?)(?:\.exe)?$/.exec(name);
    const image = /^ant-(sandbox|kernel)-(x64|aarch64)\.img$/.exec(name);
    if (!binary && !image) continue;

    const kind = binary ? 'ant' : image[1];
    const download_url = `${releases}/download/${tag}/${name}`;
    const size = fs.statSync(path.join(dir, name)).size;
    if (!size) throw new Error(`Empty release asset: ${name}`);
    const entry = {
      available: true, kind, name, revision, download_url,
      artifact: { name, size_in_bytes: size, browser_download_url: download_url },
      source: { ...source, repository, tag_name: tag, name: tag },
    };
    if (binary) {
      const [, target, os, arch, musl] = binary;
      const libc = os === 'linux' ? (musl ? 'musl' : 'glibc') : undefined;
      manifest.ant.push({ target, os, arch, libc, version, release_notes_url: source.html_url, ...entry });
    } else {
      manifest[kind].push({ arch: image[2], ...entry });
    }
  }
  if (!manifest.ant.some(entry => entry.name === 'ant-linux-x64')) {
    throw new Error('Missing release binary ant-linux-x64');
  }
  return manifest;
}

module.exports = releaseManifest;

if (require.main === module) {
  const [dir, tag, revision] = process.argv.slice(2);
  const manifest = releaseManifest(dir, process.env.GITHUB_REPOSITORY, tag, revision);
  console.log(JSON.stringify(manifest, null, 2));
}
