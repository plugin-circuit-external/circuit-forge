// Page glue for the editors of Rust plugins (modules/wclap_nih): loads ui.js, relays protocol frames between it and the host, passes
// the browser's input on and draws. The page has:
//
//     <canvas id="canvas" tabindex="0"></canvas>
//     startWebclapNih()
"use strict"

function startWebclapNih({onReady, onError} = {}) {
    const canvas = document.getElementById("canvas")
    const isMac = /Mac|iPhone|iPad/.test(navigator.platform + navigator.userAgent)
    const pending = []
    let module = null, failed = false, ready = false, lastIdle = 0, question = null

    const fail = error => {
        if (failed) return
        failed = true
        const text = error && (error.stack || error.message) || String(error)
        console.error("[webclap-ui]", text)
        onError && onError(text)
    }
    const guarded = f => { if (!failed) try { return f() } catch (error) { fail(error) } }

    // Calls a function that takes strings
    const withStrings = (strings, f) => {
        const pointers = strings.map(s => module.stringToNewUTF8(s))
        try { return f(...pointers) } finally { pointers.forEach(p => module._free(p)) }
    }

    const receive = buffer => guarded(() => {
        const bytes = new Uint8Array(buffer), p = module._malloc(bytes.length)
        module.HEAPU8.set(bytes, p)
        module._wclap_nih_from_module(p, bytes.length)
        module._free(p)
    })
    window.addEventListener("message", event => {
        if (event.source !== window.parent || !(event.data instanceof ArrayBuffer)) return
        module ? receive(event.data) : pending.push(event.data)
    })

    //-- Size ---------------------------------------------------------------------------------------------------------
    let size = "", wanted = null
    // Exact device pixels where the browser tells them: rounding would blur the picture at zoom levels such as 110 %
    const fallbackSize = () => [Math.round(canvas.clientWidth * devicePixelRatio), Math.round(canvas.clientHeight * devicePixelRatio)]
    const updateSize = () => {
        const estimate = fallbackSize()
        // The observer comes a little later than a new devicePixelRatio, and Chromium's emulated displays tell it points
        const isExact = wanted && wanted.every((n, i) => Math.abs(n - estimate[i]) <= devicePixelRatio + 1)
        const [width, height] = isExact ? wanted : estimate
        const now = [width, height, devicePixelRatio].join()
        if (now === size || !width || !height) return
        size = now
        canvas.width = width
        canvas.height = height
        module._baseview_web_resized(width, height, devicePixelRatio)
    }
    const observer = new ResizeObserver(entries => {
        const box = entries[0].devicePixelContentBoxSize
        wanted = box ? [box[0].inlineSize, box[0].blockSize] : null
    })
    try { observer.observe(canvas, {box: "device-pixel-content-box"}) } catch { observer.observe(canvas) }

    //-- Pictures -----------------------------------------------------------------------------------------------------
    const idle = () => {
        lastIdle = performance.now()
        guarded(() => {
            if (ready) updateSize()
            module._wclap_nih_idle()
        })
    }
    const frame = () => {
        idle()
        if (!failed) requestAnimationFrame(frame)
    }

    //-- Input --------------------------------------------------------------------------------------------------------
    // The Rust code takes the web for a Unix, where Ctrl does what Command does on a Mac
    const modifiers = e => e.shiftKey | (e.ctrlKey || isMac && e.metaKey) << 1 | e.altKey << 2 | (!isMac && e.metaKey) << 3
    const MODIFIERS = [["ShiftLeft", "Shift"], ["ControlLeft", "Control"], ["AltLeft", "Alt"], ["MetaLeft", "Meta"]]
    let sentModifiers = 0
    const sendKey = (code, name, isDown, isRepeat, bits) =>
        withStrings([code, name], (c, n) => module._baseview_web_key(c, n, isDown, isRepeat, bits))
    // VIZIA looks at events when it draws, with the modifiers and the captured control of that moment. Two clicks or keys can
    // come within one picture
    const settle = () => module._baseview_web_frame()
    // VIZIA goes by the modifiers' own keys. Their events get lost when the focus changes and with some shortcuts, so they come
    // from the state in all other events
    const updateModifiers = bits => {
        if (bits === sentModifiers) return
        settle()
        MODIFIERS.forEach(([code, name], i) => {
            if ((bits ^ sentModifiers) & 1 << i) sendKey(code, name, bits >> i & 1, 0, bits)
        })
        sentModifiers = bits
    }
    const input = f => { if (ready) guarded(() => { module._wclap_nih_user_input(); f() }) }
    const moved = e => {
        const box = canvas.getBoundingClientRect()
        updateModifiers(modifiers(e))
        module._baseview_web_mouse_moved(e.clientX - box.left, e.clientY - box.top, modifiers(e))
    }
    let buttons = 0
    const releaseAll = e => {
        for (let button = 0; button < 5; ++button)
            if (buttons & 1 << button) module._baseview_web_mouse_button(button, 0, modifiers(e))
        buttons = 0
    }

    canvas.addEventListener("contextmenu", e => e.preventDefault())
    canvas.addEventListener("pointerdown", e => {
        e.preventDefault()
        canvas.focus({preventScroll: true})
        canvas.setPointerCapture(e.pointerId) // a drag goes on outside of the page
        if (!e.isPrimary) return
        input(() => {
            settle()
            moved(e)
            buttons |= 1 << e.button
            module._baseview_web_mouse_button(e.button, 1, modifiers(e))
        })
    })
    canvas.addEventListener("pointermove", e => {
        if (!ready || !e.isPrimary) return
        guarded(() => {
            // VIZIA takes a pointer that a drag led past the edge for gone, and the browser tells of no return when it was the
            // window that grew
            if (buttons === 0) module._baseview_web_mouse_inside(1)
            // A second button while the first is held comes as a movement
            for (let button = 0; button < 3; ++button) {
                const bit = 1 << button, isDown = !!(e.buttons & [1, 4, 2][button])
                if (!!(buttons & bit) === isDown || buttons === 0) continue
                moved(e)
                buttons ^= bit
                module._baseview_web_mouse_button(button, isDown, modifiers(e))
            }
            moved(e)
        })
    })
    canvas.addEventListener("pointerup", e => {
        if (e.isPrimary) input(() => { settle(); moved(e); releaseAll(e) })
    })
    canvas.addEventListener("pointercancel", e => { if (e.isPrimary && ready) guarded(() => releaseAll(e)) })
    canvas.addEventListener("pointerenter", () => { if (ready) guarded(() => module._baseview_web_mouse_inside(1)) })
    canvas.addEventListener("pointerleave", () => { if (ready) guarded(() => module._baseview_web_mouse_inside(0)) })
    canvas.addEventListener("wheel", e => {
        e.preventDefault()
        // To lines: a notch of a mouse wheel is about 100 pixels, or 3 lines in Firefox
        const unit = e.deltaMode === 1 ? 3 : e.deltaMode === 2 ? 1 : 100
        input(() => {
            moved(e)
            module._baseview_web_wheel(-e.deltaX / unit, -e.deltaY / unit, modifiers(e))
        })
    }, {passive: false})

    // The text that a key types, empty for shortcuts. AltGr is Ctrl and Alt on Windows, Option is Alt on a Mac: what they type is
    // text. Input methods and dead keys that need more than one key are done in "compositionend"
    const typedText = e => {
        const isAltGr = !isMac && e.getModifierState("AltGraph")
        if (e.metaKey || e.ctrlKey && !isAltGr || e.altKey && !isAltGr && !isMac) return ""
        return [...e.key].length === 1 || !/^[A-Z][A-Za-z0-9]+$/.test(e.key) ? e.key : "" // Firefox: "^x" for a dead key that doesn't fit
    }
    const isComposing = e => e.isComposing || e.keyCode === 229 // the input method has this key
    const key = (e, isDown) => {
        // The browser keeps its own shortcuts, for v see "paste". A key that goes up always counts: it may have gone down before Ctrl
        if (isDown && (isComposing(e) || e.key === "F5" || e.key === "F12" || (e.metaKey || e.ctrlKey) && /^[rwtlqnv]$/i.test(e.key))) return
        if (/^(Tab|Backspace| |Arrow.*|Page.*|Home|End|'|\/)$/.test(e.key) || (e.metaKey || e.ctrlKey) && /^[acxyz]$/i.test(e.key))
            e.preventDefault() // would scroll, leave the page or select all of it
        input(() => {
            // VIZIA and egui take a text with Ctrl for a shortcut
            const typed = [...typedText(e)], bits = typed.length ? modifiers(e) & 1 : modifiers(e)
            updateModifiers(bits)
            if (/^(Shift|Control|Alt|Meta)$/.test(e.key)) return
            for (const name of typed.length ? typed : [e.key]) sendKey(e.code, name, isDown, e.repeat, bits)
        })
    }
    window.addEventListener("compositionend", e => {
        if (question) return
        input(() => {
            updateModifiers(0)
            for (const text of e.data) for (const isDown of [1, 0]) sendKey("", text, isDown, 0, 0)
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
    // The text comes with this event only, after the key
    document.addEventListener("paste", e => {
        if (question) return
        e.preventDefault()
        input(() => {
            const before = sentModifiers
            withStrings([e.clipboardData.getData("text/plain")], text => module._vizia_web_paste(text))
            updateModifiers(2)
            sendKey("KeyV", "v", 1, 0, 2)
            sendKey("KeyV", "v", 0, 0, 2)
            updateModifiers(before)
        })
    })
    canvas.addEventListener("keydown", e => key(e, 1))
    canvas.addEventListener("keyup", e => key(e, 0))
    canvas.addEventListener("blur", () => { if (ready) guarded(() => updateModifiers(0)) })
    canvas.addEventListener("focus", () => { if (ready) guarded(() => module._baseview_web_focus(1)) })

    //-- What the editor asks for -------------------------------------------------------------------------------------
    // A line of text. In place of a "save as" dialog, too: files of the plugin are in its own folder, so there is only a name
    const askName = (title, initial, action) => {
        question && question.remove()
        const dialog = question = document.createElement("form")
        dialog.className = "webclap-dialog"
        dialog.innerHTML = `<div><label></label><input type="text" spellcheck="false" autocomplete="off" maxlength="200">
            <p role="status"></p><button type="button">Cancel</button><button type="submit"></button></div>`
        const text = dialog.querySelector("input"), note = dialog.querySelector("p"), [cancel, save] = dialog.querySelectorAll("button")
        text.id = "webclap-name"
        dialog.querySelector("label").htmlFor = text.id
        dialog.querySelector("label").textContent = title
        text.value = initial
        const check = () => {
            const result = guarded(() => withStrings([text.value], p => module._wclap_nih_check_name(p)))
            save.disabled = result === 2
            save.textContent = result === 1 ? "Replace" : action
            note.textContent = result === 1 ? "This name is taken." :
                result === 2 && text.value.trim() ? "Names can't be this long, start or end with a dot or contain < > : \" / \\ | ? *" : ""
            return result
        }
        const close = name => {
            if (question !== dialog) return
            question = null
            dialog.remove()
            canvas.focus({preventScroll: true})
            input(() => name === null ? module._wclap_nih_answer_name(0) : withStrings([name], p => module._wclap_nih_answer_name(p)))
        }
        text.addEventListener("input", check)
        cancel.addEventListener("click", () => close(null))
        dialog.addEventListener("keydown", e => { if (e.key === "Escape") close(null) })
        dialog.addEventListener("submit", e => {
            e.preventDefault()
            if (check() !== 2) close(text.value)
        })
        document.body.append(dialog)
        check()
        text.focus()
        text.select()
    }
    const pickFiles = (types, several) => {
        const input = document.createElement("input")
        input.type = "file"
        input.accept = types
        input.multiple = several
        // A name of null: these were all
        const done = files => guarded(() => {
            module._wclap_nih_user_input()
            for (const {name, bytes} of files) {
                const p = module._malloc(bytes.length || 1)
                module.HEAPU8.set(bytes, p)
                withStrings([name], n => module._wclap_nih_picked_file(n, p, bytes.length))
                module._free(p)
            }
            module._wclap_nih_picked_file(0, 0, 0)
        })
        input.addEventListener("cancel", () => done([]))
        input.addEventListener("change", () => {
            const read = [...input.files].map(async file => ({name: file.name, bytes: new Uint8Array(await file.arrayBuffer())}))
            Promise.all(read).then(done, () => done([]))
        })
        input.click()
    }
    const page = {
        send: bytes => window.parent.postMessage(bytes.buffer, "*", [bytes.buffer]),
        created: () => {
            ready = true
            guarded(updateSize)
            onReady && onReady()
        },
        openLink: link => window.open(link, "_blank", "noopener"), // a host's webview may ignore it
        download: (name, bytes) => {
            const link = document.createElement("a")
            link.href = URL.createObjectURL(new Blob([bytes]))
            link.download = name
            link.click()
            setTimeout(() => URL.revokeObjectURL(link.href), 60000)
        },
        copy: copyText,
        // Not at once: the editor is still busy with the click that led here
        askName: (title, initial, action) => setTimeout(() => askName(title, initial, action), 0),
        pickFiles
    }

    // The editor can't rebuild its textures and shaders. The plugin's state is in the module, so the page starts over
    canvas.addEventListener("webglcontextlost", e => {
        e.preventDefault() // asks for a new context
        failed = true
    })
    canvas.addEventListener("webglcontextrestored", () => location.reload())

    createWebclapUI({
        canvas,
        page,
        print: text => console.log(text),
        printErr: text => console.log(text)
    }).then(m => {
        module = m
        if (!guarded(() => module._wclap_nih_start())) {
            fail("This editor needs WebGL 2, which this browser has turned off or doesn't support.")
            return
        }
        pending.splice(0).forEach(receive)
        requestAnimationFrame(frame)
        // Animation frames stop while the page is hidden: messages still need answers then
        setInterval(() => { if (performance.now() - lastIdle > 200) idle() }, 100)
    }).catch(fail)
}
