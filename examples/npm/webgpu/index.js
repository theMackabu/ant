import { create, globals } from 'webgpu';

Object.assign(globalThis, globals);

const gpu = create([]);
const adapter = await gpu.requestAdapter();
if (!adapter) throw new Error('no GPU adapter available');

const device = await adapter.requestDevice();
console.log(`adapter: ${adapter.info.vendor} ${adapter.info.architecture}`);

async function readBack(buffer, size) {
  const staging = device.createBuffer({ size, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
  const encoder = device.createCommandEncoder();
  encoder.copyBufferToBuffer(buffer, 0, staging, 0, size);
  device.queue.submit([encoder.finish()]);

  await staging.mapAsync(GPUMapMode.READ);
  const bytes = staging.getMappedRange().slice(0);
  staging.unmap();
  staging.destroy();
  return bytes;
}

function tensor(values) {
  const data = Float32Array.from(values);
  const buffer = device.createBuffer({
    size: data.byteLength,
    usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC,
    mappedAtCreation: true,
  });

  new Float32Array(buffer.getMappedRange()).set(data);
  buffer.unmap();

  return {
    buffer,
    length: data.length,
    toArray: async () => Array.from(new Float32Array(await readBack(buffer, data.byteLength))),
  };
}

const multiplyModule = device.createShaderModule({
  code: `
    @group(0) @binding(0) var<storage, read> a: array<f32>;
    @group(0) @binding(1) var<storage, read> b: array<f32>;
    @group(0) @binding(2) var<storage, read_write> out: array<f32>;

    @compute @workgroup_size(64)
    fn main(@builtin(global_invocation_id) id: vec3u) {
      if (id.x < arrayLength(&out)) {
        out[id.x] = a[id.x] * b[id.x];
      }
    }
  `,
});

const multiplyPipeline = device.createComputePipeline({
  layout: 'auto',
  compute: { module: multiplyModule, entryPoint: 'main' },
});

function multiply(a, b) {
  const out = tensor(new Float32Array(a.length));
  const bindGroup = device.createBindGroup({
    layout: multiplyPipeline.getBindGroupLayout(0),
    entries: [a, b, out].map((t, binding) => ({ binding, resource: { buffer: t.buffer } })),
  });

  const encoder = device.createCommandEncoder();
  const pass = encoder.beginComputePass();
  pass.setPipeline(multiplyPipeline);
  pass.setBindGroup(0, bindGroup);
  pass.dispatchWorkgroups(Math.ceil(a.length / 64));
  pass.end();
  device.queue.submit([encoder.finish()]);

  return out;
}

const product = multiply(tensor([1, 2, 3, 4]), tensor([5, 6, 7, 8]));
console.log('multiply:', await product.toArray());

const size = 512;
const bytesPerRow = size * 4;

const triangleModule = device.createShaderModule({
  code: `
    struct Vertex {
      @builtin(position) position: vec4f,
      @location(0) color: vec3f,
    }

    @vertex
    fn vs(@builtin(vertex_index) index: u32) -> Vertex {
      var corners = array(vec2f(0.0, 0.9), vec2f(-0.9, -0.9), vec2f(0.9, -0.9));
      var colors = array(vec3f(1.0, 0.2, 0.3), vec3f(0.2, 1.0, 0.4), vec3f(0.3, 0.4, 1.0));
      return Vertex(vec4f(corners[index], 0.0, 1.0), colors[index]);
    }

    @fragment
    fn fs(vertex: Vertex) -> @location(0) vec4f {
      return vec4f(vertex.color, 1.0);
    }
  `,
});

const trianglePipeline = await device.createRenderPipelineAsync({
  layout: 'auto',
  vertex: { module: triangleModule },
  fragment: { module: triangleModule, targets: [{ format: 'rgba8unorm' }] },
});

const target = device.createTexture({
  size: [size, size],
  format: 'rgba8unorm',
  usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.COPY_SRC,
});

const pixels = device.createBuffer({
  size: bytesPerRow * size,
  usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST,
});

const encoder = device.createCommandEncoder();
const pass = encoder.beginRenderPass({
  colorAttachments: [{ view: target.createView(), clearValue: [0.05, 0.05, 0.08, 1], loadOp: 'clear', storeOp: 'store' }],
});
pass.setPipeline(trianglePipeline);
pass.draw(3);
pass.end();
encoder.copyTextureToBuffer({ texture: target }, { buffer: pixels, bytesPerRow }, [size, size]);
device.queue.submit([encoder.finish()]);

await pixels.mapAsync(GPUMapMode.READ);
const image = new Uint8Array(pixels.getMappedRange().slice(0));
pixels.unmap();

function supportsKittyGraphics() {
  if (!process.stdout.isTTY) return false;
  const { TERM = '', TERM_PROGRAM = '', KITTY_WINDOW_ID, GHOSTTY_RESOURCES_DIR, WEZTERM_EXECUTABLE } = process.env;
  return Boolean(
    KITTY_WINDOW_ID || GHOSTTY_RESOURCES_DIR || WEZTERM_EXECUTABLE ||
    TERM.includes('kitty') || TERM.includes('ghostty') ||
    TERM_PROGRAM === 'ghostty' || TERM_PROGRAM === 'WezTerm'
  );
}

function kittyImage(rgba, width, height) {
  const encoded = Buffer.from(rgba.buffer, rgba.byteOffset, rgba.byteLength).toString('base64');
  const chunkSize = 4096;
  let out = '';

  for (let offset = 0; offset < encoded.length; offset += chunkSize) {
    const more = offset + chunkSize < encoded.length ? 1 : 0;
    const control = offset === 0 ? `a=T,f=32,s=${width},v=${height},m=${more}` : `m=${more}`;
    out += `\x1b_G${control};${encoded.slice(offset, offset + chunkSize)}\x1b\\`;
  }

  return out;
}

function asciiImage(rgba, width, height, columns, rows) {
  const ramp = ' .:-=+*#%@';
  const lines = [];

  for (let row = 0; row < rows; row++) {
    let line = '';
    for (let column = 0; column < columns; column++) {
      const x = Math.floor(((column + 0.5) * width) / columns);
      const y = Math.floor(((row + 0.5) * height) / rows);
      const at = (y * width + x) * 4;
      const luma = (0.2126 * rgba[at] + 0.7152 * rgba[at + 1] + 0.0722 * rgba[at + 2]) / 255;
      line += ramp[Math.round(luma * (ramp.length - 1))];
    }
    lines.push(line);
  }

  return lines.join('\n');
}

const forceKitty = process.argv.includes('--kitty');
const forceAscii = process.argv.includes('--ascii');

console.log('render:');
if (!forceAscii && (forceKitty || supportsKittyGraphics())) {
  process.stdout.write(kittyImage(image, size, size) + '\n');
} else {
  console.log(asciiImage(image, size, size, 48, 24));
}

device.pushErrorScope('validation');
device.createBuffer({ size: 8, usage: 0 });
const error = await device.popErrorScope();
console.log(`error scope: ${error.constructor.name}: ${error.message.split('\n')[0]}`);

device.destroy();
