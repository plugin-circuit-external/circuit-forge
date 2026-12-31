// text.mjs <dpf-example.wclap> [chromium|firefox|webkit ...]: what users of a German keyboard type reaches the plugin, on a Mac, Windows and
// Linux: "@", "ä" and "€", once, also from an input method. Shortcuts are no text. Paste takes the text of the browser's paste event, copy
// goes to the clipboard or, where that is refused, into the browser's copy event.
//
// The page script of every kit part runs with a made-up plugin that writes down what it gets, then the DPF example runs in test-host/.
// All events are made up and the page's clipboard functions are replaced: nothing touches the clipboard of whoever runs this.
import {existsSync, readFileSync} from "fs"
import {createServer} from "http"
import {dirname, extname, join, posix, resolve} from "path"
import {fileURLToPath} from "url"
import * as playwright from "playwright"

const bundle = resolve(process.argv[2]), browsers = process.argv.length > 3 ? process.argv.slice(3) : ["chromium", "firefox", "webkit"]
const forge = join(dirname(fileURLToPath(import.meta.url)), "../..")
setTimeout(() => { console.log("FAIL text: no end after 10 minutes"); process.exit(1) }, 600000).unref()

//-- The made-up plugin: `got` has the text it would type and the shortcuts it would see -------------------------------
// What each toolkit takes for text, from its own code: [the arguments that are strings, what happens]
const fake = `
const got = {text: "", keys: [], pasted: null}
const held = new Set() // characters that went down and not up
const hold = (isDown, name) => isDown ? held.add(name.toLowerCase()) : held.delete(name.toLowerCase())
const shortcut = (name, isCommand) => { if (isCommand && name.length === 1) got.keys.push(name.toLowerCase()) }
const isCharacter = name => [...name].length === 1
const CALLS = {
    _wclap_dpf_text: [[0], text => got.text += text],
    _wclap_dpf_paste: [[0], text => got.pasted = text],
    _wclap_iplug_key: [[1], (isDown, text, code, mods) => { hold(isDown, text); if (isDown) mods & 24 ? shortcut(text, mods & 8) : got.text += text }],
    _wclap_iplug_paste: [[0], text => got.pasted = text],
    _wclap_vst3_key: [[1], (isDown, text, code, mods) => { hold(isDown, text); if (isDown) mods & 14 ? shortcut(text, mods & 4) : got.text += text }],
    _wclap_vst3_pasted: [[0], text => got.pasted = text],
    _baseview_web_key: [[0, 1], (code, name, isDown, isRepeat, bits) => { hold(isDown, name); if (isDown) bits & 14 ? shortcut(name, bits & 2) : got.text += isCharacter(name) ? name : "" }],
    _vizia_web_paste: [[0], text => got.pasted = text]
}
window.Worker = class {
    postMessage(m) {
        if (m.type === "clipboard") got.pasted = m.text
        if (m.type === "key") hold(m.down, String.fromCodePoint(m.code))
        if (m.type === "key" && m.down) m.char ? got.text += String.fromCodePoint(m.char) : shortcut(String.fromCodePoint(m.code), m.modifiers & 10)
    }
}
window.createWebclapUI = async options => {
    if (options.page) setTimeout(options.page.created, 100) // nih
    const HEAPU8 = new Uint8Array(1 << 16)
    let top = 8
    const _malloc = size => { if (top + size > HEAPU8.length) top = 8; const p = top; top += size; return p }
    const read = p => new TextDecoder().decode(HEAPU8.slice(p, HEAPU8.indexOf(0, p)))
    const module = {HEAPU8, _malloc, FS: {analyzePath: () => ({exists: false})}, stringToNewUTF8: text => {
        const bytes = new TextEncoder().encode(text + "\\0"), p = _malloc(bytes.length)
        HEAPU8.set(bytes, p)
        return p
    }}
    return new Proxy(module, {get: (target, name) => name in target ? target[name] : typeof name !== "string" || name[0] !== "_" ? undefined : (...values) => {
        const [strings, call] = CALLS[name] ?? []
        if (call) call(...values.map((value, i) => strings.includes(i) ? read(value) : value))
        return 1
    }})
}`
const SCRIPTS = {juce: null, dpf: "dpf", iplug: "iplug", vst3: "vst3", nih: "nih"}
const jucePage = `<!doctype html><canvas id="canvas"></canvas><script src="ui.js"></script><script src="webclap-ui.js"></script>
<script>startWebclapUI({canvas: document.getElementById("canvas")})</script>`

