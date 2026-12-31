// check.mjs <bundle.wclap> [screenshot folder]: runs every plugin of a bundle in test-host/ on a page that is NOT
// cross-origin isolated (threads refused), in Chromium, Firefox and WebKit. Per plugin: it loads, makes sound, its
// editor opens and draws, shows parameter changes that come from the host, and dragging in it changes a parameter in the
// module, and loading the state saved before brings it back. The first screenshot in Playwright's WebKit lacks what a worker has drawn, later ones have it.
//
// All browsers have to draw the same picture. In Chromium the same drags at pixel density 1 and 2 have to change the same parameters.
//
// BROWSERS="webkit" runs only some of them and leaves out the drags at density 2, PLUGINS is the number of plugins in the bundle. NO_SOUND_CARD=1 for a machine
// without one, where Firefox starts no audio: a timer then takes the place of the sound card. NO_GPU=1 for Windows without a graphics card: Firefox then draws WebGL in
// software (WARP) instead of refusing it.
//
// A bundle whose metadata.json says "displayOnly" (display_only in wclap/port.toml) has an editor without controls, such as a spectrogram. There
// no drag may change a parameter, loading a state has to take back what the host has changed, and the editor has to show a sound.
//
// One whose metadata.json says "pictureOnly" (picture_only) has an editor that is nothing but a picture, for a plugin without any parameter. Dragging
// must not change the saved state.
//
// One whose metadata.json says "stateOnly" (state_only) has controls, but none of a parameter, such as a step sequencer. There the drags have
// to change the saved state instead, no parameter, and loading the state has to bring the same bytes back.
//
// A note effect (its feature, or a note output without any audio output) has to send notes or MIDI instead of sound. It gets controllers, too.
//
// CHECK_STATE is the file of a state for a plugin that is silent without one (check_state in wclap/port.toml): silent it has to be, and to
// make sound with it. With CHECK_RANDOM=1 (random_start) it is for one that starts with other,
// random values each time: its editor gets the state before the screenshot.
//
// Not covered: meters that stand still, menus.
import {existsSync, mkdirSync, readFileSync} from "fs"
import {createServer} from "http"
import {basename, dirname, extname, join, posix, resolve} from "path"
import {fileURLToPath} from "url"
import * as playwright from "playwright"

const bundle = resolve(process.argv[2]), shots = process.argv[3]
const forge = join(dirname(fileURLToPath(import.meta.url)), "../..")
const metadata = join(bundle, "metadata.json"), {displayOnly = false, stateOnly = false, pictureOnly = false} = existsSync(metadata) ? JSON.parse(readFileSync(metadata, "utf8")) : {}
if (shots) mkdirSync(shots, {recursive: true})

const TYPES = {".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".wasm": "application/wasm",
    ".json": "application/json", ".svg": "image/svg+xml"}
const server = createServer((request, response) => {
    const path = posix.normalize(decodeURIComponent(request.url.split("?")[0]))
    const file = path.startsWith("/bundle/") ? join(bundle, path.slice(8)) : join(forge, path)
    if (path === "/blank") return response.writeHead(200, {"content-type": "text/html"}).end("<p>")
    const found = existsSync(path.endsWith("/") ? file + "index.html" : file)
    if (!found || !(path.startsWith("/bundle/") || path.startsWith("/test-host/"))) return response.writeHead(404).end()
    const full = path.endsWith("/") ? file + "index.html" : file
    response.writeHead(200, {"content-type": TYPES[extname(full)] || "application/octet-stream"}).end(readFileSync(full))
})
await new Promise(ready => server.listen(0, "127.0.0.1", ready))
const origin = `http://127.0.0.1:${server.address().port}`
const checkState = process.env.CHECK_STATE ? [...readFileSync(process.env.CHECK_STATE)] : null
const worklet = readFileSync(join(forge, "test-host/clap-host-worklet.js"), "utf8")

