const fs = require('node:fs');
const b = fs.readFileSync(process.argv[2] || 'work/sumire-stock.dtb');
const be = o => b.readUInt32BE(o);
const magic = 0xd00dfeed;
let off = 0, n = 0;
while (off + 40 <= b.length && be(off) === magic) {
  const total = be(off+4), struct = be(off+8), strings = be(off+12), structSize = be(off+36), stringsSize = be(off+32);
  console.log(`blob ${n}: offset=0x${off.toString(16)} total=0x${total.toString(16)} struct=0x${struct.toString(16)} structSize=0x${structSize.toString(16)} strings=0x${strings.toString(16)} stringsSize=0x${stringsSize.toString(16)}`);
  const st = off + struct, end = st + be(off+36), str = off + strings;
  let p = st, depth = 0, path = [];
  while (p + 4 <= end) {
    const tag = be(p); p += 4;
    if (tag === 1) { const z = b.indexOf(0, p); const name = b.subarray(p,z).toString(); p=st+((z+1-st+3)&~3); path.push(name); console.log(' NODE', '/'+path.filter(Boolean).join('/')); }
    else if (tag === 2) path.pop();
    else if (tag === 3) { const len=be(p), no=be(p+4); p+=8; const val=b.subarray(p,p+len); p=st+((p+len-st+3)&~3); const name=b.subarray(str+no, b.indexOf(0,str+no)).toString(); if (/ldoa22|clearpad@2c/.test(path.join('/'))) console.log('  PROP', '/'+path.filter(Boolean).join('/'), name, `len=${len}`, val.length<=32?val.toString('hex'):val.subarray(0,32).toString('hex')+'...'); }
    else if (tag === 4) {}
    else if (tag === 9) break;
    else { console.log(' BAD TAG', tag, 'at', p-4); break; }
  }
  off += total; n++;
}
console.log('trailing', b.length-off);

