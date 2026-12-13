// Boots the kernel in v86 under Node and types commands on its serial port: run from a folder with node_modules/v86,
// seabios.bin and vgabios.bin. BZIMAGE, INITRD, MB, CMDS ("a|b|c") and EXPECT (text the output must hold) set it up.
import { readFileSync } from "node:fs";
const { V86 } = await import(`${process.cwd()}/node_modules/v86/build/libv86.mjs`);
// A small file read by Node is a slice of a shared buffer: copy out just its own bytes.
const buf = (p) => ({ buffer: new Uint8Array(readFileSync(p)).buffer });
const emu = new V86({ wasm_path: "node_modules/v86/build/v86.wasm", bios: buf("seabios.bin"), vga_bios: buf("vgabios.bin"),
  bzimage: buf(process.env.BZIMAGE), initrd: process.env.INITRD ? buf(process.env.INITRD) : undefined, cmdline: "console=ttyS0 tsc=reliable mitigations=off", memory_size: Number(process.env.MB ?? 128) << 20, net_device: { type: "ne2k", relay_url: "fetch" }, autostart: true });
let out = ""; const cmds = (process.env.CMDS ?? "uname -a|ls /|cd /root; echo hi > a; rm a; ls; cat /proc/timemachine|echo DONE").split("|");
const t0 = Date.now(); let sent = false;
emu.add_listener("serial0-output-byte", (b) => {
  out += String.fromCharCode(b);
  if (!sent && /# $/.test(out)) { sent = true; console.log(`[prompt after ${(Date.now() - t0) / 1000}s]`); next(); }
  else if (sent && /# $/.test(out)) next();
});
let last = 0;
function next() { if (out.length === last) return; const c = cmds.shift(); out += " "; last = out.length; if (c) emu.serial0_send(c + "\n"); else done(); }
function done() {
  console.log(out.slice(-4000));
  const ok = !process.env.EXPECT || out.includes(process.env.EXPECT);
  if (!ok) console.log(`MISSING: ${process.env.EXPECT}`);
  process.exit(ok ? 0 : 1);
}
setTimeout(() => { console.log("TIMEOUT\n" + out.slice(-3000)); process.exit(1); }, Number(process.env.SECONDS ?? 90) * 1000);