// Runs the test host's processor outside an audio context: 2 s with a note and a sine input, as fast as it goes
const render = async ({worklet, index, state, key}) => {
    let Processor, error = null, info = null, threads = 0, events = 0, notes = 0
    class Base {
        port = {postMessage: m => {
            if (m.type === "error") error = m.message
            if (m.type === "loaded") info = m
            if (m.type === "notesOut") {
                events += m.events.length
                notes += m.events.filter(e => e.on).length
            }
            if (m.type === "log" && m.line.startsWith("refused to start a thread")) threads++
        }}
    }
    new Function("sampleRate", "currentTime", "registerProcessor", "AudioWorkletProcessor", worklet)(48000, 0,
        (_, type) => Processor = type, Base)
    const host = new Processor()
    const bytes = await (await fetch("/bundle/module.wasm")).arrayBuffer()
    try {await host.handle({type: "load", bytes, pluginIndex: index})} catch (e) {error = String(e)}
    if (!host.ready) return {error: error || "didn't load"}
    if (state) await host.handle({type: "loadState", bytes: new Uint8Array(state).buffer})
    if (info.noteEffect) await host.handle({type: "playSine", value: false})
    let sum = 0, bad = 0, phase = 0
    const blocks = 750, began = performance.now()
    for (let block = 0; block < blocks && !error; block++) {
        if (block === 375) await host.handle({type: "transport", tempo: 120}) // the first second without, some plugins forget that
        if (block === 0 || block === (info.noteEffect ? 650 : 500)) await host.handle({type: "note", on: block === 0, key, velocity: 0.8})
        if (info.noteEffect && block % 40 === 20)
            for (const data of [[0xb0, 1, block % 128], [0xb0, 74, block % 128], [0xe0, 0, block % 128], [0xd0, block % 128, 0]]) await host.handle({type: "midi", data})
        const input = new Float32Array(128).map(() => 0.25 * Math.sin(phase += 0.0576))
        const output = [[new Float32Array(128), new Float32Array(128)]]
        host.process([[input, input]], output)
        for (const channel of output[0]) for (const x of channel) {if (Number.isFinite(x)) sum += x * x; else bad++}
    }
    return {error, bad, threads, id: info.descriptor.id, gui: info.hasGui, params: info.params.length,
        effect: info.audioOutputs.length > 0 && !info.noteEffect, events: info.noteEffect ? events : null, notes, db: 10 * Math.log10(sum / (blocks * 256) + 1e-20),
        cpu: (performance.now() - began) / 20}
}

// Something else than an empty page or a line of text: a tenth of the rows has something in it, however sparse the editor
const isDrawn = async (page, png) => page.evaluate(async data => {
    const image = await createImageBitmap(await (await fetch(`data:image/png;base64,${data}`)).blob())
    const context = new OffscreenCanvas(image.width, image.height).getContext("2d")
    context.drawImage(image, 0, 0)
    const pixels = new Uint32Array(context.getImageData(0, 0, image.width, image.height).data.buffer)
    const counts = new Map()
    for (const pixel of pixels) counts.set(pixel, (counts.get(pixel) || 0) + 1)
    const background = [...counts].reduce((a, b) => b[1] > a[1] ? b : a)[0]
    let rows = 0
    for (let y = 0; y < image.height; y++) rows += pixels.subarray(y * image.width, (y + 1) * image.width).some(pixel => pixel !== background)
    return counts.size >= 16 && rows >= 0.1 * image.height
}, png.toString("base64"))

// Wide enough for the largest editor beside the test page's own controls. Those must never lie over the editor, or the
// screenshots and drags reach them instead.
const VIEWPORT = {width: 2600, height: 1500}
// The same screen for all, because some editors choose their zoom by it. Playwright's own option misses frames in WebKit.
const sameScreen = page => page.addInitScript(({width, height}) => {
    for (const [name, value] of Object.entries({width, height, availWidth: width, availHeight: height}))
        Object.defineProperty(Screen.prototype, name, {get: () => value})
}, VIEWPORT)

// Waits for the editor: visible, not covered, and its page's loading text gone
async function openEditor(page) {
    const editor = page.locator("#plugin")
    await editor.waitFor({state: "visible", timeout: 20000})
    // Before the page is there, nothing on it is visible either
    const frame = await (await editor.elementHandle()).contentFrame()
    await frame.waitForURL(url => String(url) !== "about:blank", {timeout: 20000})
    await page.frameLocator("#plugin").locator("#status").waitFor({state: "hidden", timeout: 90000})
        .catch(() => {throw new Error("the editor is still loading after 90 s")})
    await page.waitForTimeout(1000) // its first size
    const covered = await page.evaluate(() => {
        const box = document.getElementById("plugin").getBoundingClientRect(), points = []
        for (let i = 1; i < 24; i++) points.push([box.left + box.width * i / 24, box.top + box.height / 2])
        return points.some(([x, y]) => document.elementFromPoint(x, y)?.id !== "plugin")
    })
    if (covered) throw new Error("the test page's controls cover the editor")
}

