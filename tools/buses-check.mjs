// buses-check.mjs <juce-buses.wclap>: sidechain, second output, MIDI output and transport of modules/wclap_juce, with
// examples/juce-buses in the test page's host, run here in Node.
import {readFileSync} from "fs"
import {dirname, join} from "path"
import {fileURLToPath} from "url"

const forge = join(dirname(fileURLToPath(import.meta.url)), "..")
let Host, info, error
class Base {port = {postMessage: m => {
    if (m.type === "loaded") info = m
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
if (error) expect("errors", error, null)
process.exit(failed ? 1 : 0)
