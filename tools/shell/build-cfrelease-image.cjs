const fs = require('node:fs')
const crypto = require('node:crypto')
const base = 'outputs/sumire-ios-op2-system.dmg'
const cache = 'outputs/springboard-inspect/dyld_shared_cache_arm64'
const output = 'outputs/sumire-ios-op2-system-cfrelease.dmg'
const offset = 0xdb0d88
const context = Buffer.alloc(256)
const cacheFd = fs.openSync(cache, 'r')
if (fs.readSync(cacheFd, context, 0, context.length, offset - 64) !== context.length) throw Error('Short cache read')
fs.closeSync(cacheFd)
if (context.subarray(64, 68).toString('hex') !== '400300b4' ||
    context.subarray(72, 76).toString('hex') !== 'c0035fd6' ||
    context.subarray(188, 192).toString('hex') !== '200020d4') throw Error('Unexpected reference bytes')
async function build() {
    const hash = crypto.createHash('sha256')
    let tail = Buffer.alloc(0)
    let read = 0
    const matches = []
    for await (const chunk of fs.createReadStream(base, { highWaterMark: 8 * 1024 * 1024 })) {
        hash.update(chunk)
        const block = Buffer.concat([tail, chunk])
        for (let index = block.indexOf(context); index !== -1; index = block.indexOf(context, index + 1)) {
            matches.push(read - tail.length + index + 64)
        }
        read += chunk.length
        tail = block.subarray(block.length - context.length + 1)
    }
    if (read !== 6144 * 1024 * 1024 ||
        hash.digest('hex') !== '64f9fb1beea7e5e06659cf4ef246727a8a5e2cd40ebe2eb1ea4137be6881708e' ||
        matches.length !== 1) throw Error('Unexpected baseline or nonunique match')
    fs.copyFileSync(base, output, fs.constants.COPYFILE_EXCL)
    const fd = fs.openSync(output, 'r+')
    try {
        if (fs.writeSync(fd, Buffer.from('400000b4', 'hex'), 0, 4, matches[0]) !== 4) throw Error('Short write')
        fs.fsyncSync(fd)
    } finally { fs.closeSync(fd) }
    const restored = crypto.createHash('sha256')
    const patched = crypto.createHash('sha256')
    let pos = 0
    for await (const chunk of fs.createReadStream(output, { highWaterMark: 8 * 1024 * 1024 })) {
        patched.update(chunk)
        const index = matches[0] + 1 - pos
        if (index >= 0 && index < chunk.length) {
            if (chunk[index] !== 0) throw Error('Patch byte mismatch')
            chunk[index] = 3
        }
        restored.update(chunk)
        pos += chunk.length
    }
    if (pos !== read || restored.digest('hex') !== '64f9fb1beea7e5e06659cf4ef246727a8a5e2cd40ebe2eb1ea4137be6881708e') throw Error('Unexpected image differences')
    console.log('Image offset: 0x' + matches[0].toString(16))
    console.log('SHA256: ' + patched.digest('hex'))
}
build().catch(error => { console.error(error); process.exitCode = 1 })