// Stands in for the browser's audio: runs the page's worklet on a timer, as many blocks as time has passed
const timerAudio = worklet => {
    const RATE = 48000, BLOCK = 128
    let started = 0, blocks = 0, processor = null, Processor
    window.AudioContext = class {
        sampleRate = RATE
        state = "suspended"
        destination = {}
        audioWorklet = {addModule: async () => {}}
        change(state) {
            this.state = state
            started = performance.now()
            blocks = 0
            this.onstatechange?.()
        }
        async resume() {this.change("running")}
        async suspend() {this.change("suspended")}
        constructor() {
            setInterval(() => {
                if (this.state !== "running" || !processor) return
                const due = Math.floor((performance.now() - started) / 1000 * RATE / BLOCK)
                blocks = Math.max(blocks, due - 40) // behind by more than 0.1 s: skip, as a sound card would
                const sine = window.testSound && new Float32Array(BLOCK).map((_, i) => 0.5 * Math.sin(i * Math.PI / 32))
                for (; blocks < due; blocks++) processor.process(sine ? [[sine, sine]] : [], [[new Float32Array(BLOCK), new Float32Array(BLOCK)]])
            }, 10)
        }
    }
    window.AudioWorkletNode = class {
        constructor() {
            const {port1, port2} = new MessageChannel()
            this.port = port1
            class Base {port = port2}
            new Function("sampleRate", "currentTime", "registerProcessor", "AudioWorkletProcessor", worklet)(RATE, 0, (_, type) => Processor = type, Base)
            processor = new Processor()
        }
        connect() {}
    }
}

// Moves the first 100 parameters from the host's side: the editor has to look different after that. An editor that is
// never still passes without proving anything.
async function followsHost(page) {
    const audio = page.locator("#audio") // parameters arrive with the next block, so the audio has to run
    for (let i = 0; i < 5 && !/^Audio on/.test(await audio.innerText()); i++) {
        await audio.click()
        await page.waitForTimeout(1000)
    }
    if (!/^Audio on/.test(await audio.innerText())) throw new Error("the browser doesn't start the audio")
    const before = await page.locator("#plugin").screenshot({timeout: 90000})
    await page.evaluate(() => {
        for (const slider of [...document.querySelectorAll("#params input[type=range]")].slice(0, 100)) {
            const min = Number(slider.min), range = Number(slider.max) - min
            slider.value = min + range * (Number(slider.value) - min > range / 2 ? 0.2 : 0.8)
            slider.dispatchEvent(new Event("input", {bubbles: true}))
        }
    })
    for (let i = 0; i < 10; i++) {
        await page.waitForTimeout(500)
        if (!before.equals(await page.locator("#plugin").screenshot({timeout: 90000}))) return true
    }
    return false
}

// Drags over a grid until the module reports another parameter value. Returns the grid that did it, null if none.
// The finer one is for editors that are mostly a drawing area, with a few small controls between the coarse one's points. It drags
// down, for a control that is at its maximum already. The fourth hardly moves: a click, for editors that start with nothing but
// buttons enabled (Noise Repellent without a noise profile). The second clicks twice, for editors that start empty (ZL Equalizer
// without a band); it comes before the finer ones, which hit more buttons whose panels cover the rest.
// The one with 48 columns is for editors that start with nothing but small buttons in a bar (ZL Splitter without a split).
const GRIDS = [{rows: 8, distance: -40}, {rows: 8, distance: 0, clicks: 2}, {rows: 24, distance: 40}, {rows: 24, distance: 0},
    {rows: 24, columns: 48, distance: 0}]
const columnsOf = grid => grid.columns ?? 12

async function dragAt(page, box, grid, row, column) {
    const x = box.x + box.width * column / columnsOf(grid), y = box.y + box.height * row / grid.rows
    if (grid.clicks) return page.mouse.click(x, y, {clickCount: grid.clicks})
    await page.mouse.move(x, y)
    await page.mouse.down()
    await page.mouse.move(x + 6, y + grid.distance, {steps: 4})
    await page.mouse.up()
}