const TYPES = {".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".wasm": "application/wasm", ".json": "application/json", ".svg": "image/svg+xml"}
const server = createServer((request, response) => {
    const path = posix.normalize(decodeURIComponent(request.url.split("?")[0])), [, area, part, name] = path.split("/")
    const send = (type, data) => response.writeHead(200, {"content-type": TYPES[type] || "application/octet-stream"}).end(data)
    if (area === "script" && name === "ui.js") return send(".js", fake)
    if (area === "script" && part === "juce" && !name) return send(".html", jucePage)
    const full = path.endsWith("/") ? path + "index.html" : path
    const file = area === "bundle" ? join(bundle, full.slice(8)) : area === "script" ? join(forge, `modules/wclap_${part}/page`, full.split("/")[3]) : join(forge, full)
    if (!["bundle", "script", "test-host"].includes(area) || !existsSync(file)) return response.writeHead(404).end()
    send(extname(file), readFileSync(file))
})
await new Promise(ready => server.listen(0, "127.0.0.1", ready))
const origin = `http://127.0.0.1:${server.address().port}`

//-- What a browser sends. In every frame, before the page's own scripts -----------------------------------------------
const prepare = platform => {
    Object.defineProperty(Navigator.prototype, "platform", {configurable: true, get: () => platform})
    const agent = navigator.userAgent.replace(/\(.*?\)/, `(${platform})`) // Playwright's WebKit is always a Mac there
    Object.defineProperty(Navigator.prototype, "userAgent", {configurable: true, get: () => agent})
    window.copied = {written: null, answered: null, refuse: false}
    const clipboard = {writeText: async text => {
        if (copied.refuse) throw new DOMException("refused", "NotAllowedError")
        copied.written = text
    }}
    Object.defineProperty(Navigator.prototype, "clipboard", {configurable: true, get: () => clipboard})
    const withData = (type, clipboardData) => Object.defineProperty(new Event(type, {bubbles: true, cancelable: true}), "clipboardData", {value: clipboardData})
    Document.prototype.execCommand = command => {
        if (command === "copy") document.dispatchEvent(withData("copy", {setData: (type, text) => { copied.answered = text }}))
        return true
    }
    const target = () => document.getElementById("canvas")
    window.press = (key, code, keyCode, heldDown = {}, heldUp = heldDown) => {
        target().focus()
        for (const [type, held] of [["keydown", heldDown], ["keyup", heldUp]]) {
            const event = new KeyboardEvent(type, {key, code, bubbles: true, cancelable: true, ...held})
            // Not all browsers take these from the options
            for (const [name, value] of Object.entries({keyCode, which: keyCode, isComposing: !!held.isComposing})) Object.defineProperty(event, name, {value})
            Object.defineProperty(event, "getModifierState", {value: name => name === "AltGraph" ? !!held.altGraph : !!held[{Control: "ctrlKey", Alt: "altKey", Shift: "shiftKey", Meta: "metaKey"}[name]]})
            target().dispatchEvent(event)
            if (type === "keydown") window.lastPrevented = event.defaultPrevented
        }
    }
    window.compose = text => {
        target().focus()
        target().dispatchEvent(new CompositionEvent("compositionstart", {bubbles: true}))
        press("e", "KeyE", 229)
        press("Process", "KeyE", 229, {isComposing: true})
        target().dispatchEvent(new CompositionEvent("compositionend", {bubbles: true, data: text}))
        press("Enter", "Enter", 229) // Safari sends the last key after the end
    }
    window.paste = text => {
        target().focus()
        const event = withData("paste", {getData: () => text, types: ["text/plain"]})
        target().dispatchEvent(event)
    }
}
const altGr = {ctrlKey: true, altKey: true, altGraph: true}
const SYSTEMS = { // the keys of "@" and "€" with what is held, and the shortcuts' modifier
    Mac: {platform: "MacIntel", at: ["KeyL", 76, {altKey: true}], euro: ["KeyE", 69, {altKey: true}], command: {metaKey: true}, none: {ctrlKey: true, altKey: true}},
    Windows: {platform: "Win32", at: ["KeyQ", 81, altGr], euro: ["KeyE", 69, altGr], command: {ctrlKey: true}, none: {altKey: true}},
    Linux: {platform: "Linux x86_64", at: ["KeyQ", 81, {altGraph: true}], euro: ["KeyE", 69, {altGraph: true}], command: {ctrlKey: true}, none: {altKey: true}}
}
const TYPED = "a@Üä€", COMPOSED = "é漢"
const typeAll = (frame, {at, euro, command, none}) => frame.evaluate(([at, euro, command, none, composed]) => {
    press("a", "KeyA", 65)
    press("@", ...at)
    press("Ü", "BracketLeft", 186, {shiftKey: true})
    press("ä", "Quote", 222)
    press("€", ...euro)
    press("Dead", "Equal", 187)
    press("Shift", "ShiftLeft", 16, {shiftKey: true})
    press("f", "KeyF", 70, none)
    press("a", "KeyA", 65, command)
    compose(composed)
    press("v", "KeyV", 86, command)
    return !lastPrevented
}, [at, euro, command, none, COMPOSED])

let failed = false
const report = (name, wrong) => {
    if (wrong.length) failed = true
    console.log(wrong.length ? `FAIL ${name}: ${wrong.join(", ")}` : `ok   ${name}`)
}
const compare = (wrong, what, is, shall) => { if (is !== shall) wrong.push(`${what} ${JSON.stringify(is)} instead of ${JSON.stringify(shall)}`) }

for (const name of browsers) {
    const browser = await playwright[name].launch(name === "chromium" ? {args: ["--autoplay-policy=no-user-gesture-required"]} : {})
    for (const [system, keys] of Object.entries(SYSTEMS)) {
        for (const script of Object.keys(SCRIPTS)) {
            const page = await browser.newPage(), wrong = []
            page.on("pageerror", error => wrong.push(String(error)))
            await page.addInitScript(prepare, keys.platform)
            await page.goto(`${origin}/script/${script}/`)
            await page.waitForTimeout(400)
            const isPasteLeft = await typeAll(page, keys)
            const got = await page.evaluate(() => got)
            compare(wrong, "typed", got.text, TYPED + COMPOSED)
            // DGL's own listener passes on DPF's shortcuts, see below
            if (script !== "dpf") compare(wrong, "shortcuts", got.keys.filter(key => key !== "f").join(), "a") // Ctrl, Option and F is one on a Mac
            compare(wrong, "the browser gets the paste key", isPasteLeft, true)
            await page.evaluate(() => paste("Grüße"))
            compare(wrong, "pasted", await page.evaluate(() => got.pasted), "Grüße")
            compare(wrong, "typed after pasting", await page.evaluate(() => got.text), TYPED + COMPOSED)
            // Ctrl or Cmd goes down between a key's down and up. DGL has its own listener, there every up arrives
            if (script !== "dpf") compare(wrong, "held", await page.evaluate(command => {
                press("v", "KeyV", 86, {}, command)
                press("r", "KeyR", 82, {}, command)
                return [held.has("v"), held.has("r")].join()
            }, keys.command), "false,false")
            report(`text ${script} ${system} ${name}`, wrong)
            await page.close()
        }

        const page = await browser.newPage({viewport: {width: 1400, height: 900}}), wrong = []
        await page.addInitScript(prepare, keys.platform)
        await page.goto(`${origin}/test-host/?bundle=/bundle&plugin=0`)
        await page.locator("#plugin").waitFor({state: "visible", timeout: 60000})
        const frame = await (await page.locator("#plugin").elementHandle()).contentFrame()
        await frame.waitForURL(url => String(url) !== "about:blank", {timeout: 60000})
        await frame.locator("#status").waitFor({state: "hidden", timeout: 60000})
        await page.waitForTimeout(1000) // the module's first values
        // The text in the module's state
        const hasText = async (what, text) => {
            let state = ""
            for (let i = 0; i < 20; i++) {
                await page.waitForTimeout(100)
                await page.evaluate(() => { document.getElementById("stateInfo").textContent = ""; document.getElementById("saveState").click() })
                await page.waitForFunction(() => /^saved/.test(document.getElementById("stateInfo").textContent))
                state = await page.evaluate(() => new TextDecoder().decode(storedState))
                if (state.includes(`text\0${text}\0`)) return
            }
            wrong.push(`${what}: no ${JSON.stringify(text)} in the state ${JSON.stringify(state)}`)
        }
        compare(wrong, "the browser gets the paste key", await typeAll(frame, keys), true)
        await hasText("typed", TYPED + COMPOSED)
        await frame.evaluate(() => paste("Grüße"))
        await hasText("pasted", TYPED + COMPOSED + "Grüße")
        for (const refuse of [false, true]) {
            const copied = await frame.evaluate(async ([command, refuse]) => {
                copied.refuse = refuse
                press("c", "KeyC", 67, command)
                await new Promise(done => setTimeout(done, 200))
                return copied
            }, [keys.command, refuse])
            compare(wrong, refuse ? "copied by the event" : "copied", refuse ? copied.answered : copied.written, TYPED + COMPOSED + "Grüße")
            if (!refuse) compare(wrong, "needless copy event", copied.answered, null)
        }
        await frame.evaluate(() => { for (let i = 0; i < 6; i++) press("Backspace", "Backspace", 8) })
        await hasText("after Backspace", TYPED + COMPOSED.slice(0, -1))
        report(`text example ${system} ${name}`, wrong)
        await page.close()
    }
    await browser.close()
}
server.close()
process.exit(failed ? 1 : 0)
