// Read version 1 of include/gipbridge.h. Never write rumble or client_polls.
import { closeSync, constants, fstatSync, openSync, readFileSync, readSync } from 'node:fs'
import { createServer } from 'node:http'

const file = process.env.GIPBRIDGE_STATE || '/tmp/gip-bridge.state'
const header = 16, stride = 104, count = 4
const buffer = Buffer.alloc(header + stride * count)
const before = Buffer.alloc(buffer.length)
const after = Buffer.alloc(buffer.length)
const masks = [0x1000, 0x2000, 0x4000, 0x8000, 256, 512, 0, 0, 32, 16, 64, 128, 1, 2, 4, 8, 1024]

const stable = Array(count).fill(null)
const stableAt = Array(count).fill(-Infinity)
function decode(offset, i) {
    // The pad's sequence must bracket the payload copy. Skip a torn
    // snapshot instead of blocking the other slots on a dead writer.
    const seq = before.readUInt32LE(offset)
    if ((seq & 1) || seq !== after.readUInt32LE(offset))
        return performance.now() - stableAt[i] < 50 ? stable[i] : null
    stableAt[i] = performance.now()
    if (!buffer.readUInt32LE(offset + 4)) return null
    const bits = buffer.readUInt16LE(offset + 12)
    const buttons = masks.map(mask => Number(Boolean(bits & mask)))
    buttons[6] = buffer[offset + 14] / 255
    buttons[7] = buffer[offset + 15] / 255
    const axes = [0, 1, 2, 3].map(axis => {
        const n = buffer.readInt16LE(offset + 16 + 2 * axis)
        return (axis % 2 ? -n : n) / (n < 0 ? 32768 : 32767)
    })
    return { buttons, axes }
}

let heartbeat, lastBeat = -Infinity
function sample() {
    let fd
    try {
        fd = openSync(file, constants.O_RDONLY | constants.O_NOFOLLOW | constants.O_NONBLOCK)
        const stat = fstatSync(fd)
        if (!stat.isFile() || stat.uid !== process.getuid() || stat.size !== buffer.length) return
        if (readSync(fd, before, 0, before.length, 0) !== before.length ||
            readSync(fd, buffer, 0, buffer.length, 0) !== buffer.length ||
            readSync(fd, after, 0, after.length, 0) !== after.length) return
        if (before.readUInt32LE(0) !== 0x42504947 || before.readUInt32LE(4) !== 1) return
        const beat = before.readUInt32LE(8)
        if (heartbeat !== undefined && heartbeat !== beat) lastBeat = performance.now()
        heartbeat = beat
        if (performance.now() - lastBeat >= 750) return empty
        return Array.from({ length: count }, (_, i) => (stable[i] = decode(header + stride * i, i)))
    } catch (err) {
        if (err.code !== 'ENOENT') throw err
    } finally {
        if (fd !== undefined) closeSync(fd)
    }
}

const empty = Array(count).fill(null)
function stream(send) {
    // A daemon may have died while there were no subscribers.
    heartbeat = undefined
    lastBeat = -Infinity
    stable.fill(null)
    let previous, sent = -Infinity
    return setInterval(() => {
        const pads = sample()
        if (!pads || pads === empty) stable.fill(null)
        if (!pads) {
            heartbeat = undefined
            lastBeat = -Infinity
        }
        const line = JSON.stringify(pads || empty)
        if (previous !== line || performance.now() - sent >= 250) {
            if (send(line) === false) return
            previous = line
            sent = performance.now()
        }
    }, 8)
}

const [arg, ...extra] = process.argv.slice(2)
if (arg === '--json' && !extra.length) {
    process.stdout.on('error', err => {
        if (err.code === 'EPIPE') process.exit(0)
        throw err
    })
    stream(line => {
        if (process.stdout.writableNeedDrain) return false
        process.stdout.write(line + '\n')
    })
} else if (!extra.length && /^http:\/\/(localhost|127\.0\.0\.1):[1-9]\d{0,4}$/.test(arg) &&
           new URL(arg).origin === arg) {
    const script = readFileSync(new URL('./gamepad.js', import.meta.url))
    const clients = new Set()
    let timer
    const host = '127.0.0.1:26761'
    createServer((req, res) => {
        if (req.headers.host !== host || req.headers.origin !== arg || req.method !== 'GET') {
            res.writeHead(403).end()
            return
        }
        res.setHeader('Access-Control-Allow-Origin', arg)
        res.setHeader('Cache-Control', 'no-store')
        if (req.url === '/gamepad.js') {
            res.writeHead(200, { 'Content-Type': 'text/javascript' }).end(script)
            return
        }
        if (req.url !== '/pads') {
            res.writeHead(404).end()
            return
        }
        res.writeHead(200, { 'Content-Type': 'text/event-stream' })
        res.write('retry: 1000\n\n')
        clients.add(res)
        res.on('close', () => {
            clients.delete(res)
            if (!clients.size) clearInterval(timer)
        })
        if (clients.size === 1) timer = stream(line => {
            for (const client of clients) {
                if (!client.write('data: ' + line + '\n\n')) client.destroy()
            }
        })
    }).listen(26761, '127.0.0.1', () => console.error('Serving http://' + host + ' for ' + arg))
} else {
    console.error('Usage: node src/web/bridge.mjs --json | http://127.0.0.1:5174')
    process.exitCode = 1
}
