import { DefaultSerializer, DefaultDeserializer } from 'node:v8';
import { Buffer } from 'node:buffer';

const VIEW_TAG = 0;
const OBJECT_TAG = 1;

class ChildProcessSerializer extends DefaultSerializer {
  _writeHostObject(object) {
    if (ArrayBuffer.isView(object)) {
      this.writeUint32(VIEW_TAG);
      return super._writeHostObject(object);
    }
    this.writeUint32(OBJECT_TAG);
    this.writeValue({ ...object });
  }
}

class ChildProcessDeserializer extends DefaultDeserializer {
  _readHostObject() {
    if (this.readUint32() === VIEW_TAG) return super._readHostObject();
    return this.readValue();
  }
}

export function serialize(message) {
  const serializer = new ChildProcessSerializer();
  serializer.writeRawBytes(Buffer.allocUnsafe(4));
  serializer.writeHeader();
  serializer.writeValue(message);

  const framed = serializer.releaseBuffer();
  framed.writeUInt32BE(framed.length - 4, 0);
  return framed;
}

export function deserialize(payload) {
  const deserializer = new ChildProcessDeserializer(payload);
  deserializer.readHeader();
  return deserializer.readValue();
}
