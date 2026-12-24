// check.mjs <bundle folder> <screenshot folder>: open the test editor in Chromium, WebKit and Firefox, at 1x and 2x, resize
// it, open a menu, and look at pixels. Uses tools/web-check's playwright. BROWSERS=chromium,firefox limits it.
import {existsSync, mkdirSync, readFileSync} from "fs"
import {createServer} from "http"
import {extname, join, normalize} from "path"
import * as playwright from "../web-check/node_modules/playwright/index.mjs"

const [bundle, shots] = process.argv.slice(2)
mkdirSync(shots, {recursive: true})
const types = {".html": "text/html", ".js": "text/javascript", ".wasm": "application/wasm"}
const server = createServer((request, response) => {
    const file = join(bundle, normalize(request.url.split("?")[0]))
    if (!existsSync(file) || !extname(file)) return response.writeHead(404).end()
    response.writeHead(200, {"content-type": types[extname(file)] || "application/octet-stream"}).end(readFileSync(file))
})
await new Promise(done => server.listen(0, "127.0.0.1", done))
const url = `http://127.0.0.1:${server.address().port}/ui/index.html`

// Where (of 400 x 300) and what: red, green, blue
const picture = [
    ["component painted over GL", 100, 15, [0, 0, 255]],
    ["texture, upper half", 50, 50, [255, 0, 0]],
    ["texture, lower half", 50, 120, [0, 255, 0]],
    ["JUCE Graphics in a framebuffer, upper half", 170, 60, [255, 0, 255]],
    ["JUCE Graphics in a framebuffer, lower half", 170, 120, [0, 255, 255]],
    ["copyTexture, upper half", 20, 190, [255, 0, 255]],
    ["copyTexture, lower half", 20, 230, [0, 255, 255]],
    ["shader, lower left", 2, 297, [2, 2, 0]],
    ["shader, right edge", 197, 270, [252, 51, 0]],
    ["software beside GL", 380, 200, [85, 85, 85]],
    ["context without renderer", 300, 50, [255, 165, 0]],
    ["overlay on GL", 175, 200, [239, 212, 128]],
    ["overlay beside GL", 230, 200, [170, 170, 170]]
]

let failures = 0
const report = (ok, text) => { if (!ok) failures++; console.log(`  ${ok ? "ok  " : "FAIL"} ${text}`) }

for (const name of (process.env.BROWSERS || "chromium,webkit,firefox").split(",")) {
    const executablePath = name === "webkit" ? process.env.WEBKIT_PATH : undefined
    const browser = await playwright[name].launch({executablePath})
    for (const scale of [1, 2]) {
        console.log(`${name} ${browser.version()} at ${scale}x`)
        const page = await (await browser.newContext({viewport: {width: 700, height: 500}, deviceScaleFactor: scale})).newPage()
        page.on("pageerror", error => report(false, `page error: ${error}`))
        page.on("console", message => /webclap-ui\]|error/i.test(message.text()) && report(false, `console: ${message.text().slice(0, 600)}`))
        await page.goto(url)
        await page.waitForFunction(() => window.ready || window.failed, null, {timeout: 60000}).catch(() => {})

        // Waits up to ten seconds for the picture to be right: a cold browser on a busy machine is slow, not wrong
        const look = async (what, points, zoom) => {
            const [w, h] = [400 * zoom * scale, 300 * zoom * scale]
            const started = Date.now()
            let wrong = []
            do {
                await page.waitForTimeout(150)
                // What the page shows, not what the canvas gives back. Headless WebKit's first screenshot of a page lacks
                // any canvas that a worker draws into, also a plain 2D one.
                const png = await page.screenshot({path: join(shots, `gl-${name}-${scale}x-${what}.png`)})
                const found = await page.evaluate(async ({points, factor, data}) => {
                    const source = document.getElementById("editor")
                    const image = await createImageBitmap(await (await fetch("data:image/png;base64," + data)).blob())
                    const context = Object.assign(document.createElement("canvas"), {width: image.width, height: image.height}).getContext("2d")
                    context.drawImage(image, 0, 0)
                    return {size: [source.width, source.height],
                        colours: points.map(p => [...context.getImageData(p[1] * factor, p[2] * factor, 1, 1).data])}
                }, {points, factor: zoom * scale, data: png.toString("base64")})
                wrong = points.map(([text, , , wanted], i) => ({text, wanted, colour: found.colours[i].slice(0, 3)}))
                    .filter(({wanted, colour}) => colour.some((c, k) => Math.abs(c - wanted[k]) > 8))
                    .map(({text, wanted, colour}) => `${text} is ${colour}, not ${wanted}`)
                if (found.size[0] !== w || found.size[1] !== h) wrong.unshift(`canvas is ${found.size.join(" x ")}, not ${w} x ${h}`)
            } while (wrong.length > 0 && Date.now() - started < 10000)
            for (const text of wrong) report(false, `${what}: ${text}`)
            report(wrong.length === 0, `${what}: ${points.length} points, ${Date.now() - started} ms`)
        }

        await look("small", picture, 1)
        await page.mouse.click(340, 250)
        await look("large", picture, 1.5)
        await page.mouse.click(510, 375)
        await look("small-again", picture, 1)
        await page.mouse.click(330, 200)
        await page.keyboard.press("m")
        await look("menu", picture.slice(5), 1)
        await page.keyboard.press("Escape")
        await page.waitForTimeout(300)
        await page.keyboard.press("h")
        await look("hidden", [["editor behind the hidden GL", 50, 50, [85, 85, 85]], ["context without renderer", 300, 50, [255, 165, 0]]], 1)
        await page.keyboard.press("h")
        await look("shown-again", picture, 1)
        await page.keyboard.press("c")
        await look("on-request", [["image in the lower half", 100, 297, [0, 255, 0]], ["component painted over GL", 100, 15, [0, 0, 255]]], 1)
        const stats = await page.evaluate(() => window.stats)
        console.log(`       ${JSON.stringify(stats)}`)
        await page.context().close()
    }
    await browser.close()
}
server.close()
console.log(failures ? `FAIL (${failures})` : "PASS")
process.exit(failures ? 1 : 0)
