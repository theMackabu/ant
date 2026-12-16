const cases = [
  ["(?:(a)|b)+","","ab",[[0,"ab",null,0,0],"[ab]",["",null,""],0]],
  ["(a)|b","g","ab",[[0,"a","a",0,0],"[a][b]",["","a","",null,""],0]],
  ["(z)((a+)?(b+)?(c))*","","zaacbbbcac",[[0,"zaacbbbcac","z","ac","a",null,"c",0,0],"[zaacbbbcac]",["","z","ac","a",null],0]],
  ["(a*)*","","b",[[0,"",null,0,0],"[]b",["b"],0]],
  ["(a*)+","","aab",[[0,"aa","aa",0,0],"[aa]b",["","aa","b"],0]],
  ["()?","","abc",[[0,"",null,0,0],"[]abc",["a",null,"b",null,"c"],0]],
  ["abc()?","","abc",[[0,"abc",null,0,0],"[abc]",["",null,""],0]],
  ["(?:a?b??)*","","ab",[[0,"ab",0,0],"[ab]",["",""],0]],
  ["(?:a*?)*b","","aab",[[0,"aab",0,0],"[aab]",["",""],0]],
  ["(a|ab)(c|bcd)(d*)","","abcd",[[0,"abcd","a","bcd","",0,0],"[abcd]",["","a","bcd","",""],0]],
  ["(?=(a+))a*b\\1","","baaabac",[[3,"aba","a",0,0],"baa[aba]c",["baa","a","c"],3]],
  ["(?!(a))\\1b","","ab",[[1,"b",null,0,0],"a[b]",["a",null,""],1]],
  ["(.*?)a(?!(a+)b\\2c)\\2(.*)","","baaabaac",[[0,"baaabaac","ba",null,"abaac",0,0],"[baaabaac]",["","ba",null,"abaac",""],0]],
  ["(?<=(\\d+)(\\d+))$","","1053",[[4,"","1","053",0,0],"1053[]",["1053"],4]],
  ["(?<=\\1(a))b","","aab",[[2,"b","a",0,0],"aa[b]",["aa","a",""],2]],
  ["(?<=(a)\\1)b","","aab",[[2,"b","a",0,0],"aa[b]",["aa","a",""],2]],
  ["(?<=([abc])d)e","","ade bde",[[2,"e","a",0,0],"ad[e] bde",["ad","a"," bd","b",""],2]],
  ["(?<=(\\w)+)f","","abcdef",[[5,"f","a",0,0],"abcde[f]",["abcde","a",""],5]],
  ["(?<=a(?=([^a]{2})d)\\w{3})\\w\\w","","abcdef",[[4,"ef","bc",0,0],"abcd[ef]",["abcd","bc",""],4]],
  ["(?<=^(\\w+))def","","abcdefdef",[[3,"def","abc",0,0],"abc[def]def",["abc","abc","","abcdef",""],3]],
  ["(?<!abc)\\w\\w\\w","","abcdef",[[0,"abc",0,0],"[abc]def",["","def"],0]],
  ["(?<=a.*)b","","a x b",[[4,"b",0,0],"a x [b]",["a x ",""],4]],
  ["(?<=x(?<y>a)|(?<y>b))c","","bc",[[1,"c",null,"b",[["y","b"]],0],"b[c]",["b",null,"b",""],1]],
  ["(?<a>x)|(?<a>y)","","y",[[0,"y",null,"y",[["a","y"]],0],"[y]",["",null,"y",""],0]],
  ["(?:(?<a>x)|(?<a>y))\\k<a>","","yy",[[0,"yy",null,"y",[["a","y"]],0],"[yy]",["",null,"y",""],0]],
  ["\\b\\w+\\b","g","foo bar",[[0,"foo",0,0],"[foo] [bar]",[""," ",""],0]],
  ["a{2,3}?","","aaaa",[[0,"aa",0,0],"[aa]aa",["","",""],0]],
  ["(a)\\1{2}","","aaaa",[[0,"aaa","a",0,0],"[aaa]a",["","a","a"],0]],
  ["[^]","","\n",[[0,"\n",0,0],"[\n]",["",""],0]],
  ["[]","","a",[null,"a",["a"],-1]],
  ["\\u{1F600}","u","😀",[[0,"😀",0,0],"[😀]",["",""],0]],
  ["^.$","u","😀",[[0,"😀",0,0],"[😀]",["",""],0]],
  ["^.$","","😀",[null,"😀",["😀"],-1]],
  ["\\p{Lu}","u","aÉ",[[1,"É",0,0],"a[É]",["a",""],1]],
  ["\\p{Script=Greek}+","u","abc αβγ",[[4,"αβγ",0,0],"abc [αβγ]",["abc ",""],4]],
  ["[\\p{L}--[a-z]]+","v","abcDEF",[[3,"DEF",0,0],"abc[DEF]",["abc",""],3]],
  ["[\\q{abc|d}x]","v","zabc",[[1,"abc",0,0],"z[abc]",["z",""],1]],
  ["(?i:a)b","","Ab",[[0,"Ab",0,0],"[Ab]",["",""],0]],
  ["a.c","s","a\nc",[[0,"a\nc",0,0],"[a\nc]",["",""],0]],
  ["^b","m","a\nb",[[2,"b",0,0],"a\n[b]",["a\n",""],2]],
  ["K","iu","K",[[0,"K",0,0],"[K]",["",""],0]],
  ["ſ","i","S",[null,"S",["S"],-1]],
  ["ſ","iu","S",[[0,"S",0,0],"[S]",["",""],0]],
  ["\\w","iu","ſ",[[0,"ſ",0,0],"[ſ]",["",""],0]],
  ["[^\\W]","iu","K",[[0,"K",0,0],"[K]",["",""],0]],
  ["(?<year>\\d{4})-(?<m>\\d\\d)","","on 2024-05-01",[[3,"2024-05","2024","05",[["year","2024"],
  ["m","05"]],0],"on [2024-05]-01",["on ","2024","05","-01"],3]],
  ["x*","g","axb",[[0,"",0,0],"[]a[x][]b[]",["a","b"],0]],
  ["(?=a)*a","","a",[[0,"a",0,0],"[a]",["",""],0]],
  ["(?=(a))?b","","ab",[[1,"b",null,0,0],"a[b]",["a",null,""],1]],
  ["\\1(a)","","aa",[[0,"a","a",0,0],"[a]a",["","a","","a",""],0]],
  ["(a)\\2(b)","","ab",[[0,"ab","a","b",0,0],"[ab]",["","a","b",""],0]],
  ["a|ab","","abc",[[0,"a",0,0],"[a]bc",["","bc"],0]],
  ["((a)|(ab))((c)|(bc))","","abc",[[0,"abc","a","a",null,"bc",null,"bc",0,0],"[abc]",["","a","a",null,"bc"],0]],
  ["(aa|aabaac|ba|b|c)*","","aabaac",[[0,"aaba","ba",0,0],"[aaba]ac",["","ba","a","c",""],0]],
  ["(a[a-z]{2,4})","","abcdefghi",[[0,"abcde","abcde",0,0],"[abcde]fghi",["","abcde","fghi"],0]],
  ["(a[a-z]{2,4}?)","","abcdefghi",[[0,"abc","abc",0,0],"[abc]defghi",["","abc","defghi"],0]],
  ["(\\d{1,2})\\1","","0000",[[0,"0000","00",0,0],"[0000]",["","00",""],0]],
  ["^(?:(\\d+)\\.)*(\\d+)$","","1.22.333",[[0,"1.22.333","22","333",0,0],"[1.22.333]",["","22","333",""],0]],
  ["(?=😀)*a","","a",[[0,"a",0,0],"[a]",["",""],0]],
  ["(?=[^a]+😀?)*\\s?","","a",[[0,"",0,0],"[]a",["a"],0]],
  ["(?:(a)|b)+\\1?","","aba",[[0,"aba","a",0,0],"[aba]",["","a",""],0]],
  ["(?:(a)?b)+","","abb",[[0,"abb",null,0,0],"[abb]",["",null,""],0]],
  ["(a*)?","","b",[[0,"",null,0,0],"[]b",["b"],0]],
  ["(?:a?b??)?","","b",[[0,"b",0,0],"[b]",["",""],0]],
  ["((((((((((A))))))))))\\1\\2\\3\\4\\5\\6\\7\\8\\9\\10","","AAAAAAAAAAA",[[0,"AAAAAAAAAAA","A","A","A","A","A","A","A","A","A","A",0,0],"[AAAAAAAAAAA]",["","A","A","A","A"],0]],
  ["[\\c_]+","","\u001f\\c_",[[0,"\u001f",0,0],"[\u001f]\\c_",["","\\c_"],0]],
  ["[\\c1]","","\u0011",[[0,"\u0011",0,0],"[\u0011]",["",""],0]],
  ["(?<=(?<a>\\w){3})f","","abcdef",[[5,"f","c",[["a","c"]],0],"abcde[f]",["abcde","c",""],5]],
  ["(?<=\\b\\w+)c","","abc",[[2,"c",0,0],"ab[c]",["ab",""],2]],
  ["(?<=a|bc$)x?","","bc",[[2,"",0,0],"bc[]",["bc"],2]],
  ["(?<!(a)b)c","","xc",[[1,"c",null,0,0],"x[c]",["x",null,""],1]],
  ["(?:(?<x>a)|(?<y>a)(?<x>b))(?:(?<z>c)|(?<z>d))","d","abc",[[0,"abc",null,"a","b","c",null,[["x","b"],
  ["y","a"],
  ["z","c"]],[[[0,3],null,[0,1],[1,2],[2,3],null],[["x",[1,2]],
  ["y",[0,1]],
  ["z",[2,3]]]]],"[abc]",["",null,"a","b","c"],0]],
  ["(?<x>a)|(?<x>b)","g","ab",[[0,"a","a",null,[["x","a"]],0],"[a][b]",["","a",null,"",null],0]],
  ["\\P{Lu}","iu","A",[[0,"A",0,0],"[A]",["",""],0]],
  ["[^\\P{Lu}]","iu","a",[null,"a",["a"],-1]],
  ["(?i:\\P{Lu})","u","A",[[0,"A",0,0],"[A]",["",""],0]],
  ["\\p{Lu}","iu","a",[[0,"a",0,0],"[a]",["",""],0]],
  ["^\\p{General_Category=Control}+$","u","\u0000",[[0,"\u0000",0,0],"[\u0000]",["",""],0]],
  ["^\\p{gc=Lu}+$","u","AB",[[0,"AB",0,0],"[AB]",["",""],0]],
  ["^\\p{Script=Garay}+$","u","𐵀",[[0,"𐵀",0,0],"[𐵀]",["",""],0]],
  ["^\\P{Script=Garay}+$","u","𐵦",[[0,"𐵦",0,0],"[𐵦]",["",""],0]],
  ["^\\p{Script_Extensions=Garay}+$","u","،",[[0,"،",0,0],"[،]",["",""],0]],
  ["^\\p{Bidi_Mirrored}+$","u","⅀",[[0,"⅀",0,0],"[⅀]",["",""],0]],
  ["^\\p{Assigned}+$","u","Ό",[[0,"Ό",0,0],"[Ό]",["",""],0]],
  ["^\\p{RGI_Emoji_Flag_Sequence}+$","v","🇦🇨",[[0,"🇦🇨",0,0],"[🇦🇨]",["",""],0]],
  ["^[\\q{abc|d}x]$","v","abc",[[0,"abc",0,0],"[abc]",["",""],0]],
  ["^[\\d--\\q{0|2|4|9️⃣}]+$","v","9",[[0,"9",0,0],"[9]",["",""],0]],
  ["^\\p{Emoji_Keycap_Sequence}$","v","#️⃣",[[0,"#️⃣",0,0],"[#️⃣]",["",""],0]],
  ["(a)(?<=\\1)b","","ab",[[0,"ab","a",0,0],"[ab]",["","a",""],0]],
  ["(?<=([abc])d)e","g","ade bde",[[2,"e","a",0,0],"ad[e] bd[e]",["ad","a"," bd","b",""],2]],
  ["é(?<=(.))","u","é",[[0,"é","é",0,0],"[é]",["","é",""],0]],
  ["(?<=(😀))a","u","😀a",[[2,"a","😀",0,0],"😀[a]",["😀","😀",""],2]],
  ["(?<=(😀))a","","😀a",[[2,"a","😀",0,0],"😀[a]",["😀","😀",""],2]],
  ["(.)(?<=(\\1\\1))","","aa",[[1,"a","a","aa",0,0],"a[a]",["a","a","aa",""],1]]
];

