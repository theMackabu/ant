# Run Ant in a browser

Copy the installed package’s `dist/` directory to your site. Keep the loader, generated bindings and `ant.wasm` together. The loader resolves the binary relative to `module.js`.

Save this page as `index.html` beside `dist/`.

```html
<!doctype html>
<meta charset="utf-8">
<title>Ant</title>
<output></output>

<script type="module">
  import { Ant } from './dist/index.js';

  const ant = await Ant.create();

  try {
    document.querySelector('output').textContent = await ant.eval('6 * 7');
  } finally {
    ant.dispose();
  }
</script>
```

With Python 3 installed, start a local server from the directory containing the page.

```sh
python3 -m http.server 4173 --bind 127.0.0.1
```

Open <http://127.0.0.1:4173/>. The page displays `42`. Serve `ant.wasm` with `Content-Type: application/wasm` for streaming compilation. The loader can also compile the complete response after download.

## Run in a worker

`ant.eval()` returns a promise, but the interpreter and host functions run on the calling thread. For longer scripts, create the instance inside a module worker.

Save this as `worker.js` beside the page.

```js
import { Ant } from './dist/index.js';

const ant = await Ant.create({ timeout: 100 });

try {
  const value = await ant.eval('6 * 7');
  self.postMessage(value);
} finally {
  ant.dispose();
}
```

Replace the page’s script with the following code.

```html
<script type="module">
  const worker = new Worker('./worker.js', { type: 'module' });

  worker.onmessage = event => {
    document.querySelector('output').textContent = event.data;
    worker.terminate();
  };
</script>
```

The page displays the same result. The page can also call `worker.terminate()` while a host callback is running.

[Execution limits](api.md#antcreateoptions) · [Guest runtime](runtime.md) · [All docs](index.md)
