// Polling adapter for games using navigator.getGamepads(). Native pads win
// collisions. Keep a bridge slot's index stable until a collision or unplug.
;(() => {
    const native = navigator.getGamepads?.bind(navigator)
    const slots = new Map()
    let source
    let updated = -Infinity

    function clear() {
        for (const pad of slots.values()) pad.connected = false
        slots.clear()
    }

    function poll() {
        const pads = Array.from(native?.() ?? [null, null, null, null])
        if (performance.now() - updated > 750) clear()
        for (const pad of slots.values()) {
            if (pads[pad.index]) pad.index = -1
            else pads[pad.index] = pad
        }
        for (const pad of slots.values()) {
            if (pad.index >= 0) continue
            const free = pads.findIndex(p => !p)
            pad.index = free < 0 ? pads.length : free
            pads[pad.index] = pad
        }
        return pads
    }

    function start() {
        if (source || document.hidden) return
        source = new EventSource('http://127.0.0.1:26761/pads')
        source.onerror = clear
        source.onmessage = event => {
            updated = performance.now()
            JSON.parse(event.data).forEach((input, i) => {
                let pad = slots.get(i)
                if (!input) {
                    if (pad) pad.connected = false
                    slots.delete(i)
                    return
                }
                if (!pad) {
                    pad = { id: 'GIP Bridge ' + (i + 1), index: -1, mapping: 'standard', connected: true }
                    slots.set(i, pad)
                }
                pad.timestamp = updated
                pad.axes = input.axes
                pad.buttons = input.buttons.map(value => ({
                    value, pressed: value >= 0.5, touched: value > 0
                }))
            })
        }
    }

    function stop() {
        source?.close()
        source = undefined
        clear()
    }

    Object.defineProperty(navigator, 'getGamepads', { configurable: true, value: poll })
    document.addEventListener('visibilitychange', () => document.hidden ? stop() : start())
    window.addEventListener('pagehide', stop)
    window.addEventListener('pageshow', start)
    start()
})()
