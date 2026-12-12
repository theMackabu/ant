// @ant: compact_on_build
import { argString, define } from 'ant:internal/shell/builtins/shared';
import { decodeEscapes } from 'ant:internal/shell/escapes';
import { shellQuote, units } from 'ant:internal/shell/expansion';
import { setVar } from 'ant:internal/shell/variables';

define('echo', (ctx, argv, io) => {
  let i = 1;
  let newline = true;
  let escapes = ctx.opts.xpg_echo;
  while (i < argv.length && /^-[neE]+$/.test(argString(argv[i]))) {
    for (const flag of argString(argv[i]).slice(1)) {
      if (flag === 'n') newline = false;
      else if (flag === 'e') escapes = true;
      else escapes = false;
    }
    i++;
  }
  let text = '';
  for (let k = i; k < argv.length; k++) {
    if (k > i) text += ' ';
    text += argString(argv[k]);
  }
  if (escapes) {
    const r = decodeEscapes(text, 'echo');
    io.out(r.text);
    if (r.stop) return 0;
  } else io.out(text);
  if (newline) io.out('\n');
  return 0;
});

function parseIntArg(text) {
  const s = text.trim();
  if (s === '') return { value: 0n, ok: true };
  if (s[0] === "'" || s[0] === '"') return { value: BigInt(s.length > 1 ? s.codePointAt(1) : 0), ok: true };
  let m = /^([+-]?)(0[xX][0-9a-fA-F]+|0[0-7]*|[1-9][0-9]*)$/.exec(s);
  if (m) {
    let digits = m[2];
    let value;
    if (/^0[xX]/.test(digits)) value = BigInt(digits);
    else if (digits.length > 1 && digits[0] === '0') value = BigInt('0o' + digits.slice(1));
    else value = BigInt(digits);
    return { value: m[1] === '-' ? -value : value, ok: true };
  }
  m = /^([+-]?[0-9]+)/.exec(s);
  return { value: m ? BigInt(m[1]) : 0n, ok: false };
}

function parseFloatArg(text) {
  const s = text.trim();
  if (s === '') return { value: 0, ok: true };
  if (s[0] === "'" || s[0] === '"') return { value: s.length > 1 ? s.codePointAt(1) : 0, ok: true };
  if (/^[+-]?(inf|infinity)$/i.test(s)) return { value: s[0] === '-' ? -Infinity : Infinity, ok: true };
  if (/^[+-]?nan$/i.test(s)) return { value: NaN, ok: true };
  if (/^[+-]?0[xX][0-9a-fA-F]+$/.test(s)) return { value: Number(BigInt(s.replace(/^[+-]/, ''))) * (s[0] === '-' ? -1 : 1), ok: true };
  const n = Number(s);
  if (!Number.isNaN(n)) return { value: n, ok: true };
  const m = /^[+-]?([0-9]*\.?[0-9]+([eE][+-]?[0-9]+)?)/.exec(s);
  return { value: m ? Number(m[0]) : 0, ok: false };
}

function expString(value, precision, upper) {
  let s = value.toExponential(precision);
  s = s.replace(/e([+-])(\d)$/, 'e$10$2');
  return upper ? s.toUpperCase() : s;
}

function formatFloat(conv, value, precision, alt) {
  if (!Number.isFinite(value)) {
    const s = Number.isNaN(value) ? 'nan' : value < 0 ? '-inf' : 'inf';
    return conv === conv.toUpperCase() ? s.toUpperCase() : s;
  }
  if (precision === null) precision = 6;
  switch (conv) {
    case 'f':
    case 'F':
      return value.toFixed(precision);
    case 'e':
    case 'E':
      return expString(value, precision, conv === 'E');
    case 'g':
    case 'G': {
      const p = precision === 0 ? 1 : precision;
      if (value === 0) return alt ? (0).toFixed(p - 1) : '0';
      const exp = Math.floor(Math.log10(Math.abs(Number(value.toExponential(p - 1)))));
      let s;
      if (exp < -4 || exp >= p) {
        s = expString(value, p - 1, conv === 'G');
        if (!alt) s = s.replace(/\.?0+([eE])/, '$1');
      } else {
        s = value.toFixed(Math.max(0, p - 1 - exp));
        if (!alt && s.includes('.')) s = s.replace(/\.?0+$/, '');
      }
      return s;
    }
    case 'a':
    case 'A':
      return value.toString(16);
  }
  return String(value);
}