// The parameters' values without those that the plugin puts out: a meter changes by itself, with or without a drag
const parameters = page => page.evaluate(() => [...document.querySelectorAll("#params .param:not(.output)")].map(p => p.textContent.replace(/\n/g, " ")).join("\n"))

// The state in lines of 16 bytes, without touching the one that the test host keeps for "Load state"
const stateLines = page => page.evaluate(() => new Promise((done, failed) => {
    const kept = storedState
    const receive = ({data}) => {
        if (data.type !== "state") return
        node.port.removeEventListener("message", receive)
        // the test host's own listener may come after this one
        setTimeout(() => {
            if (kept) storedState = kept
            if (!data.bytes) return failed(new Error("saving the state failed"))
            const hex = [...new Uint8Array(data.bytes)].map(byte => byte.toString(16).padStart(2, "0")).join("")
            done(hex.match(/.{1,32}/g)?.join("\n") ?? "")
        })
    }
    node.port.addEventListener("message", receive)
    node.port.postMessage({type: "saveState"})
}))

// What the editor's controls change
const inputs = stateOnly ? stateLines : parameters

// A drag may end on an editor's "Copy": never write to the clipboard of whoever runs the check
async function openPage(browser, options) {
    const page = await browser.newPage(options)
    await page.addInitScript(() => {
        let text = ""
        const clipboard = {writeText: async t => {text = String(t)}, readText: async () => text, write: async () => {}, read: async () => []}
        Object.defineProperty(Navigator.prototype, "clipboard", {configurable: true, get: () => clipboard})
        Document.prototype.execCommand = () => false
    })
    return page
}

// The key to play and what to type into the editor instead of dragging (check_note and check_keys in wclap/port.toml)
const checkNote = Number(process.env.CHECK_NOTE ?? 60), checkKeys = process.env.CHECK_KEYS

// Opens the panel that has the controls, if it is closed at first (check_click)
const checkClick = process.env.CHECK_CLICK?.split(",").map(Number)
async function openPanel(page) {
    if (!checkClick) return
    const before = await inputs(page), box = await page.locator("#plugin").boundingBox()
    await page.mouse.click(box.x + checkClick[0], box.y + checkClick[1])
    await page.waitForTimeout(500)
    if (await inputs(page) !== before) throw new Error("check_click changes a parameter, it is only for opening a panel")
}

async function dragSomething(page) {
    await openPanel(page)
    const values = () => inputs(page)
    const before = await values(), box = await page.locator("#plugin").boundingBox()
    if (!box) return null
    if (checkKeys) {
        await page.mouse.click(box.x + box.width / 2, box.y + box.height / 2)
        await page.waitForTimeout(150)
        await page.keyboard.type(checkKeys, {delay: 50})
        await page.waitForTimeout(500)
        return await values() !== before ? {typed: true} : null
    }
    for (const grid of GRIDS) for (let row = 1; row < grid.rows; row++) for (let column = 1; column < columnsOf(grid); column++) {
        await dragAt(page, box, grid, row, column)
        await page.waitForTimeout(150)
        if (await values() !== before) return {...grid, hit: [row, column]}
        await page.keyboard.press("Escape") // a menu that opened
    }
    return null
}

// Saves the state, changes a parameter in the editor and loads the state again, with the editor open: some editors are built anew
// for that and crash. Returns what went wrong, and the grid that dragged something.
async function dragAndRestore(page) {
    const values = () => inputs(page)
    const info = page.locator("#stateInfo"), before = await values(), untouched = await parameters(page)
    if (stateOnly) {
        await page.waitForTimeout(1000)
        if (await values() !== before) return {grid: null, problem: "the saved state changes by itself, so nothing can tell whether a drag changes it"}
    }
    await page.locator("#saveState").click()
    await page.waitForFunction(() => /^save/.test(document.getElementById("stateInfo").textContent), null, {timeout: 20000})
    const saved = /^saved [1-9]/.test(await info.innerText())
    const grid = await dragSomething(page)
    if (!grid) return {grid, problem: `${checkKeys ? "typing" : "dragging"} in the editor changed ${stateOnly ? "nothing in the state" : "no parameter"}`}
    if (stateOnly && await parameters(page) !== untouched) return {grid, problem: "metadata.json says stateOnly, but dragging in the editor changes a parameter"}
    if (!saved) return {grid, problem: "saving the state failed"}
    await page.locator("#loadState").click()
    for (let i = 0; i < 20; i++) {
        await page.waitForTimeout(250)
        if (await values() === before) break
    }
    await page.waitForTimeout(1000) // for the editor to fail
    return {grid, problem: await values() === before ? null : `loading the saved state with the editor open didn't bring ${stateOnly ? "it" : "the parameters"} back`}
}

