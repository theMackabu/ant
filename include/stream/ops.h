#ifdef STREAM_OP
STREAM_OP(once,     fn, this_val)
STREAM_OP(destroy,  stream)
STREAM_OP(call,     stream, callback)
STREAM_OP(pipeline, callback)
STREAM_OP(dispose,  promise, error)
STREAM_OP(pipe,     source, dest, on_data, on_drain, on_end, on_close, on_error)
STREAM_OP(finished, stream, callback, on_finish, on_close, on_error)
STREAM_OP(from,     readable, source, iterator, reader, next, on_result, on_value, on_reject)
STREAM_OP(web,      source, stream, controller, on_data, on_end, on_error)
STREAM_OP(iter,     stream, pending, overflow, error, on_readable, on_end, on_error, on_close)
STREAM_OP(consume,  iterator, next, promise, output, on_step, on_reject)
STREAM_OP(sink,     source, stream, pending, closed, on_drain, on_finish, on_close)
STREAM_OP(writer,   writable, writer, reader)
STREAM_OP(settle,   callback, error)
STREAM_OP(duplex,   duplex, readable, writable, on_drain, on_finish, on_close)
STREAM_OP(gen,      pending, chunk, callback, signal, result)
#undef STREAM_OP
#endif