function padUnits(ctx, text, width, left) {
  if (width === null) return text;
  const length = (units(ctx, text) ?? text).length;
  if (length >= width) return text;
  return left ? text + ' '.repeat(width - length) : ' '.repeat(width - length) + text;
}

function pad(text, width, left, zero) {
  if (width === null || text.length >= width) return text;
  if (left) return text + ' '.repeat(width - text.length);
  if (zero) {
    const sign = /^[+\- ]/.test(text) ? text[0] : '';
    const prefix = /^[+\- ]?0[xX]/.test(text) ? text.slice(0, sign.length + 2) : sign;
    return prefix + '0'.repeat(width - text.length) + text.slice(prefix.length);
  }
  return ' '.repeat(width - text.length) + text;
}

const startTime = Date.now();
const DAYS = ['Sunday', 'Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday'];
const MONTHS = ['January', 'February', 'March', 'April', 'May', 'June', 'July', 'August', 'September', 'October', 'November', 'December'];

function strftime(format, d) {
  const two = n => String(n).padStart(2, '0');
  const dayOfYear = () => {
    const start = new Date(d.getFullYear(), 0, 1);
    return Math.floor((d - start) / 86400000) + 1;
  };
  const offset = () => {
    const minutes = -d.getTimezoneOffset();
    const sign = minutes >= 0 ? '+' : '-';
    const abs = Math.abs(minutes);
    return `${sign}${two(Math.floor(abs / 60))}${two(abs % 60)}`;
  };
  const zone = () => {
    try {
      return new Intl.DateTimeFormat('en-US', { timeZoneName: 'short' }).formatToParts(d).find(p => p.type === 'timeZoneName')?.value || offset();
    } catch {
      return offset();
    }
  };
  const hour12 = () => d.getHours() % 12 || 12;
  const week = first => {
    const jan1 = new Date(d.getFullYear(), 0, 1).getDay();
    const offsetDays = (7 + first - jan1) % 7;
    return two(Math.floor((dayOfYear() - 1 - offsetDays + 7) / 7));
  };
  let out = '';
  for (let i = 0; i < format.length; i++) {
    const ch = format[i];
    if (ch !== '%' || i + 1 >= format.length) {
      out += ch;
      continue;
    }
    const f = format[++i];
    switch (f) {
      case 'a': out += DAYS[d.getDay()].slice(0, 3); break;
      case 'A': out += DAYS[d.getDay()]; break;
      case 'b': case 'h': out += MONTHS[d.getMonth()].slice(0, 3); break;
      case 'B': out += MONTHS[d.getMonth()]; break;
      case 'c': out += `${DAYS[d.getDay()].slice(0, 3)} ${MONTHS[d.getMonth()].slice(0, 3)} ${String(d.getDate()).padStart(2)} ${two(d.getHours())}:${two(d.getMinutes())}:${two(d.getSeconds())} ${d.getFullYear()}`; break;
      case 'C': out += two(Math.floor(d.getFullYear() / 100)); break;
      case 'd': out += two(d.getDate()); break;
      case 'D': out += `${two(d.getMonth() + 1)}/${two(d.getDate())}/${two(d.getFullYear() % 100)}`; break;
      case 'e': out += String(d.getDate()).padStart(2); break;
      case 'F': out += `${d.getFullYear()}-${two(d.getMonth() + 1)}-${two(d.getDate())}`; break;
      case 'H': out += two(d.getHours()); break;
      case 'I': out += two(hour12()); break;
      case 'j': out += String(dayOfYear()).padStart(3, '0'); break;
      case 'k': out += String(d.getHours()).padStart(2); break;
      case 'l': out += String(hour12()).padStart(2); break;
      case 'm': out += two(d.getMonth() + 1); break;
      case 'M': out += two(d.getMinutes()); break;
      case 'n': out += '\n'; break;
      case 'p': out += d.getHours() < 12 ? 'AM' : 'PM'; break;
      case 'P': out += d.getHours() < 12 ? 'am' : 'pm'; break;
      case 'r': out += `${two(hour12())}:${two(d.getMinutes())}:${two(d.getSeconds())} ${d.getHours() < 12 ? 'AM' : 'PM'}`; break;
      case 'R': out += `${two(d.getHours())}:${two(d.getMinutes())}`; break;
      case 's': out += String(Math.floor(d.getTime() / 1000)); break;
      case 'S': out += two(d.getSeconds()); break;
      case 't': out += '\t'; break;
      case 'T': case 'X': out += `${two(d.getHours())}:${two(d.getMinutes())}:${two(d.getSeconds())}`; break;
      case 'u': out += String(d.getDay() || 7); break;
      case 'U': out += week(0); break;
      case 'W': out += week(1); break;
      case 'w': out += String(d.getDay()); break;
      case 'x': out += `${two(d.getMonth() + 1)}/${two(d.getDate())}/${two(d.getFullYear() % 100)}`; break;
      case 'y': out += two(d.getFullYear() % 100); break;
      case 'Y': out += String(d.getFullYear()); break;
      case 'z': out += offset(); break;
      case 'Z': out += zone(); break;
      case '%': out += '%'; break;
      default: out += '%' + f;
    }
  }
  return out;
}