// Gives the plugin a sine as input after window.testSound(true), until window.testSound(false)
const soundInput = () => {
    const Node = window.AudioWorkletNode
    window.AudioWorkletNode = class extends Node {
        constructor(context, name, options) {
            super(context, name, {...options, numberOfInputs: 1})
            const sine = new OscillatorNode(context, {frequency: 1000}), gain = new GainNode(context, {gain: 0})
            sine.connect(gain).connect(this)
            sine.start()
            window.testSound = on => gain.gain.value = on ? 0.5 : 0
        }
    }
}

// The editor of a plugin without parameters that is only a picture. Returns what went wrong
async function checkPicture(page) {
    if (await page.locator("#params .param").count()) return ["metadata.json says pictureOnly, but the plugin has parameters"]
    const before = await stateLines(page), box = await page.locator("#plugin").boundingBox()
    for (const grid of GRIDS) for (let row = 1; row < grid.rows; row++) for (let column = 1; column < columnsOf(grid); column += 2) await dragAt(page, box, grid, row, column)
    await page.waitForTimeout(1000)
    return await stateLines(page) === before ? [] : ["metadata.json says pictureOnly, but dragging in the editor changes the saved state"]
}

// The editor of a plugin that only shows something. Returns what went wrong
async function checkDisplay(page) {
    const problems = [], values = () => page.locator("#params").innerText(), before = await values()
    const audio = page.locator("#audio")
    for (let i = 0; i < 5 && !/^Audio on/.test(await audio.innerText()); i++) {
        await audio.click()
        await page.waitForTimeout(1000)
    }
    const picture = () => page.locator("#plugin").screenshot({timeout: 90000})
    // Until it is as wanted, however slow the computer is. Returns the last picture, null if that never came
    const pictureThat = async wanted => {
        const started = Date.now()
        for (let last = await picture(); Date.now() - started < 60000;) {
            await page.waitForTimeout(1000)
            const now = await picture()
            if (wanted(now, last)) return now
            last = now
        }
        return null
    }
    const sound = on => page.evaluate(on => typeof window.testSound === "function" ? window.testSound(on) : window.testSound = on, on)
    const silent = await pictureThat((now, last) => now.equals(last))
    if (!silent) problems.push("the display moves in silence, so nothing can tell whether it shows the sound")
    else {
        await sound(true)
        if (!await pictureThat(now => !now.equals(silent))) problems.push("the editor doesn't show the sound")
        await page.waitForTimeout(3000)
        const loud = await picture()
        await sound(false)
        if (!await pictureThat(now => !now.equals(loud))) problems.push("the editor doesn't show that the sound has ended")
    }

    if (before) {
        await page.locator("#saveState").click()
        await page.waitForFunction(() => /^save/.test(document.getElementById("stateInfo").textContent), null, {timeout: 20000})
        const box = await page.locator("#plugin").boundingBox()
        for (const grid of GRIDS) for (let row = 1; row < grid.rows; row++) for (let column = 1; column < columnsOf(grid); column += 2) await dragAt(page, box, grid, row, column)
        await page.waitForTimeout(1000)
        if (await values() !== before) problems.push("metadata.json says displayOnly, but dragging in the editor changes a parameter")
        await followsHost(page) // changes the parameters
        if (await values() === before) problems.push("the host's changes don't arrive")
        await page.locator("#loadState").click()
        for (let i = 0; i < 20 && await values() !== before; i++) await page.waitForTimeout(250)
        await page.waitForTimeout(1000)
        if (await values() !== before) problems.push("loading the saved state with the editor open didn't bring the parameters back")
    }
    return problems
}

