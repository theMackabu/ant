import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { cargoHashFromError, narHash, replaceCargoHash } from "../packages/nix/update-vendor-hashes.js";

const placeholder = "sha256-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=";
const actual = "sha256-O2n/w7a+BZcsPhNXQELAoSKhvk4RFVBSAua2550zKhc=";
const mismatch = `error: hash mismatch in fixed-output derivation '/nix/store/abc-ant-rust-cargo-deps-vendor-staging.drv':
         specified: ${placeholder}
            got:    ${actual}
`;
assert.equal(cargoHashFromError(mismatch, "ant-rust-cargo-deps"), actual);
assert.equal(cargoHashFromError(mismatch, "ant-rust-std-cargo-deps"), undefined);
assert.equal(cargoHashFromError(mismatch.replace(placeholder, actual), "ant-rust-cargo-deps"), undefined);
assert.equal(cargoHashFromError("error: download failed", "ant-rust-cargo-deps"), undefined);

const packageNix = `
  rustCargoDeps = rustPlatform.fetchCargoVendor {
    hash = "project";
  };
  unrelated = { hash = "keep"; };
  rustStdCargoDeps = rustPlatform.fetchCargoVendor {
    hash = "stdlib";
  };
`;
const updated = replaceCargoHash(packageNix, "rustCargoDeps", actual);
assert.equal(updated, packageNix.replace("project", actual));
assert.equal(replaceCargoHash(updated, "rustCargoDeps", actual), updated);
assert.equal(replaceCargoHash(updated, "rustStdCargoDeps", actual), updated.replace("stdlib", actual));
assert.throws(() => replaceCargoHash(packageNix.replace('hash = "project";', ""), "rustCargoDeps", actual));
assert.throws(() => replaceCargoHash(packageNix + packageNix, "rustCargoDeps", actual));

const root = fs.mkdtempSync(path.join(os.tmpdir(), "ant-vendor-hash-"));
try {
  const nested = path.join(root, "nested");
  fs.mkdirSync(nested);
  fs.writeFileSync(path.join(nested, "source.c"), "original source\n");
  const clean = narHash(root);
  fs.writeFileSync(path.join(root, ".DS_Store"), "Finder metadata");
  fs.writeFileSync(path.join(nested, ".DS_Store"), "nested Finder metadata");
  assert.equal(narHash(root), clean);
  assert.equal(
    narHash(null, new Map([
      ["nested", nested],
      [".DS_Store", path.join(root, ".DS_Store")],
    ])),
    clean,
  );
  fs.writeFileSync(path.join(nested, "source.c"), "changed source\n");
  assert.notEqual(narHash(root), clean);
  fs.writeFileSync(path.join(nested, "source.c"), "original source\n");
  fs.writeFileSync(path.join(nested, ".DS_Store.keep"), "real input");
  assert.notEqual(narHash(root), clean);
  console.log("Nix vendor hash tests passed");
} finally {
  fs.rmSync(root, { recursive: true, force: true });
}
