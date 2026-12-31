// crossing-check.mjs <bundle.wclap>: a state the host loads and a value the user sets on the page pass each other on the way. The page
// must show what the module has afterwards, however long it was too busy to read the state. In the test page's host, run here in Node,
// with a page made of nothing but the frames (modules/wclap_juce/protocol.h) and a clock of its own. PAGE=1: one of version 1, which
// doesn't say what it has read. Then only the first second after a state is covered.
import {readFileSync} from "fs"
import {dirname, join} from "path"
import {fileURLToPath} from "url"

const forge = join(dirname(fileURLToPath(import.meta.url)), "..")
const HELLO = 1, SNAPSHOT = 2, PARAM = 3, STATE = 5, READ = 13, RETURNED = 4, VERSION = +(process.env.PAGE || 2)
const realNow = Date.now.bind(Date)
let ahead = 0, Host, error, host
Date.now = () => realNow() + ahead

const shown = new Map(), sent = new Set(), waiting = [] // the page: what it shows, what it has set since it last said read, what it hasn't read yet
let echoes = 0, jumps = 0, lastNumber = 0
class Base {port = {postMessage: m => {
    if (m.type === "error") error = m.message
    if (m.type !== "send") return
    const v = new DataView(m.bytes), type = v.getUint8(0)
    // What the module has now is what it sends: no need to know each framework's units here
    if (type === SNAPSHOT || type === STATE) lastNumber = v.getUint16(2, true)
    if (type === SNAPSHOT || type === STATE) waiting.push({all: values(), number: v.getUint16(2, true)})
    if (type === PARAM) waiting.push({id: v.getUint32(4, true), returned: (v.getUint8(1) & RETURNED) !== 0, value: values().get(v.getUint32(4, true)), raw: v.getFloat64(8, true)})
}}}
new Function("sampleRate", "currentTime", "registerProcessor", "AudioWorkletProcessor", readFileSync(join(forge, "test-host/clap-host-worklet.js"), "utf8"))(
    48000, 0, (_, type) => Host = type, Base)
const values = () => new Map(host.paramInfos().map(p => [p.id, p.value]))
const send = (type, size = 4, fill = () => {}) => {
    const v = new DataView(new ArrayBuffer(size))
    v.setUint8(0, type)
    fill(v)
    return host.handle({type: "receive", bytes: v.buffer})
}
const confirm = number => send(READ, 4, v => v.setUint16(2, number, true)) // the state's own number
const pageReads = async (most = Infinity) => {
    for (let m; most-- > 0 && (m = waiting.shift());) {
        if (m.all) {
            for (const [id, value] of m.all) shown.set(id, value)
            if (VERSION < 2) continue
            await confirm(m.number)
            sent.clear()
        } else {
            echoes++
            if (VERSION >= 2 && m.returned && sent.has(m.id)) continue // what it has set since is newer
            if (shown.get(m.id) === "its own" && sent.has(m.id) && m.value !== values().get(m.id)) jumps++
            shown.set(m.id, m.value)
        }
    }
}
const run = (blocks = 8) => {
    const stereo = () => [new Float32Array(128), new Float32Array(128)]
    for (let i = 0; i < blocks; i++) host.process([stereo(), stereo()], [stereo(), stereo()])
}

host = new Host()
const bytes = readFileSync(join(process.argv[2], "module.wasm"))
await host.handle({type: "load", bytes: bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.length)})
if (error) throw Error(error)
if (!host.gui) {
    console.log("ok   no page")
    process.exit(0)
}
await host.handle({type: "openGui"})
await send(HELLO, 8, v => v.setUint32(4, VERSION, true))
run(400)
if (!waiting.some(m => m.all)) {
    console.log("ok   the page has a protocol of its own")
    process.exit(0)
}
await pageReads()
const state = host.saveState(), load = () => host.handle({type: "loadState", bytes: state.slice(0)})
const READONLY = 8, HIDDEN = 4, BYPASS = 16
const parameters = host.paramInfos().filter(p => p.max > p.min && !(p.flags & (READONLY | HIDDEN | BYPASS))).slice(0, 12)
if (parameters.length === 0) {
    console.log("ok   nothing to test: no parameter that the page could set")
    process.exit(0)
}