// Which parameters does each of these points of a grid change? Stops after a minute, or after `giveUp` seconds
// without any reaction. A point has `longest` ms to react.
async function dragMap(browser, index, density, grid, points, giveUp, longest = 800) {
    const page = await openPage(browser, {viewport: VIEWPORT, deviceScaleFactor: density})
    await sameScreen(page)
    await page.goto(`${origin}/test-host/?bundle=/bundle&plugin=${index}`)
    await openEditor(page)
    await page.waitForTimeout(3000)
    await openPanel(page)
    const values = async () => (await inputs(page)).split("\n")
    const box = await page.locator("#plugin").boundingBox(), map = new Map(), reactions = [] // ms
    let before = await values()
    const started = Date.now(), dragged = []
    for (const [row, column] of points) {
        if (Date.now() - started > 1000 * (map.size ? Math.max(60, giveUp) : giveUp)) break
        dragged.push([row, column])
        await dragAt(page, box, grid, row, column)
        // A slow machine needs a while to react, and must not count it for the next point
        let now = before
        const began = Date.now(), patience = longest > 800 || reactions.length < 5 ? longest : Math.min(800, Math.max(150, 3 * Math.max(...reactions)))
        while (String(now) === String(before) && Date.now() - began < patience) {
            await page.waitForTimeout(60)
            now = await values()
        }
        if (String(now) !== String(before)) reactions.push(Date.now() - began)
        let changed = now.flatMap((text, i) => text === before[i] ? [] : [i])
        if (stateOnly) changed = changed.slice(0, 1) // a longer or shorter part moves everything after it
        if (changed.length) map.set(`${row},${column}`, changed)
        before = now
        await page.keyboard.press("Escape")
    }
    await page.close()
    return {map, dragged}
}

// An editor that mixes up pixels and points draws well at density 2, but the mouse hits something else
async function sameAtDensity2(browser, index, grid) {
    const points = grid => {
        const across = columnsOf(grid) - 1
        return Array.from({length: (grid.rows - 1) * across}, (_, i) => [Math.floor(i / across) + 1, i % across + 1])
    }
    // From the row on that changed something before: an editor may have nothing but a drawing area and disabled controls above it
    const all = points(grid), from = Math.max(0, all.findIndex(([row]) => row === grid.hit?.[0]))
    let first = await dragMap(browser, index, 1, grid, [...all.slice(from), ...all.slice(0, from)], 30)
    if (!first.map.size) // only a finer grid may hit small controls at the bottom
        first = await dragMap(browser, index, 1, grid, points(grid).reverse(), 30)
    // A button near the top hides the controls, or they are at the bottom. Or a double click switched something on and off again
    for (const other of [GRIDS[0], ...GRIDS.filter(g => g !== GRIDS[0])]) if (!first.map.size)
        first = await dragMap(browser, index, 1, grid = other, other === GRIDS[0] ? points(grid).reverse() : points(grid), 90)
    const alike = (one, two) => [...one].filter(([point, changed]) => two.get(point)?.some(i => changed.includes(i))).map(([point]) => point)
    const one = first.map, same = alike(one, (await dragMap(browser, index, 2, grid, first.dragged, Infinity)).map)
    if (!one.size || same.length >= one.size / 2) return {same: same.length, of: one.size}
    // On a slow machine a reaction can come too late, and is missing or counted for the next point. What really hits something
    // else does so again when there is time
    const again = [...one.keys()].filter(point => !same.includes(point)).slice(0, 8).map(point => point.split(",").map(Number))
    const [slowOne, slowTwo] = [await dragMap(browser, index, 1, grid, again, Infinity, 4000), await dragMap(browser, index, 2, grid, again, Infinity, 4000)]
    return {same: same.length + alike(slowOne.map, slowTwo.map).length, of: same.length + slowOne.map.size, again: again.length}
}

// JUCE's OpenGL editors draw in a worker, where WebKit on Linux has no WebGL (Safari has)
const drawsInWorker = existsSync(join(bundle, "ui/ui.js")) && readFileSync(join(bundle, "ui/ui.js"), "utf8").includes("addGlSurface")
const glInWorker = page => page.evaluate(() => new Promise(done => {
    const code = 'postMessage(!!new OffscreenCanvas(1, 1).getContext("webgl2"))'
    const worker = new Worker(URL.createObjectURL(new Blob([code])))
    worker.onmessage = event => done(event.data)
    worker.onerror = () => done(false)
}))

// The editor's picture in each browser, by plugin. All browsers have to draw the same: one that lacks a part of it, such as
// everything drawn with WebGL, passes all the rest. Meters and animations differ a little.
const pictures = []
const MAX_DIFFERENT = 10 // percent of the pixels. Usual are 0 to 4, Helm without WebGL has 45

