// Fake state file only. Never touch the running daemon or its clients.
import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { mkdtempSync, readFileSync, renameSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { createInterface } from 'node:readline'
import { runInNewContext } from 'node:vm'

const dir = mkdtempSync(join(tmpdir(), 'gip-test-'))
const file = join(dir, 'state')
const state = Buffer.alloc(432)
state.write('GIPB')
state.writeUInt32LE(1, 4)
state.writeUInt32LE(1, 20)
state.writeUInt16LE(0x1401, 28)
state[30] = 128
state[31] = 255
state.writeInt16LE(-32768, 32)
state.writeInt16LE(32767, 34)
state.writeUInt32LE(1, 20 + 3 * 104)
writeFileSync(file, state)
const child = spawn(process.execPath, ['src/web/bridge.mjs', '--json'], {
    env: { ...process.env, GIPBRIDGE_STATE: file }, stdio: ['ignore', 'pipe', 'inherit']
})
const timeout = setTimeout(() => child.kill(), 5000)
try {
    const lines = createInterface({ input: child.stdout })[Symbol.asyncIterator]()
    const next = async () => JSON.parse((await lines.next()).value)
    const empty = [null, null, null, null]
    assert.deepEqual(await next(), empty)
    function beat() {
        state[8]++
        writeFileSync(file + '.tmp', state)
        renameSync(file + '.tmp', file)
    }
    beat()
    const pads = await next()
    assert.deepEqual(pads[0].axes, [-1, -1, 0, 0])
    assert.deepEqual(pads[0].buttons, [1,0,0,0,0,0,128/255,1,0,0,0,0,1,0,0,0,1])
    assert.ok(pads[3])
    state[16] = 1
    beat()
    const torn = await next()
    assert.equal(torn[0], null)
    assert.ok(torn[3])
    while ((await next())[3]) {} // wait for a stalled daemon
    state[16] = 2
    beat()
    assert.deepEqual(await next(), pads)
    state[4] = 2
    beat()
    assert.deepEqual(await next(), empty)

    let source
    const native = [{ id: 'hardware' }, null, null, null]
    const navigator = { getGamepads: () => native }
    const page = { addEventListener() {} }
    runInNewContext(readFileSync('src/web/gamepad.js', 'utf8'), {
        navigator, document: page, window: page, performance,
        EventSource: class { constructor() { source = this } }
    })
    source.onmessage({ data: JSON.stringify(pads) })
    const output = navigator.getGamepads()
    assert.equal(output[0], native[0])
    assert.equal(output[1].index, 1)
    assert.equal(output[1].buttons[6].pressed, true)
    assert.equal(output[2].mapping, 'standard')
    source.onerror()
    assert.equal(output[1].connected, false)
    assert.equal(navigator.getGamepads()[1], null)
    console.log('web tests passed')
} finally {
    clearTimeout(timeout)
    child.kill()
    rmSync(dir, { recursive: true, force: true })
}
