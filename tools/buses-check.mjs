// buses-check.mjs <juce-buses.wclap>: sidechain, second output, MIDI output, transport and programs of modules/wclap_juce, with
// examples/juce-buses in the test page's host, run here in Node.
import {readFileSync} from "fs"
import {dirname, join} from "path"
import {fileURLToPath} from "url"

const forge = join(dirname(fileURLToPath(import.meta.url)), "..")
let Host, info, error, told
class Base {port = {postMessage: m => {
    if (m.type === "loaded") info = m
    if (m.type === "params") told = m.params
    if (m.type === "error") error = m.message
}}}
new Function("sampleRate", "currentTime", "registerProcessor", "AudioWorkletProcessor", readFileSync(join(forge, "test-host/clap-host-worklet.js"), "utf8"))(
    48000, 0, (_, type) => Host = type, Base)
const host = new Host(), bytes = readFileSync(join(process.argv[2], "module.wasm"))
await host.handle({type: "load", bytes: bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.length)})

let failed = false
const expect = (what, is, should) => {
    const fine = JSON.stringify(is) === JSON.stringify(should)
    failed ||= !fine
    console.log(`${fine ? "ok  " : "FAIL"} ${what}: ${JSON.stringify(is)}${fine ? "" : `, not ${JSON.stringify(should)}`}`)
}
expect("inputs", info.audioInputs, [{name: "Input", channels: 2, main: true}, {name: "Sidechain", channels: 1, main: false}])
expect("outputs", info.audioOutputs, [{name: "Output", channels: 2, main: true}, {name: "Second", channels: 1, main: false}])

const messages = [], outputEvent = host.outputEvent.bind(host)
host.outputEvent = ptr => {
    const v = host.view
    if (v.getUint16(ptr + 10, true) === 10) messages.push([v.getUint32(ptr + 4, true), ...host.u8.slice(ptr + 18, ptr + 21)])
    outputEvent(ptr)
}
const run = () => {
    const fill = x => new Float32Array(128).fill(x)
    host.process([[fill(0.5), fill(0.25)], [fill(0.125)]], [[fill(0), fill(0)]])
    return host.outputPorts.map(port => port.channels.map(channel => new Float32Array(host.memory.buffer, channel, 128)[64]))
}
expect("without a transport", run(), [[0.25, 0.125], [0.125]])
await host.handle({type: "transport", tempo: 120})
expect("playing at 120", run(), [[0.25, 0.125], [1.125]])
await host.handle({type: "transport", tempo: 90})
expect("playing at 90", run(), [[0.25, 0.125], [0.125]])
expect("no notes yet", messages, [])
await host.handle({type: "midi", data: [0x91, 60, 100]})
run()
expect("the note comes out", messages, [[0, 0x91, 72, 100]])

// The programs: changed by the host, told to it, and never over a loaded state
const parameters = () => host.paramInfos().map(p => [p.name, p.value, p.text])
const set = async (index, value) => {
    await host.handle({type: "param", id: info.params[index].id, value})
    for (let i = 0; i < 3; i++) run()
}
const load = async bytes => {
    await host.handle({type: "loadState", bytes: new Uint8Array(bytes).buffer})
    for (let i = 0; i < 3; i++) run()
}
expect("a program parameter", info.params.map(p => [p.name, p.min, p.max, p.flags & 1]), [["Value", 0, 1, 0], ["Program", 0, 3, 1]])
await set(1, 2)
expect("the program sets the value", parameters(), [["Value", 0.5, "0.50"], ["Program", 2, "Half"]])
await set(0, 0.75)
const saved = [...new Uint8Array(host.saveState())]
told = undefined
await set(1, 1)
expect("another program", parameters(), [["Value", 0.25, "0.25"], ["Program", 1, "Quarter"]])
expect("which the host is told to read", told?.map(p => p.value), [0.25, 1])
await load(saved)
expect("the state wins over its program", parameters(), [["Value", 0.75, "0.75"], ["Program", 2, "Half"]])
await set(1, 2)
expect("the same program again changes nothing", parameters()[0][1], 0.75)
await set(1, 0)
await load(saved.slice(0, 4))
expect("a state without a program", parameters(), [["Value", 0.75, "0.75"], ["Program", 0, "Off"]])
for (const [what, changes, should] of [["after", [[1, 2], [0, 0.75]], [0.75, 2]], ["before", [[0, 0.75], [1, 1]], [0.25, 1]], ["after a late one", [[1, 3], [0, 0.75]], [0.75, 3]]]) {
    for (const [index, value] of changes) await host.handle({type: "param", id: info.params[index].id, value})
    for (let i = 0; i < 3; i++) run()
    expect(`a value ${what}, in one block with the program`, parameters().map(p => p[1]), should)
}
const late = [...new Uint8Array(host.saveState())]
await set(1, 0)
await load(late)
expect("the state wins over a late program", parameters(), [["Value", 0.75, "0.75"], ["Program", 3, "Late"]])
if (error) expect("errors", error, null)
process.exit(failed ? 1 : 0)