const differentPixels = (page, one, other) => page.evaluate(async data => {
    const [a, b] = await Promise.all(data.map(async png => {
        const image = await createImageBitmap(await (await fetch(`data:image/png;base64,${png}`)).blob())
        const context = new OffscreenCanvas(image.width, image.height).getContext("2d")
        context.drawImage(image, 0, 0)
        return context.getImageData(0, 0, image.width, image.height)
    }))
    if (Math.abs(a.width - b.width) > 2 || Math.abs(a.height - b.height) > 2) return `${a.width}x${a.height} and ${b.width}x${b.height}`
    const width = Math.min(a.width, b.width), height = Math.min(a.height, b.height)
    let different = 0
    for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) {
        const i = 4 * (y * a.width + x), j = 4 * (y * b.width + x)
        different += Math.abs(a.data[i] - b.data[j]) + Math.abs(a.data[i + 1] - b.data[j + 1]) + Math.abs(a.data[i + 2] - b.data[j + 2]) > 36
    }
    return 100 * different / (width * height)
}, [one, other].map(png => png.toString("base64")))

async function comparePictures() {
    const browser = await playwright[names[0]].launch(), page = await openPage(browser)
    await page.goto(`${origin}/blank`)
    for (const [index, shown] of pictures.entries()) {
        const [first, ...others] = Object.keys(shown || {})
        for (const other of others) {
            const result = await differentPixels(page, shown[first], shown[other]), fine = result <= MAX_DIFFERENT
            failed ||= !fine
            console.log(`${fine ? "ok  " : "FAIL"} plugin ${index} in ${first} and ${other}: ${typeof result === "string" ? `sizes ${result}` : `${result.toFixed(1)}% of the pixels differ`}`
                + (fine ? "" : ", look at the screenshots"))
        }
    }
    await browser.close()
}

async function checkPlugin(name, browser, index) {
    const failures = [], blank = await openPage(browser)
    await blank.goto(`${origin}/blank`)
    const sound = await blank.evaluate(render, {worklet, index, state: checkState, key: checkNote})
    if (sound.error) return {failures: [sound.error]}
    const startsRandomly = checkState && !!process.env.CHECK_RANDOM
    if (checkState) {
        const without = await blank.evaluate(render, {worklet, index, key: checkNote})
        if (startsRandomly) sound.note = "starts with random values"
        if (without.error || without.bad) failures.push(`without the check_state: ${without.error || "output isn't finite"}`)
        // A note effect may pass on what it gets, all the controllers and the one note
        else if (startsRandomly) {}
        else if (sound.events === null ? !(without.db < -100) : without.notes > 1) failures.push("wclap/port.toml has a check_state, but the plugin makes sound or notes of its own without it")
        else if (sound.events !== null && sound.notes <= without.notes) failures.push("the check_state makes the plugin send no more notes than without it")
    }
    if (sound.bad) failures.push("output isn't finite")
    if (sound.effect && sound.db < -100) failures.push("silent")
    if (sound.events === 0) failures.push("sends no notes or MIDI")
    if (!sound.gui && existsSync(join(bundle, "ui"))) failures.push("has a ui/ folder, but the module offers no editor")
    if (sound.gui && drawsInWorker && process.platform === "linux" && name === "webkit" && !await glInWorker(blank))
        sound.note = "EDITOR NOT CHECKED, this WebKit has no WebGL in workers"
    else if (sound.gui) {
        // dark as the test page: Firefox hands its scheme on to the editor, the others take the one set here
        const page = await openPage(browser, {viewport: VIEWPORT, colorScheme: "dark"})
        await sameScreen(page)
        if (process.env.NO_SOUND_CARD && name === "firefox") await page.addInitScript(timerAudio, worklet)
        else if (displayOnly) await page.addInitScript(soundInput)
        page.on("pageerror", e => failures.push(`page error: ${e}`))
        page.on("console", m => /\[webclap-ui\]|host ERROR/.test(m.text()) && failures.push(m.text().slice(0, 200)))
        // Whatever such a call should have drawn is missing, which the rest of the check may not notice
        page.on("console", m => /WebGL.*INVALID_(OPERATION|VALUE|ENUM|FRAMEBUFFER_OPERATION)/.test(m.text()) && failures.push(`drawing failed: ${m.text().slice(0, 150)}`))
        await page.goto(`${origin}/test-host/?bundle=/bundle&plugin=${index}`)
        if (await page.evaluate(() => crossOriginIsolated)) failures.push("the page is isolated, this checks nothing")
        await openEditor(page)
        if (startsRandomly) await page.evaluate(bytes => {
            const {buffer} = Uint8Array.from(bytes)
            node.port.postMessage({type: "loadState", bytes: buffer}, [buffer])
        }, checkState)
        // up to 20 s to draw: a large editor on a busy machine takes a while
        const path = shots && join(shots, `${basename(bundle, ".wclap")}-${index}-${name}.png`)
        let drawn = false, png
        await page.waitForTimeout(1500)
        await page.locator("#plugin").screenshot({timeout: 90000}) // the first one in WebKit lacks what a worker has drawn
        for (const began = Date.now(); !drawn && Date.now() - began < 20000;) {
            await page.waitForTimeout(2500)
            png = await page.locator("#plugin").screenshot({timeout: 90000, ...path && {path}})
            drawn = await isDrawn(blank, png)
        }
        if (!drawn) failures.push("the editor is blank")
        ;(pictures[index] ??= {})[name] = png
        const {grid, problem} = displayOnly || pictureOnly ? {} : await dragAndRestore(page)
        if (problem) failures.push(problem)
        if (displayOnly) {
            failures.push(...await checkDisplay(page))
            sound.note = "display only: no controls to drag"
        }
        if (pictureOnly) {
            failures.push(...await checkPicture(page))
            sound.note = "picture only: no parameter, nothing to drag"
        }
        // last, because it may change how the editor itself works (Cardinal's knob mode is a parameter)
        if (sound.params && !await followsHost(page)) failures.push("the editor doesn't show parameter changes from the host")
        await page.close()
        if (checkKeys) sound.note = "typed into the editor, nothing to drag"
        if ((sound.params || stateOnly) && !displayOnly && !checkKeys && name === "chromium" && !process.env.BROWSERS) {
            const {same, of} = sound.density = await sameAtDensity2(browser, index, grid || GRIDS[0])
            if (!of) failures.push(`the drags at pixel density 1 and 2 changed ${stateOnly ? "nothing in the state" : "no parameter"}`)
            else if (same < of / 2) failures.push(`at pixel density 2 only ${same} of ${of} drags hit the same ${stateOnly ? "part of the state" : "parameters"}`)
        }
    }
    await blank.close()
    return {...sound, failures}
}

