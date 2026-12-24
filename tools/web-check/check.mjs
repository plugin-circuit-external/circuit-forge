// check.mjs <bundle.wclap> [screenshot folder]: runs every plugin of a bundle in test-host/ on a page that is NOT
// cross-origin isolated (threads refused), in Chromium, Firefox and WebKit. Per plugin: it loads, makes sound, its
// editor opens and draws, and dragging in the editor changes a parameter in the module.
//
// Playwright's headless WebKit never shows a worker's OffscreenCanvas (a plain test page has the same problem, Safari
// doesn't), so drawing isn't judged there.
import {existsSync, mkdirSync, readFileSync} from "fs"
import {createServer} from "http"
import {basename, dirname, extname, join, normalize, resolve} from "path"
import {fileURLToPath} from "url"
import * as playwright from "playwright"

const bundle = resolve(process.argv[2]), shots = process.argv[3]
const forge = join(dirname(fileURLToPath(import.meta.url)), "../..")
if (shots) mkdirSync(shots, {recursive: true})

const TYPES = {".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".wasm": "application/wasm",
    ".json": "application/json", ".svg": "image/svg+xml"}
const server = createServer((request, response) => {
    const path = normalize(decodeURIComponent(request.url.split("?")[0]))
    const file = path.startsWith("/bundle/") ? join(bundle, path.slice(8)) : join(forge, path)
    if (path === "/blank") return response.writeHead(200, {"content-type": "text/html"}).end("<p>")
    const found = existsSync(path.endsWith("/") ? file + "index.html" : file)
    if (!found || !(path.startsWith("/bundle/") || path.startsWith("/test-host/"))) return response.writeHead(404).end()
    const full = path.endsWith("/") ? file + "index.html" : file
    response.writeHead(200, {"content-type": TYPES[extname(full)] || "application/octet-stream"}).end(readFileSync(full))
})
await new Promise(ready => server.listen(0, "127.0.0.1", ready))
const origin = `http://127.0.0.1:${server.address().port}`
const worklet = readFileSync(join(forge, "test-host/clap-host-worklet.js"), "utf8")

// Runs the test host's processor outside an audio context: 2 s with a note and a sine input, as fast as it goes
const render = async ({worklet, index}) => {
    let Processor, error = null, info = null, threads = 0
    class Base {
        port = {postMessage: m => {
            if (m.type === "error") error = m.message
            if (m.type === "loaded") info = m
            if (m.type === "log" && m.line.startsWith("refused to start a thread")) threads++
        }}
    }
    new Function("sampleRate", "currentTime", "registerProcessor", "AudioWorkletProcessor", worklet)(48000, 0,
        (_, type) => Processor = type, Base)
    const host = new Processor()
    const bytes = await (await fetch("/bundle/module.wasm")).arrayBuffer()
    try {await host.handle({type: "load", bytes, pluginIndex: index})} catch (e) {error = String(e)}
    if (!host.ready) return {error: error || "didn't load"}
    let sum = 0, bad = 0, phase = 0
    const blocks = 750, began = performance.now()
    for (let block = 0; block < blocks && !error; block++) {
        if (block === 0 || block === 500) await host.handle({type: "note", on: block === 0, key: 60, velocity: 0.8})
        const input = new Float32Array(128).map(() => 0.25 * Math.sin(phase += 0.0576))
        const output = [[new Float32Array(128), new Float32Array(128)]]
        host.process([[input, input]], output)
        for (const channel of output[0]) for (const x of channel) {if (Number.isFinite(x)) sum += x * x; else bad++}
    }
    return {error, bad, threads, id: info.descriptor.id, gui: info.hasGui, params: info.params.length,
        effect: info.audioOutputs.length > 0, db: 10 * Math.log10(sum / (blocks * 256) + 1e-20),
        cpu: (performance.now() - began) / 20}
}

