// Page glue for VSTGUI editors (modules/wclap_vst3): loads ui.js and the pictures and fonts in it, relays protocol frames between
// it and the host, and gives it the mouse, keys and frames. The page has <canvas id="canvas" tabindex="0"></canvas> and
// <div id="tooltip" hidden></div>, and calls startWebclapVst3().
"use strict"

function startWebclapVst3({onReady, onError} = {}) {
    const canvas = document.getElementById("canvas"), tip = document.getElementById("tooltip")
    const pending = [], images = new Map(), fonts = []
    let module = null, started = false, failed = false, lastIdle = 0

    const fail = error => {
        if (failed) return
        failed = true
        let text = error && (error.stack || error.message) || String(error)
        try { if (module && error instanceof WebAssembly.Exception) text = module.getExceptionMessage(error).join(": ") } catch {}
        console.error("[webclap-ui]", text)
        onError && onError(text)
    }
    const guarded = f => { if (started && !failed) try { return f() } catch (error) { fail(error) } }
    const withBytes = (bytes, f) => {
        const p = module._malloc(bytes.length + 1)
        module.HEAPU8.set(bytes, p)
        module.HEAPU8[p + bytes.length] = 0
        try { return f(p, bytes.length) } finally { module._free(p) }
    }
    const withText = (text, f) => withBytes(new TextEncoder().encode(text), f)

    const receive = buffer => guarded(() => withBytes(new Uint8Array(buffer), (p, n) => module._wclap_vst3_receive(p, n)))
    window.addEventListener("message", event => {
        if (event.source !== window.parent || !(event.data instanceof ArrayBuffer)) return
        started ? receive(event.data) : pending.push(event.data)
    })

    const resized = () => guarded(() => module._wclap_vst3_resized(window.innerWidth, window.innerHeight, window.devicePixelRatio || 1))
    window.addEventListener("resize", resized)
    const idle = draw => {
        lastIdle = performance.now()
        guarded(() => module._wclap_vst3_frame(draw))
    }
    const frame = () => {
        resized() // does nothing without a change: a window on another screen only changes its density
        idle(true)
        if (!failed) requestAnimationFrame(frame)
    }

    // Mouse, pen and touch: VSTGUI has one pointer
    const isMac = /Mac|iP/.test(navigator.platform)
    const mods = e => (e.shiftKey ? 1 : 0) | (e.altKey ? 2 : 0) | ((isMac ? e.metaKey : e.ctrlKey) ? 4 : 0) | ((isMac ? e.ctrlKey : e.metaKey) ? 8 : 0)
    let held = null, lastDown = {time: -1e9} // held: {id, button: 1 left, 2 right, 4 middle, clicks}
    const pointer = (type, e, buttons = held ? held.button : 0, clicks = 0) => {
        const r = canvas.getBoundingClientRect()
        return guarded(() => module._wclap_vst3_pointer(type, e.clientX - r.left, e.clientY - r.top, buttons, mods(e), clicks))
    }
    canvas.addEventListener("contextmenu", e => e.preventDefault())
    canvas.addEventListener("pointerdown", e => {
        canvas.focus({preventScroll: true})
        if (held || e.button > 2) return
        canvas.setPointerCapture(e.pointerId)
        const button = e.button === 2 || isMac && e.button === 0 && e.ctrlKey ? 2 : e.button === 1 ? 4 : 1 // Control and click, as on a Mac
        const again = e.timeStamp - lastDown.time < 400 && Math.hypot(e.clientX - lastDown.x, e.clientY - lastDown.y) < 5 && button === lastDown.button
        const clicks = again ? lastDown.clicks + 1 : 1
        lastDown = {time: e.timeStamp, x: e.clientX, y: e.clientY, button, clicks}
        held = {id: e.pointerId, button, clicks}
        pointer(0, e, button, clicks)
        if (button === 4) e.preventDefault() // no scrolling mode
    })
    canvas.addEventListener("pointermove", e => { if (!held || held.id === e.pointerId) pointer(2, e) })
    const release = type => e => {
        if (!held || held.id !== e.pointerId) return
        const {clicks} = held
        held = null
        pointer(type, e, 0, clicks)
    }
    canvas.addEventListener("pointerup", release(1))
    canvas.addEventListener("pointercancel", release(4))
    canvas.addEventListener("lostpointercapture", release(4))
    canvas.addEventListener("pointerleave", e => { if (!held) pointer(3, e) })
    canvas.addEventListener("wheel", e => {
        e.preventDefault()
        const r = canvas.getBoundingClientRect(), unit = [1, 100 / 3, 800][e.deltaMode] / -100
        const sideways = e.shiftKey && !e.deltaY // Shift turns the wheel
        guarded(() => module._wclap_vst3_wheel(e.clientX - r.left, e.clientY - r.top, sideways ? 0 : e.deltaX * unit, (sideways ? e.deltaX : e.deltaY) * unit, mods(e)))
    }, {passive: false})
    window.addEventListener("focus", () => guarded(() => module._wclap_vst3_focus(true)))
    window.addEventListener("blur", () => guarded(() => module._wclap_vst3_focus(false)))

    // The text that a key types, empty for shortcuts. AltGr is Ctrl and Alt on Windows, Option is Alt on a Mac: what they type is
    // text. Input methods and dead keys that need more than one key are done in "compositionend"
    const typedText = e => {
        const isAltGr = !isMac && e.getModifierState("AltGraph")
        if (e.metaKey || e.ctrlKey && !isAltGr || e.altKey && !isAltGr && !isMac) return ""
        return [...e.key].length === 1 || !/^[A-Z][A-Za-z0-9]+$/.test(e.key) ? e.key : "" // Firefox: "^x" for a dead key that doesn't fit
    }
    const isComposing = e => e.isComposing || e.keyCode === 229 // the input method has this key

    // Keys, as VSTGUI's VirtualKey. What the plugin doesn't use stays the browser's and the host's
    const keys = {Backspace: 1, Tab: 2, Clear: 3, Enter: 4, Pause: 5, Escape: 6, " ": 7, End: 9, Home: 10, ArrowLeft: 11, ArrowUp: 12, ArrowRight: 13,
        ArrowDown: 14, PageUp: 15, PageDown: 16, PrintScreen: 18, Insert: 21, Delete: 22, Help: 23, NumLock: 52, ScrollLock: 53, Shift: 54, Control: 55, Alt: 56}
    for (let i = 1; i <= 12; ++i) keys["F" + i] = 39 + i
    const key = isDown => e => {
        // v comes as paste. A key that goes up always counts: it may have gone down before Ctrl
        if (isDown && (isComposing(e) || (e.metaKey || e.ctrlKey) && /^[rwtlqnv]$/i.test(e.key))) return
        // VSTGUI takes a text with Ctrl for a shortcut
        const typed = [...typedText(e)], texts = typed.length ? typed : [[...e.key].length === 1 ? e.key : ""], bits = typed.length ? mods(e) & 1 : mods(e)
        const virtual = e.code === "NumpadEnter" ? 19 : keys[e.key] ?? 0
        for (const text of texts)
            if (guarded(() => withText(text, p => module._wclap_vst3_key(isDown, p, virtual, bits, e.repeat)))) e.preventDefault()
    }
    window.addEventListener("keydown", key(true))
    window.addEventListener("keyup", key(false))
    window.addEventListener("compositionend", e => guarded(() => {
        for (const text of e.data) for (const isDown of [true, false]) withText(text, p => module._wclap_vst3_key(isDown, p, 0, 0, false))
    }))
    document.addEventListener("paste", e => {
        const text = e.clipboardData && e.clipboardData.getData("text/plain")
        if (text) guarded(() => {
            withText(text, p => module._wclap_vst3_pasted(p))
            withText("v", p => module._wclap_vst3_key(true, p, 0, 4, false))
        })
    })

    // A frame may lack the permission to write to the clipboard, but may still answer a copy command
    const copyText = text => {
        const byCommand = () => {
            const answer = e => {
                e.preventDefault()
                e.clipboardData.setData("text/plain", text)
            }
            document.addEventListener("copy", answer)
            document.execCommand("copy")
            document.removeEventListener("copy", answer)
        }
        navigator.clipboard ? navigator.clipboard.writeText(text).catch(byCommand) : byCommand()
    }

    // Pictures and fonts are ready before the plugin asks for them
    const decodeImage = bytes => createImageBitmap(new Blob([bytes]), {colorSpaceConversion: "none"})
    const nameOf = bytes => { // the family (1) and style (2) in a font's name table
        const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength), names = {}
        for (let i = 0; i < view.getUint16(4); ++i) {
            const entry = 12 + 16 * i
            if (view.getUint32(entry) !== 0x6e616d65) continue
            const table = view.getUint32(entry + 8), texts = table + view.getUint16(table + 4)
            for (let n = 0; n < view.getUint16(table + 2); ++n) {
                const record = table + 6 + 12 * n, platform = view.getUint16(record), id = view.getUint16(record + 6)
                if (id !== 1 && id !== 2 || names[id] && view.getUint16(record + 4) !== 0x409) continue
                const at = texts + view.getUint16(record + 10), text = bytes.slice(at, at + view.getUint16(record + 8))
                names[id] = new TextDecoder(platform === 1 ? "macintosh" : "utf-16be").decode(text)
            }
        }
        return {family: names[1], style: names[2] || ""}
    }
    const loadResources = async () => {
        const folder = "/resources"
        if (!module.FS.analyzePath(folder).exists) return
        await Promise.all(module.FS.readdir(folder).map(async name => {
            const bytes = () => module.FS.readFile(folder + "/" + name).slice()
            try {
                if (/\.(png|jpe?g|gif|bmp|webp)$/i.test(name)) images.set(name, await decodeImage(bytes()))
                else if (/\.(ttf|otf)$/i.test(name)) {
                    const data = bytes(), {family, style} = nameOf(data)
                    document.fonts.add(await new FontFace(family, data, {weight: /bold/i.test(style) ? "bold" : "normal", style: /italic|oblique/i.test(style) ? "italic" : "normal"}).load())
                    if (!fonts.includes(family)) fonts.push(family)
                }
            } catch (error) { throw new Error(`${name}: ${error.message}`) }
        }))
    }

    if (!canvas.getContext("2d")) {
        fail("The browser gives this editor no canvas.")
        return
    }

    createWebclapUI({
        canvas, images, fonts, decodeImage,
        print: () => {},
        printErr: text => console.log(text),
        toHost: bytes => window.parent.postMessage(bytes.buffer, "*", [bytes.buffer]),
        sized: (width, height, density) => { // setting a size clears the canvas, the plugin draws all of it again
            canvas.width = Math.max(1, Math.round(width * density))
            canvas.height = Math.max(1, Math.round(height * density))
            canvas.style.width = canvas.width / density + "px"
            canvas.style.height = canvas.height / density + "px"
        },
        tooltip: (text, x, y, width, height) => {
            tip.hidden = !text
            if (!text) return
            const r = canvas.getBoundingClientRect(), scale = module._wclap_vst3_scale()
            tip.textContent = text
            const below = r.top + (y + height) * scale + 4
            tip.style.left = Math.max(0, Math.min(r.left + x * scale, window.innerWidth - tip.offsetWidth)) + "px"
            tip.style.top = (below + tip.offsetHeight <= window.innerHeight ? below : Math.max(0, r.top + y * scale - tip.offsetHeight - 4)) + "px"
        },
        copy: copyText,
        uiCreated: () => queueMicrotask(() => {
            idle(true) // the first picture is there when the page says so
            onReady && onReady()
        })
    }).then(async m => {
        module = m
        await loadResources()
        started = true
        resized()
        guarded(() => module._wclap_vst3_start())
        pending.splice(0).forEach(receive)
        requestAnimationFrame(frame)
        // Animation frames stop while the page is hidden: messages still need answers then
        setInterval(() => { if (performance.now() - lastIdle > 200) idle(false) }, 100)
    }).catch(fail)
}