const count = Number(process.env.PLUGINS || 1)
const launch = {chromium: {args: ["--autoplay-policy=no-user-gesture-required"]},
    firefox: {firefoxUserPrefs: {"media.autoplay.default": 0, "media.autoplay.blocking_policy": 0,
        ...process.env.NO_GPU && {"webgl.force-enabled": true, "webgl.angle.force-warp": true}}}, webkit: {}}
let failed = false, threads = 0
const names = process.env.BROWSERS?.split(" ") ?? Object.keys(launch)
if (names.some(name => !launch[name])) throw new Error(`unknown browser in BROWSERS: ${names}`)
await Promise.all(names.map(async name => {
    const path = process.env[`${name.toUpperCase()}_PATH`]
    const browser = await playwright[name].launch({...launch[name], ...path && {executablePath: path}})
    for (let index = 0; index < count; index++) {
        const result = await checkPlugin(name, browser, index).catch(e => ({failures: [String(e).slice(0, 300)]}))
        failed ||= result.failures.length > 0
        threads += result.threads || 0
        console.log(`${result.failures.length ? "FAIL" : "ok  "} ${name.padEnd(8)} ${result.id || `plugin ${index}`}`
            + (result.id ? `${result.events === null ? ` rms=${result.db.toFixed(2)} dB` : ` events=${result.events}`} cpu=${result.cpu.toFixed(1)}%` : "")
            + (result.density ? ` density 2: ${result.density.same}/${result.density.of} drags alike${result.density.again ? `, ${result.density.again} repeated` : ""}` : "")
            + (result.note ? ` (${result.note})` : "")
            + (result.failures.length ? `: ${[...new Set(result.failures)].slice(0, 4).join("; ")}` : ""))
    }
    await browser.close()
}))
await comparePictures()
console.log(threads ? "support without isolation: limited (it tried to start its own threads)" : "support without isolation: full")
server.close()
process.exit(failed ? 1 : 0)
