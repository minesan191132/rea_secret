import { readFileSync, writeFileSync, readdirSync } from "fs";
import { join } from "path";
import JavaScriptObfuscator from "javascript-obfuscator";

const distAssets = join(process.cwd(), "dist", "assets");

const files = readdirSync(distAssets).filter(f => f.endsWith(".js"));
for (const file of files) {
  const path = join(distAssets, file);
  const src = readFileSync(path, "utf8");
  const result = JavaScriptObfuscator.obfuscate(src, {
    compact: true,
    controlFlowFlattening: false,
    deadCodeInjection: false,
    stringArray: true,
    stringArrayEncoding: ["base64"],
    stringArrayThreshold: 0.8,
    identifierNamesGenerator: "hexadecimal",
    renameGlobals: false,
    selfDefending: false,
    disableConsoleOutput: false,
  });
  writeFileSync(path, result.getObfuscatedCode(), "utf8");
  console.log(`  obfuscated: ${file}`);
}