const run = (src, flags, s) => {
  const re = new RegExp(src, flags), out = [];
  const m = re.exec(s);
  out.push(m ? [m.index, ...Array.from(m, v => (v === undefined ? null : v)), m.groups ? Object.entries(m.groups) : 0, m.indices ? [Array.from(m.indices), m.indices.groups ? Object.entries(m.indices.groups) : 0] : 0] : null);
  re.lastIndex = 0;
  out.push(s.replace(re, '[$&]'), s.split(re, 5), s.search(re));
  return out;
};

let checks = 0;
for (const [src, flags, s, expected] of cases) {
  const actual = JSON.stringify(run(src, flags, s));
  if (actual !== JSON.stringify(expected)) throw new Error(`/${src}/${flags} on ${JSON.stringify(s)}: expected ${JSON.stringify(expected)}, got ${actual}`);
  checks++;
}

const groups = Object.getOwnPropertyDescriptor(/(?<a>.)/.exec('b'), 'groups');
if (!groups.writable || !groups.enumerable || !groups.configurable || groups.value.a !== 'b') throw new Error('groups must be a data property');

const throwsTypeError = fn => { try { fn(); } catch (error) { return error instanceof TypeError; } return false; };
if (!throwsTypeError(() => { RegExp.prototype.exec(''); })) throw new Error('exec on a non-RegExp receiver must throw');
if (!throwsTypeError(() => RegExp.prototype.test(''))) throw new Error('test on a non-RegExp receiver must throw');

const looping = /a/g;
let calls = 0;
looping.exec = () => (calls++ < 3 ? { get 0() { return ''; }, index: 0 } : null);
if (JSON.stringify('aaa'.match(looping)) !== '["","",""]') throw new Error('match must read custom exec results through properties');

console.log(`regexp exact semantics ok (${checks} patterns)`);