function printfFormat(ctx, format, args, io) {
  let out = '';
  let argi = 0;
  let status = 0;
  const next = () => (argi < args.length ? args[argi++] : null);
  const fmt = decodeEscapes(format, 'printf').text;
  for (;;) {
    let consumed = false;
    for (let i = 0; i < fmt.length; i++) {
      const ch = fmt[i];
      if (ch !== '%') {
        out += ch;
        continue;
      }
      if (fmt[i + 1] === '%') {
        out += '%';
        i++;
        continue;
      }
      const t = /^%(-?)([0-9]+)?(?:\.([0-9]+))?\(([^)]*)\)T/.exec(fmt.slice(i));
      if (t) {
        i += t[0].length - 1;
        consumed = true;
        const raw = next();
        const value = raw === null || raw === '' || raw === '-1' ? Date.now() / 1000 : raw === '-2' ? startTime / 1000 : Number(parseIntArg(raw).value);
        let text = strftime(t[4] || '%X', new Date(value * 1000));
        if (t[3] !== undefined) text = text.slice(0, Number(t[3]));
        out += pad(text, t[2] === undefined ? null : Number(t[2]), t[1] === '-', false);
        continue;
      }
      const m = /^%([-+ #0]*)(\*|[0-9]+)?(?:\.(\*|[0-9]*))?([hlLqjzt]*)([diouxXeEfFgGaAcsbq])/.exec(fmt.slice(i));
      if (!m) {
        io.error('printf', `${fmt.slice(i, i + 2)}: invalid format character`);
        return { out, status: 1, stop: true };
      }
      i += m[0].length - 1;
      consumed = true;
      const flags = m[1];
      let width = m[2] === undefined ? null : m[2] === '*' ? Number(parseIntArg(next() ?? '0').value) : Number(m[2]);
      let precision = m[3] === undefined ? null : m[3] === '*' ? Number(parseIntArg(next() ?? '0').value) : Number(m[3] || '0');
      let left = flags.includes('-');
      if (width !== null && width < 0) {
        left = true;
        width = -width;
      }
      const zero = flags.includes('0') && !left;
      const conv = m[5];
      const raw = next();
      const arg = raw === null ? '' : raw;
      let text;
      switch (conv) {
        case 'd':
        case 'i': {
          const r = parseIntArg(arg);
          if (!r.ok) {
            io.error('printf', `${arg}: invalid number`);
            status = 1;
          }
          let v = r.value;
          text = (v < 0n ? -v : v).toString();
          if (precision !== null) text = text.padStart(precision, '0');
          text = (v < 0n ? '-' : flags.includes('+') ? '+' : flags.includes(' ') ? ' ' : '') + text;
          text = pad(text, width, left, zero && precision === null);
          break;
        }
        case 'o':
        case 'u':
        case 'x':
        case 'X': {
          const r = parseIntArg(arg);
          if (!r.ok) {
            io.error('printf', `${arg}: invalid number`);
            status = 1;
          }
          let v = BigInt.asUintN(64, r.value);
          text = v.toString(conv === 'o' ? 8 : conv === 'u' ? 10 : 16);
          if (conv === 'X') text = text.toUpperCase();
          if (precision !== null) text = text.padStart(precision, '0');
          if (flags.includes('#') && v !== 0n) {
            if (conv === 'o' && !text.startsWith('0')) text = '0' + text;
            if (conv === 'x') text = '0x' + text;
            if (conv === 'X') text = '0X' + text;
          }
          text = pad(text, width, left, zero && precision === null);
          break;
        }
        case 'e':
        case 'E':
        case 'f':
        case 'F':
        case 'g':
        case 'G':
        case 'a':
        case 'A': {
          const r = parseFloatArg(arg);
          if (!r.ok) {
            io.error('printf', `${arg}: invalid number`);
            status = 1;
          }
          text = formatFloat(conv, r.value, precision, flags.includes('#'));
          if (r.value >= 0 && !text.startsWith('-')) {
            if (flags.includes('+')) text = '+' + text;
            else if (flags.includes(' ')) text = ' ' + text;
          }
          text = pad(text, width, left, zero && Number.isFinite(r.value));
          break;
        }
        case 'c':
          text = padUnits(ctx, (units(ctx, arg) ?? Array.from(arg))[0] ?? '', width, left);
          break;
        case 's':
          text = precision !== null ? (units(ctx, arg) ?? Array.from(arg)).slice(0, precision).join('') : arg;
          text = padUnits(ctx, text, width, left);
          break;
        case 'b': {
          const r = decodeEscapes(arg, '%b');
          text = precision !== null ? r.text.slice(0, precision) : r.text;
          text = pad(text, width, left, false);
          if (r.stop) return { out: out + text, status, stop: true };
          break;
        }
        case 'q':
          text = pad(raw === null ? "''" : bashQuote(arg), width, left, false);
          break;
      }
      out += text;
    }
    if (!consumed || argi >= args.length) break;
  }
  return { out, status, stop: false };
}

function bashQuote(value) {
  if (value === '') return "''";
  if (/^[A-Za-z0-9_@%+=:,./-]+$/.test(value)) return value;
  if (/[\x00-\x1f\x7f]/.test(value)) return shellQuote(value);
  return value.replace(/([^A-Za-z0-9_@%+=:,./-])/g, '\\$1');
}

define('printf', (ctx, argv, io) => {
  let args = argv.slice(1).map(argString);
  let target = null;
  if (args[0] === '-v') {
    target = args[1];
    args = args.slice(2);
    if (!target || !/^[A-Za-z_][A-Za-z0-9_]*(\[.*\])?$/.test(target)) {
      io.error('printf', `\`${target ?? ''}': not a valid identifier`);
      return 2;
    }
  }
  if (args[0] === '--') args = args.slice(1);
  if (args.length === 0) {
    io.err('printf: usage: printf [-v var] format [arguments]\n');
    return 2;
  }
  const r = printfFormat(ctx, args[0], args.slice(1), io);
  if (target) setVar(ctx, target, undefined, r.out);
  else io.out(r.out);
  return r.status;
});
