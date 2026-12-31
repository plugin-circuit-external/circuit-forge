// together.mjs <bundle.wclap> <chromium|firefox|webkit> <x> <y>: the host loads a state, the user drags the knob at x, y (CSS pixels in the
// editor, UP=1 drags up), and a busy page gets the state and its own value back in one go. Then it has to show what the module
// has: the same picture around the knob as an editor that is opened anew. Then the same without holding anything back.
// SIZE is the width of that picture, 50 without it: larger for a large knob, but without meters. SHOTS=<folder> keeps the pictures. The rule: docs/own-page.md
import {existsSync, mkdirSync, readFileSync, writeFileSync} from "fs"
import {createServer} from "http"
import {basename, dirname, extname, join, posix, resolve} from "path"
import {fileURLToPath} from "url"
import * as playwright from "playwright"

const [bundle, name] = [resolve(process.argv[2]), process.argv[3]], [x, y] = process.argv.slice(4).map(Number)
const forge = join(dirname(fileURLToPath(import.meta.url)), "../.."), label = `${basename(bundle, ".wclap")} ${name}`
setTimeout(() => { console.log(`FAIL ${label}: no end after 5 minutes`); process.exit(1) }, 300000).unref()

const TYPES = {".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".wasm": "application/wasm", ".json": "application/json", ".svg": "image/svg+xml"}
const server = createServer((request, response) => {
    const path = posix.normalize(decodeURIComponent(request.url.split("?")[0]))
    const file = (path.startsWith("/bundle/") ? join(bundle, path.slice(8)) : join(forge, path)) + (path.endsWith("/") ? "index.html" : "")
    if (!existsSync(file) || !(path.startsWith("/bundle/") || path.startsWith("/test-host/"))) return response.writeHead(404).end()
    response.writeHead(200, {"content-type": TYPES[extname(file)] || "application/octet-stream"}).end(readFileSync(file))
})
await new Promise(ready => server.listen(0, "127.0.0.1", ready))

const browser = await playwright[name].launch(name === "chromium" ? {args: ["--autoplay-policy=no-user-gesture-required"]} : {})
const page = await browser.newPage({viewport: {width: 2600, height: 1500}})
await page.goto(`http://127.0.0.1:${server.address().port}/test-host/?bundle=/bundle&plugin=0`)
const editorIsOpen = async () => {
    await page.locator("#plugin").waitFor({state: "visible"})
    await page.frameLocator("#plugin").locator("#status").waitFor({state: "hidden", timeout: 60000})
}
await editorIsOpen()
await page.waitForTimeout(1500)
if (!/^Audio on/.test(await page.locator("#audio").innerText())) await page.locator("#audio").click()

// What the module sends to the page goes through here
await page.evaluate(() => {
    window.held = []
    window.hold = false
    const pass = node.port.onmessage
    node.port.onmessage = null
    node.port.addEventListener("message", event => {
        if (event.data.type === "paramOut") window.lastId = event.data.id
        if (hold && event.data.type === "send") held.push(event)
        else pass.call(node.port, event)
    })
    node.port.start()
})

const box = await page.locator("#plugin").boundingBox(), size = +(process.env.SIZE || 50), clip = {x: box.x + x - size / 2, y: box.y + y - size / 2, width: size, height: size}
if (process.env.SHOTS) mkdirSync(process.env.SHOTS, {recursive: true})
/** The picture once it no longer changes. WebKit is late with what a worker draws. */
const picture = async what => {
    let last = null
    for (let i = 0; i < 12; i++) {
        await page.waitForTimeout(name === "webkit" && i === 0 ? 3000 : 700)
        const now = (await page.screenshot({clip})).toString("base64")
        if (now === last) break
        last = now
    }
    if (process.env.SHOTS) writeFileSync(join(process.env.SHOTS, `${label.replace(" ", "-")}-${what}.png`), Buffer.from(last, "base64"))
    return last
}
const drag = async () => {
    await page.mouse.move(box.x + x, box.y + y)
    await page.mouse.down()
    for (let i = 1; i <= 10; i++) {
        await page.mouse.move(box.x + x, box.y + y + i * (process.env.UP ? -5 : 5))
        await page.waitForTimeout(16)
    }
    await page.mouse.up()
    await page.mouse.move(box.x + box.width + 40, box.y + 20) // away from the plugin: no highlight
}
const load = () => page.evaluate(() => {
    const bytes = storedState.slice(0)
    node.port.postMessage({type: "loadState", bytes}, [bytes])
})
const reopen = async () => {
    await page.locator("#reopen").click()
    await page.waitForTimeout(500)
    await editorIsOpen()
}

await page.locator("#saveState").click()
await page.waitForFunction(() => /^saved/.test(document.getElementById("stateInfo").textContent))
await page.mouse.move(box.x + box.width + 40, box.y + 20)

let wrong = 0, natural = 0
const notTried = []
const TOGETHER = 3, NATURAL = 5
for (let i = 0; i < TOGETHER; i++) {
    await load()
    const before = await picture(`state-${i}`)
    await page.evaluate(() => { window.hold = true; window.lastId = null })
    await load()
    await drag()
    await page.waitForTimeout(150)
    const got = await page.evaluate(() => {
        window.hold = false
        const types = held.map(event => new DataView(event.data.bytes).getUint8(0))
        for (const event of held.splice(0)) node.port.dispatchEvent(new MessageEvent("message", {data: event.data}))
        const state = types.findIndex(type => type === 2 || type === 5)
        return {types: types.filter(type => type < 6).join(" "), together: state >= 0 && types.indexOf(3, state) > state, changed: lastId !== null}
    })
    const shown = await picture(`page-${i}`)
    await reopen()
    const truth = await picture(`module-${i}`)
    if (!got.changed) notTried.push("the drag changed no parameter")
    else if (!got.together) notTried.push(`to the page went only the frames ${got.types}`)
    else if (truth === before) notTried.push("the change can't be seen there")
    if (shown !== truth) wrong++
}
for (let i = 0; i < NATURAL; i++) {
    await load()
    await page.waitForTimeout(1500)
    await drag()
    await load()
    const shown = await picture("natural")
    await reopen()
    if (shown !== await picture("natural-module")) natural++
}
const audio = await page.locator("#audio").innerText()
if (process.env.SHOTS) await page.screenshot({path: join(process.env.SHOTS, `${label.replace(" ", "-")}-all.png`)})
await browser.close()
server.close()
const report = (fine, text) => console.log(`${fine ? "ok  " : "FAIL"} ${label}: ${text}`)
report(notTried.length === 0, `state and value came back together in ${TOGETHER - notTried.length} of ${TOGETHER}${notTried.length ? ` (${[...new Set(notTried)].join(", ")}; ${audio})` : ""}`)
report(wrong === 0, `state and value in one go, the page shows another value than the module in ${wrong} of ${TOGETHER}`)
report(natural === 0, `state right after the user lets go, another value in ${natural} of ${NATURAL}`)
process.exit(notTried.length + wrong + natural > 0 ? 1 : 0)
