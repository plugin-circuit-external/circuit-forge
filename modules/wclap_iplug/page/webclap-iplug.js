// Page glue for iPlug2 editors (modules/wclap_iplug): loads ui.js, relays protocol frames between it and the host, and gives it
// the mouse, keys, files and frames. The page has <canvas id="canvas" tabindex="0"></canvas> and calls startWebclapIplug().
"use strict"

function startWebclapIplug({onReady, onError} = {}) {
    const canvas = document.getElementById("canvas")
    const pending = []
    let module = null, failed = false, lastIdle = 0

    const fail = error => {
        if (failed) return
        failed = true
        let text = error && (error.stack || error.message) || String(error)
        try { if (module && error instanceof WebAssembly.Exception) text = module.getExceptionMessage(error).join(": ") } catch {}
        console.error("[webclap-ui]", text)
        onError && onError(text)
    }
    const guarded = f => { if (module && !failed) try { return f() } catch (error) { fail(error) } }
    const withBytes = (bytes, f) => {
        const p = module._malloc(bytes.length + 1)
        module.HEAPU8.set(bytes, p)
        module.HEAPU8[p + bytes.length] = 0
        try { return f(p, bytes.length) } finally { module._free(p) }
    }
    const withText = (text, f) => withBytes(new TextEncoder().encode(text), f)

    const receive = buffer => guarded(() => withBytes(new Uint8Array(buffer), (p, n) => module._wclap_iplug_receive(p, n)))
    window.addEventListener("message", event => {
        if (event.source !== window.parent || !(event.data instanceof ArrayBuffer)) return
        module ? receive(event.data) : pending.push(event.data)
    })

    const idle = draw => {
        lastIdle = performance.now()
        guarded(() => module._wclap_iplug_frame(draw))
    }
    const frame = () => {
        idle(true)
        if (!failed) requestAnimationFrame(frame)
    }
    const resized = () => guarded(() => module._wclap_iplug_resized(window.innerWidth, window.innerHeight))
    window.addEventListener("resize", resized)

    // Mouse, pen and touch
    const isMac = /Mac|iP/.test(navigator.platform)
    const isRight = e => e.button === 2 || isMac && e.button === 0 && e.ctrlKey // as on a Mac
    const held = new Map() // pointerId -> 1 left, 2 right
    const mods = e => (e.shiftKey ? 4 : 0) | (e.metaKey || e.ctrlKey ? 8 : 0) | (e.altKey ? 16 : 0)
    const touchOf = e => e.pointerType === "touch" ? e.pointerId + 1 : 0 // 0 is the mouse
    let lastDown = {time: -1e9}
    const pointer = (type, e, button = held.get(e.pointerId) ?? 0) => {
        const r = canvas.getBoundingClientRect()
        guarded(() => module._wclap_iplug_pointer(type, e.clientX - r.left, e.clientY - r.top, mods(e) | button, touchOf(e)))
    }
    canvas.addEventListener("contextmenu", e => e.preventDefault())
    canvas.addEventListener("pointerdown", e => {
        canvas.focus({preventScroll: true})
        if (held.has(e.pointerId) || e.button > 2 || e.button === 1) return
        canvas.setPointerCapture(e.pointerId)
        const button = isRight(e) ? 2 : 1
        held.set(e.pointerId, button)
        const isDouble = button === 1 && e.timeStamp - lastDown.time < 400 && Math.hypot(e.clientX - lastDown.x, e.clientY - lastDown.y) < 5
        lastDown = isDouble || button === 2 ? {time: -1e9} : {time: e.timeStamp, x: e.clientX, y: e.clientY}
        pointer(isDouble ? 3 : 0, e)
    })
    canvas.addEventListener("pointermove", e => pointer(2, e))
    const release = type => e => {
        if (!held.has(e.pointerId) || type === 1 && e.buttons & (held.get(e.pointerId) === 1 && !isMac ? 1 : 0)) return
        const button = held.get(e.pointerId)
        held.delete(e.pointerId)
        pointer(type, e, button)
    }
    canvas.addEventListener("pointerup", release(1))
    canvas.addEventListener("pointercancel", release(6))
    canvas.addEventListener("pointerenter", e => pointer(4, e))
    canvas.addEventListener("pointerleave", e => pointer(5, e))
    canvas.addEventListener("wheel", e => {
        e.preventDefault()
        const r = canvas.getBoundingClientRect(), delta = e.deltaY || e.deltaX // Shift turns the wheel sideways
        const pixels = delta * [1, 100 / 3, 800][e.deltaMode]
        guarded(() => module._wclap_iplug_wheel(e.clientX - r.left, e.clientY - r.top, mods(e), -pixels / 100))
    }, {passive: false})

    // The text that a key types, empty for shortcuts. AltGr is Ctrl and Alt on Windows, Option is Alt on a Mac: what they type is
    // text. Input methods and dead keys that need more than one key are done in "compositionend"
    const typedText = e => {
        const isAltGr = !isMac && e.getModifierState("AltGraph")
        if (e.metaKey || e.ctrlKey && !isAltGr || e.altKey && !isAltGr && !isMac) return ""
        return [...e.key].length === 1 || !/^[A-Z][A-Za-z0-9]+$/.test(e.key) ? e.key : "" // Firefox: "^x" for a dead key that doesn't fit
    }
    const isComposing = e => e.isComposing || e.keyCode === 229 // the input method has this key

    // Keys. What the plugin doesn't use stays the browser's and the host's
    const key = isDown => e => {
        if (document.querySelector("dialog[open]")) return
        // A key that goes up always counts: it may have gone down before Ctrl
        if (isDown && (isComposing(e) || (e.metaKey || e.ctrlKey) && /^[rwtlqnv]$/i.test(e.key))) return
        // iPlug2 takes a text with Ctrl for a shortcut
        const typed = [...typedText(e)], texts = typed.length ? typed : [[...e.key].length === 1 ? e.key : ""], bits = typed.length ? mods(e) & 4 : mods(e)
        for (const text of texts)
            if (guarded(() => withText(text, p => module._wclap_iplug_key(isDown, p, e.keyCode, bits)))) e.preventDefault()
    }
    window.addEventListener("keydown", key(true))
    window.addEventListener("keyup", key(false))
    window.addEventListener("compositionend", e => guarded(() => {
        for (const text of e.data) for (const isDown of [true, false]) withText(text, p => module._wclap_iplug_key(isDown, p, 0, 0))
    }))
    document.addEventListener("paste", e => {
        const text = e.clipboardData && e.clipboardData.getData("text/plain")
        if (text) guarded(() => withText(text, p => module._wclap_iplug_paste(p)))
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

    // Files
    const takeFiles = async (files, dropped, x, y) => {
        const all = await Promise.all([...files].map(async f => [f.name, new Uint8Array(await f.arrayBuffer())]))
        guarded(() => {
            for (const [name, bytes] of all) withText(name, p => withBytes(bytes, (q, n) => module._wclap_iplug_file(p, q, n)))
            module._wclap_iplug_files_done(dropped, x, y)
        })
    }
    const chooseFiles = (extensions, folder) => {
        const input = document.createElement("input")
        input.type = "file"
        input.multiple = true // the plugin's list shows the files of one folder: here those that were chosen
        if (folder) input.webkitdirectory = true
        // Safari greys out files whose extension it has no type for: the plugin refuses what it can't read
        else if (extensions && !/^((?!chrom).)*safari/i.test(navigator.userAgent)) input.accept = extensions.split(" ").map(e => "." + e).join()
        input.style.display = "none"
        document.body.append(input)
        const done = files => { input.remove(); takeFiles(files, false, 0, 0).catch(fail) }
        input.addEventListener("change", () => done(input.files))
        input.addEventListener("cancel", () => done([]))
        input.click()
    }
    window.addEventListener("dragover", e => e.preventDefault())
    window.addEventListener("drop", e => {
        e.preventDefault()
        const r = canvas.getBoundingClientRect()
        if (e.dataTransfer && e.dataTransfer.files.length) takeFiles(e.dataTransfer.files, true, e.clientX - r.left, e.clientY - r.top).catch(fail)
    })

    // Message boxes. A page in another origin's frame has no alert(). Types and answers as in iPlug2 and Windows
    const buttons = {0: [["OK", 1]], 1: [["Cancel", 2], ["OK", 1]], 3: [["Cancel", 2], ["No", 7], ["Yes", 6]], 4: [["No", 7], ["Yes", 6]], 5: [["Cancel", 2], ["Retry", 4]]}
    const showMessage = (text, caption, type) => {
        const dialog = document.createElement("dialog"), title = document.createElement("h1"), body = document.createElement("p"), form = document.createElement("form")
        title.textContent = caption
        body.textContent = text
        form.method = "dialog"
        for (const [label, value] of buttons[type] ?? buttons[0]) {
            const button = document.createElement("button")
            button.textContent = label
            button.value = value
            form.append(button)
        }
        form.lastChild.autofocus = true
        dialog.append(title, body, form)
        dialog.addEventListener("close", () => {
            const result = Number(dialog.returnValue) || (type === 0 ? 1 : type === 4 ? 7 : 2)
            dialog.remove()
            canvas.focus({preventScroll: true})
            guarded(() => module._wclap_iplug_message_closed(result))
        })
        document.body.append(dialog)
        dialog.showModal()
        held.clear()
    }

    // IGraphics can't rebuild its textures. The plugin's state is in the module, so the page starts over
    canvas.addEventListener("webglcontextlost", e => {
        e.preventDefault() // asks for a new context
        failed = true
    })
    canvas.addEventListener("webglcontextrestored", () => location.reload())

    if (!document.createElement("canvas").getContext("webgl")) {
        fail("This editor needs WebGL, which this browser has turned off or doesn't support.")
        return
    }

    createWebclapUI({
        canvas, chooseFiles, showMessage, copyText,
        print: () => {},
        printErr: text => console.log(text),
        toHost: bytes => window.parent.postMessage(bytes.buffer, "*", [bytes.buffer]),
        uiCreated: () => queueMicrotask(() => {
            resized()
            onReady && onReady()
        })
    }).then(m => {
        module = m
        pending.splice(0).forEach(receive)
        guarded(() => module._wclap_iplug_start())
        requestAnimationFrame(frame)
        // Animation frames stop while the page is hidden: messages still need answers then
        setInterval(() => { if (performance.now() - lastIdle > 200) idle(false) }, 100)
    }).catch(fail)
}
