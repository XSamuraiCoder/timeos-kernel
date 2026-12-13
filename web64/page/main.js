// QEMU (WebAssembly) booting timeOS, on a terminal. Its files are fetched into Emscripten's filesystem first.
import start from "./out.js";

const term = new Terminal({ rows: 40, cols: 120, scrollback: 5000 });
window.term = term;
term.open(document.getElementById("terminal"));
const { master, slave } = openpty();
term.loadAddon(master);

const params = new URLSearchParams(location.search);
const names = ["bzImage", "bios-256k.bin", "kvmvapic.bin", "linuxboot_dma.bin", "vgabios-stdvga.bin"];
if (params.has("system")) names.push("system.img");
const get = async (n) => new Uint8Array(await (await fetch(n)).arrayBuffer());
const files = await Promise.all(names.map(async (n) => [n, await get(n)]));

const Module = {
  pty: slave,
  mainScriptUrlOrBlob: new URL("out.js", location).href,
  arguments: ["-nographic", "-m", params.get("m") ?? "512M", "-accel", "tcg,tb-size=500", "-L", "/pack/", "-nic", "none", "-virtfs", "local,path=/project,mount_tag=project,security_model=mapped-file",
    "-kernel", "/pack/bzImage", ...(params.has("system") ? ["-drive", "if=virtio,format=raw,readonly=on,file=/pack/system.img"] : []), "-append", "console=ttyS0 quiet"],
  preRun: [(m) => { m.FS.mkdir("/pack"); m.FS.mkdir("/project"); window.project?.(m.FS); for (const [n, data] of files) m.FS.writeFile(`/pack/${n}`, data); }],
};
const instance = await start(Module);
window.fs = (instance ?? Module).FS; // the shared folder is /project here
// QEMU waits for input with poll; the terminal says when there is some.
const tty = (instance ?? Module).TTY, poll = tty.stream_ops.poll;
tty.stream_ops.poll = (stream, timeout) => (slave.readable ? poll.call(stream, timeout) : slave.writable ? 4 : 0);