const coloursIn = async (page, png) => page.evaluate(async data => {
    const image = await createImageBitmap(await (await fetch(`data:image/png;base64,${data}`)).blob())
    const context = new OffscreenCanvas(image.width, image.height).getContext("2d")
    context.drawImage(image, 0, 0)
    const pixels = new Uint32Array(context.getImageData(0, 0, image.width, image.height).data.buffer)
    return new Set(pixels).size
}, png.toString("base64"))

// Drags over a grid until the module reports another parameter value
async function dragSomething(page) {
    const values = () => page.locator("#params").innerText()
    const before = await values(), box = await page.locator("#plugin").boundingBox()
    if (!box) return false
    for (let row = 1; row < 8; row++) for (let column = 1; column < 12; column++) {
        const x = box.x + box.width * column / 12, y = box.y + box.height * row / 8
        await page.mouse.move(x, y)
        await page.mouse.down()
        await page.mouse.move(x + 6, y - 40, {steps: 4})
        await page.mouse.up()
        await page.waitForTimeout(60)
        if (await values() !== before) return true
        await page.keyboard.press("Escape") // a menu that opened
    }
    return false
}

async function checkPlugin(name, browser, index) {
    const failures = [], blank = await browser.newPage()
    await blank.goto(`${origin}/blank`)
    const sound = await blank.evaluate(render, {worklet, index})
    if (sound.error) return {failures: [sound.error]}
    if (sound.bad) failures.push("output isn't finite")
    if (sound.effect && sound.db < -100) failures.push("silent")
    if (sound.gui) {
        const page = await browser.newPage({viewport: {width: 1500, height: 1000}})
        page.on("pageerror", e => failures.push(`page error: ${e}`))
        page.on("console", m => /\[webclap-ui\]|host ERROR/.test(m.text()) && failures.push(m.text().slice(0, 200)))
        await page.goto(`${origin}/test-host/?bundle=/bundle&plugin=${index}`)
        if (await page.evaluate(() => crossOriginIsolated)) failures.push("the page is isolated, this checks nothing")
        await page.locator("#plugin").waitFor({state: "visible", timeout: 20000}).catch(() => failures.push("no editor"))
        // up to 20 s to draw: a large editor on a busy machine takes a while
        const path = shots && join(shots, `${basename(bundle, ".wclap")}-${index}-${name}.png`)
        let drawn = false
        for (const began = Date.now(); !drawn && Date.now() - began < 20000;) {
            await page.waitForTimeout(2500)
            const png = await page.locator("#plugin").screenshot(path ? {path} : {})
            drawn = name === "webkit" || await coloursIn(blank, png) >= 16
        }
        if (!drawn) failures.push("the editor is blank")
        if (!await dragSomething(page)) failures.push("dragging in the editor changed no parameter")
        await page.close()
    }
    await blank.close()
    return {...sound, failures}
}

const count = Number(process.env.PLUGINS || 1)
const launch = {chromium: {args: ["--autoplay-policy=no-user-gesture-required"]},
    firefox: {firefoxUserPrefs: {"media.autoplay.default": 0, "media.autoplay.blocking_policy": 0}}, webkit: {}}
let failed = false, threads = 0
await Promise.all(Object.keys(launch).map(async name => {
    const path = process.env[`${name.toUpperCase()}_PATH`]
    const browser = await playwright[name].launch({...launch[name], ...path && {executablePath: path}})
    for (let index = 0; index < count; index++) {
        const result = await checkPlugin(name, browser, index).catch(e => ({failures: [String(e).slice(0, 300)]}))
        failed ||= result.failures.length > 0
        threads += result.threads || 0
        console.log(`${result.failures.length ? "FAIL" : "ok  "} ${name.padEnd(8)} ${result.id || `plugin ${index}`}`
            + (result.id ? ` rms=${result.db.toFixed(2)} dB cpu=${result.cpu.toFixed(1)}%` : "")
            + (result.failures.length ? `: ${[...new Set(result.failures)].slice(0, 4).join("; ")}` : ""))
    }
    await browser.close()
}))
console.log(threads ? "support without isolation: limited (it tried to start its own threads)" : "support without isolation: full")
server.close()
process.exit(failed ? 1 : 0)
