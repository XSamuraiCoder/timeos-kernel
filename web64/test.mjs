// Boots the page in headless Chromium and times it: to the prompt, then (with INITRD=1) building a CE program.
//   node web64/test.mjs DIR      DIR holds the page, out.js, QEMU's files, bzImage and initrd
import { createServer } from "node:http";
import { readFile } from "node:fs/promises";
import { join, extname } from "node:path";
import { chromium } from "playwright";

const dir = process.argv[2];
const types = { ".html": "text/html", ".js": "text/javascript", ".wasm": "application/wasm", ".css": "text/css" };
const server = createServer(async (req, res) => {
  const name = new URL(req.url, "http://x").pathname.slice(1) || "index.html";
  // Threads need the page to be cross-origin isolated.
  const headers = { "cross-origin-opener-policy": "same-origin", "cross-origin-embedder-policy": "require-corp", "content-type": types[extname(name)] ?? "application/octet-stream" };
  try { const body = await readFile(join(dir, name.replace(/\.\./g, ""))); res.writeHead(200, headers); res.end(body); }
  catch { res.writeHead(404, headers); res.end(); }
}).listen(8099, "127.0.0.1");

const browser = await chromium.launch(process.env.CHROME ? { executablePath: process.env.CHROME } : {});
const page = await browser.newPage();
// The emulator or the guest dying ends the test at once, rather than at the end of its time limit.
let dead = "";
page.on("pageerror", (e) => { console.log("page error:", e.message); if (/Aborted|OOM|out of memory/i.test(e.message)) dead = e.message; });
page.on("console", (m) => m.type() === "error" && console.log("console:", m.text().slice(0, 300)));
const screen = () => page.evaluate(() => { const b = window.term.buffer.active; let t = ""; for (let i = 0; i < b.length; i++) t += b.getLine(i).translateToString(true) + "\n"; return t.trimEnd(); });
// A project as TIde would share it, put there before the machine starts.
await page.addInitScript(() => {
  window.project = (FS) => {
    FS.writeFile("/project/from-tide.txt", "hello from the page\n");
  };
});
const t0 = Date.now(), since = () => ((Date.now() - t0) / 1000).toFixed(1);
async function until(text, minutes) {
  const end = Date.now() + minutes * 60000;
  let shown = Date.now();
  while (Date.now() < end) {
    if (await page.evaluate(() => !!window.term).catch(() => false) && (await screen()).includes(text)) return;
    const now = (await screen().catch(() => ""));
    const fatal = dead || (now.match(/Kernel panic.*|Initramfs unpacking failed.*|Out of memory.*/) ?? [])[0];
    if (fatal) { console.log(now.slice(-1500)); throw new Error(`the machine died after ${since()}s: ${fatal}`); }
    // A sign of life every half minute.
    if (Date.now() - shown > 30000) { shown = Date.now(); console.log(`[${since()}s] waiting for "${text.trim()}": ${now.split("\n").pop().slice(-90)}`); }
    await new Promise((r) => setTimeout(r, 500));
  }
  console.log(await screen().catch(() => "(no screen)"));
  throw new Error(`no "${text}" after ${minutes} minutes`);
}
async function type(line) { await page.locator(".xterm-helper-textarea").focus(); await page.keyboard.type(line + "\n"); }
const initrd = !!process.env.INITRD;
try {
  await page.goto(`http://127.0.0.1:8099/${initrd ? "?system" : ""}`);
  // tosh's prompt with the toolchain image, BusyBox's without.
  await until(initrd ? "root@timeos:" : "/root", initrd ? 20 : 8);
  console.log(`PROMPT after ${since()}s`);
  await type('cd /root; uname -rm; echo x > a; rm a; tm undo; cat a; echo S""1');
  await until("\nS1", 3);
  await type('cd /root/project; pwd; cat from-tide.txt; echo from-linux > from-linux.txt; echo S""2');
  await until("\nS2", 3);
  const back = await page.evaluate(() => new TextDecoder().decode(window.fs.readFile("/project/from-linux.txt")));
  console.log(`SHARED FOLDER: ${back.trim() === "from-linux" && (await screen()).includes("hello from the page") ? "works both ways" : "FAILED"}`);
  if (initrd) {
    if (!process.env.ONLY) {
    // The CE example, built in the shared folder: its program has to be readable by the page.
    await type('cp -r /opt/CEdev/examples/hello_world/. /root/project/ && make >/dev/null && echo CE-""DONE');
    await until("\nCE-DONE", 20);
    console.log(`PROJECT BUILD: the page reads bin/DEMO.8xp, ${await page.evaluate(() => window.fs.readFile("/project/bin/DEMO.8xp").length)} bytes`);
    }
    await type('cd /root; echo "$0 $BASH_VERSION"; type files | head -1');
    // ONLY=Ndless runs one toolchain's step.
    for (const [what, line] of [
      ["CEdev", "cp -r /opt/CEdev/examples/hello_world h && cd h && make && ls bin/*.8xp && touch /root/ok; cd /root"],
      ["Ndless", "printf 'int main(void){return 0;}' > n.c && nspire-gcc n.c -o n.elf && genzehn --input n.elf --output n.tns && ls n.tns && touch ok"],
      ["spasm", "printf ' ret\\n' > s.asm && spasm s.asm s.bin && ls s.bin && touch ok"],
    ].filter(([what]) => !process.env.ONLY || what === process.env.ONLY)) {
      const c0 = Date.now();
      // The marker is typed with "" inside, so seeing it means the line finished, not that it was typed.
      await type(`rm -f /root/ok; ${line}; [ -f /root/ok ] && echo ${what}-""BUILT; echo ${what}-""END`);
      await until(`\n${what}-END`, 20);
      const ok = (await screen()).includes(`\n${what}-BUILT`);
      console.log(`${what}: ${ok ? "built" : "FAILED"} in ${((Date.now() - c0) / 1000).toFixed(1)}s`);
      if (!ok) process.exitCode = 1;
    }
  }
  console.log(await screen());
} finally { await browser.close(); server.close(); }