const say = (p, part = 1) => {
    const far = p.max <= 1 && p.min >= 0 ? (p.value > 0.5 ? 0.1 : 0.9) : p.value > (p.min + p.max) / 2 ? p.min : p.max
    const from = p.max <= 1 && p.min >= 0 ? p.value : far === p.min ? p.max : p.min, value = from + (far - from) * part
    shown.set(p.id, "its own")
    sent.add(p.id)
    return send(PARAM, 16, v => { v.setUint32(4, p.id, true); v.setFloat64(8, value, true) })
}
const later = ms => { run(); ahead += ms; run() }
const hello = () => send(HELLO, 8, v => v.setUint32(4, VERSION, true))
const cases = {
    "state unread, value at once": async p => { await load(); run(); await say(p) },
    "value first, the state before its block": async p => { await say(p); await load() },
    "state read, value 3 s later": async p => { await load(); run(); await pageReads(); later(3000); echoes = 0; await say(p) },
    ...VERSION < 2 ? {} : {
        "state unread for 3 s, then the value": async p => { await load(); later(3000); await say(p) },
        "50 states unread for 3 s": async p => { for (let i = 0; i < 50; i++) await load(); later(3000); await say(p) },
        "50 states, a value after every fifth read": async p => {
            for (let i = 0; i < 50; i++) { await load(); if (i % 5 === 4) { later(300); await pageReads(1); await say(p, 0.5 + i / 100) } }
        },
        // A page that comes back from the background, and a knob that keeps turning while the first value is on its way back
        "read late, then more values": async p => {
            await load(); later(60000); await say(p, 0.4); await pageReads(1); run()
            await say(p, 0.6); run(1); await pageReads(1); await say(p, 0.8); await pageReads(1); run(1); await say(p)
        },
        "read late, one more value before the first is back": async p => {
            await load(); later(60000); await say(p, 0.4); run(); await pageReads(1); await say(p); await pageReads()
        },
        "page loaded anew with 3 states unread": async p => {
            for (let i = 0; i < 3; i++) await load()
            waiting.length = 0; await hello(); await pageReads(); later(3000); echoes = 0; await say(p)
        },
        // What the page before it had read says nothing about the state that the new one gets
        "page loaded anew, the old one's answers come late": async p => {
            for (let i = 0; i < 3; i++) await load()
            const old = waiting.map(m => m.number)
            waiting.length = 0; await hello(); for (const number of old) await confirm(number)
            later(3000); await say(p)
        },
        "page closed with 3 states unread, opened again": async p => {
            for (let i = 0; i < 3; i++) await load()
            await host.handle({type: "closeGui"}); waiting.length = 0; later(3000)
            await host.handle({type: "openGui"}); await hello(); await pageReads(); later(3000); echoes = 0; await say(p)
        },
    },
}
const quiet = ["state read", "page loaded anew with", "page closed"] // nothing to send back
let failed = false
for (const [name, go] of Object.entries(cases)) {
    let tried = 0, wrong = [], told = 0
    jumps = 0
    for (const p of parameters) {
        await load(); run(); await pageReads(); later(5000); await pageReads(); sent.clear()
        const before = values().get(p.id)
        await go(p)
        run(); await pageReads(); run(); await pageReads()
        const has = values().get(p.id)
        const stateLast = name.startsWith("value first")
        if (has === before && !stateLast) continue // a step too small for the module
        tried++
        if (shown.get(p.id) !== has && (stateLast || shown.get(p.id) !== "its own")) wrong.push(p.name)
        told += echoes
    }
    const late = quiet.some(start => name.startsWith(start))
    const fine = tried > 0 && wrong.length === 0 && jumps === 0 && !(late && told > 0)
    failed ||= !fine
    console.log(`${fine ? "ok  " : "FAIL"} ${name}: ${tried} values, the page shows another for ${wrong.length}${wrong.length ? ` (${wrong.join(", ")})` : ""}`
        + (jumps ? `, it jumped back ${jumps} times` : "") + (late ? `, ${told} sent back for nothing` : ""))
}
// The user and the host's automation in the same block, with a state unread: the page has to be told what the module kept, in the frames' own unit
{
    const automate = (p, value) => host.handle({type: "param", id: p.id, value}) // waits in the host for the next block or flush
    const told = p => {
        run(20)
        return waiting.findLast(m => m.id === p.id)?.raw
    }
    let tried = 0
    const wrong = []
    for (const p of parameters) {
        const at = part => p.min + (p.max - p.min) * part
        await load(); run(); await pageReads(); later(5000); await pageReads(); sent.clear()
        await load(); run(1)
        waiting.length = 0
        await automate(p, at(0.77)); await say(p, 0.3)
        const got = told(p), has = values().get(p.id)
        await pageReads(); await confirm(lastNumber)
        await automate(p, at(0.2)); run()
        waiting.length = 0
        await automate(p, at(0.77)) // the host alone
        let right = told(p)
        if (values().get(p.id) !== has) { // the user's value was the last
            waiting.length = 0
            await automate(p, has)
            right = told(p)
        }
        if (right === undefined || values().get(p.id) !== has) continue // a value the plugin moves
        tried++
        if (got === undefined || Math.abs(got - right) > 1e-6 * Math.max(1, Math.abs(right))) wrong.push(`${p.name}: told ${got}, has ${right}`)
    }
    failed ||= wrong.length > 0
    console.log(`${wrong.length ? "FAIL" : "ok  "} the user's value and the host's in one block: ${tried} values, the page is told another for ${wrong.length}${wrong.length ? ` (${wrong.join(", ")})` : ""}`)
}
if (error) throw Error(error)
process.exit(failed ? 1 : 0)
