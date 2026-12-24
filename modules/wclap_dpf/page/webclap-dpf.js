// Page glue for DPF editors (modules/wclap_dpf): loads ui.js, relays protocol frames between it and the host and drives
// the UI's idle callback. DGL registers its own input handlers on the canvas. The page has:
//
//     <div id="wrapper"><canvas id="canvas" tabindex="0"></canvas></div>   (DPF's web backend looks for this)
//     startWebclapDpf()
"use strict"

function startWebclapDpf({onReady, onError} = {}) {
    const canvas = document.getElementById("canvas")
    const pending = []
    let module = null, failed = false, lastIdle = 0

    const fail = error => {
        if (failed) return
        failed = true
        // C++ exceptions carry their text in Module.getExceptionMessage
        let text = error && (error.stack || error.message) || String(error)
        try { if (module && error instanceof WebAssembly.Exception) text = module.getExceptionMessage(error).join(": ") } catch {}
        console.error("[webclap-ui]", text)
        onError && onError(text)
    }
    const guarded = f => { if (!failed) try { f() } catch (error) { fail(error) } }

    const receive = buffer => guarded(() => {
        const bytes = new Uint8Array(buffer), p = module._malloc(bytes.length)
        module.HEAPU8.set(bytes, p)
        module._wclap_dpf_receive(p, bytes.length)
        module._free(p)
    })
    window.addEventListener("message", event => {
        if (event.source !== window.parent || !(event.data instanceof ArrayBuffer)) return
        module ? receive(event.data) : pending.push(event.data)
    })

    const idle = () => {
        lastIdle = performance.now()
        guarded(() => module._wclap_dpf_idle())
    }
    const frame = () => {
        idle()
        if (!failed) requestAnimationFrame(frame)
    }

    canvas.addEventListener("contextmenu", e => e.preventDefault())
    canvas.addEventListener("pointerdown", e => canvas.focus({preventScroll: true}))
    // The browser keeps its own shortcuts, and undo and redo in the host's window stay the host's
    window.addEventListener("keydown", e => {
        if (e.key === "F5" || e.key === "F12" || (e.metaKey || e.ctrlKey) && /^[rwtlqn]$/i.test(e.key)) e.stopImmediatePropagation()
    }, true)

    createWebclapUI({
        canvas,
        print: () => {}, // DPF's web backend logs every call
        printErr: text => console.log(text),
        toHost: bytes => window.parent.postMessage(bytes.buffer, "*", [bytes.buffer]),
        uiCreated: () => {
            // The page has its size already: the UI adopts it
            window.dispatchEvent(new Event("resize"))
            onReady && onReady()
        }
    }).then(m => {
        module = m
        pending.splice(0).forEach(receive)
        guarded(() => module._wclap_dpf_start())
        requestAnimationFrame(frame)
        // Animation frames stop while the page is hidden: messages still need answers then
        setInterval(() => { if (performance.now() - lastIdle > 200) idle() }, 100)
    }).catch(fail)
}
